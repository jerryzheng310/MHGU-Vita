#!/usr/bin/env python3
"""Build orchestrator for the Switch game code: AOT generation, then a Vita ARM archive.

Three stages, one per invocation, each writing into a guaranteed-fresh directory:
generate, archive, and link (link binds the fresh archive to the separate production Native entry).

  generate   call this project's maintained AOT generator copy -- tools/aot/gen.py, ported from
             the upstream references/MHGURecomp/tools/gen.py -- over the repacked exefs modules
             {main, sdk} into a private output directory.  The four tools under tools/aot are the
             copies this project owns (upstream MIT LICENSE kept beside them); lifter.py differs
             from upstream by one guard only -- LDRD/STRD with Rt=r15, whose Rt2 would be a
             nonexistent r16, raises Unsupported and lifts to the existing rt_udf trap.  No game
             function is copied, forked or re-implemented here.  Running
             this host Python generator is a BUILD step: it is not a PC/Android build of
             the game and nothing here compiles or runs a host game binary (the host and
             Android builds are already validated upstream and are out of scope).

  archive    cross-compile that generated C -- every main/sdk chunk AND both *_table.c --
             plus the upstream tools/gamelib_entry.c with an ARM C front end (--cc, clang by
             default) into libmhgugame.a.  Clang is only the front end: the target triple, the
             --sysroot, the newlib/runtime headers and the archiver all stay the VitaSDK ones, so
             this is a Vita ARM cross build and not a PC/host build of the game.
             --sysroot, the newlib/runtime headers and the archiver all stay the VitaSDK ones, so
             this is a Vita ARM cross build and not a PC/host build of the game.  Besides the game C,
             this stage compiles this project's real native memory bridge
             (src/platform/vita/aot_memory.c), the kernel mutex leaf it locks
             (src/platform/vita/native_mutex.c), the bridge-based NSO loader
             (src/aot/runtime/loader.c), the static game-code binder
             (src/aot/runtime/gamelib_static.c), the Vita platform leaves
             (src/platform/vita/platform_vita.c), the real kernel/dispatch
             runtime (src/aot/runtime/kernel.c, src/aot/runtime/dispatch.c) and
             the fsp-srv save/SD filesystem (src/aot/runtime/fs.c) and the ETC1 store
             (src/platform/vita/etc1_store.c) into the same archive.
             A static archive only: no link, no SDL/Vulkan/interpreter,
             no desktop runtime, no old A32 code, no VPK.  It is not a final ELF.

Inputs (game files, generator, runtime headers) are read-only.  Nothing is deleted,
cleaned, overwritten or retried: the first failing command ends the run and its partial
output directory is left in place for the parent to inspect.

Limits this archive does NOT lift (do not read it as "the game runs"):
  * guest memory is not a GUEST_BASE bias any more (that macro is deleted, not zeroed): cpu.h reaches it
    through the real Vita bridge declared by src/aot/include/aot_memory.h and implemented by
    src/platform/vita/aot_memory.c -- one real sceKernelAllocMemBlock USER_RW block per mapped region,
    alias views sharing one backing under a reference count, size-aware copies across adjacent but
    physically discontiguous regions, explicit pins keeping a native pointer stable, all of it under the
    real kernel mutex of src/platform/vita/native_mutex.[ch].  The bridge, loader, kernel, dispatch and
    platform leaves are compiled into this archive: loader.c maps main + sdk through the bridge, relocates
    them and finalizes the same three kernel_init views (text R|X, rodata R, data R|W); kernel.c verifies
    those six views, maps TLS lazily and implements the heap/range/MapMemory SVCs; dispatch.c supplies the
    static tables, hooks and profiler.  No boot/main caller drives them, HLE and the other IPC services are
    still external, and every subsdk/mod/plugin port is absent, so a built archive does not mean the guest
    starts.  Graphics, audio and the platform are still open too.
  * dispatch.c/kernel.c now supply rt_dispatch, guest_call, rt_svc, rt_ticks, rt_unwind_point, the hook
    and profiler symbols (g_fnprof, g_fnhook, fnhook_enter, ...) and the real handle/thread/sync memory
    paths; neon_*, rt_parallel/rt_sel/rt_usad8, the HLE implementations and the IPC services stay
    undefined here, as the full runtime still owns them.  The bridge, kernel and dispatch _Thread_local
    state adds the target's own TLS runtime references, kept undefined rather than faked.  No stub is
    invented to hide any of them, and no claim is made that they are all that remains -- only a real nm
    can say.

usage: gen_game.py generate [--reference DIR] [--game DIR] [--out DIR]
       gen_game.py archive  [--reference DIR] [--generated DIR] [--out DIR]
                            [--vitasdk DIR] [--newlib-headers DIR]
       gen_game.py link     [--reference DIR] --archive-dir DIR --out DIR
                            [--vitasdk DIR] [--newlib-headers DIR] [--cc PATH]
                            [--diagnostic-scene]

Exit codes: 0 done, 90 an input or safety refusal (no build command ran; a --out created just
before the refusal is left in place, nothing is cleaned up), 91 a build command failed,
92 a tool could not be started.
"""
from __future__ import annotations

import argparse
import concurrent.futures
import hashlib
import importlib.util
import json
import os
import shutil
import subprocess
import sys
from typing import NoReturn

EXIT_REFUSED, EXIT_FAILED, EXIT_SPAWN = 90, 91, 92
DESCRIPTION = 'Generate the Switch game code with the upstream AOT generator, cross-compile it into a Vita ARM archive with the Clang ARM front end against the VitaSDK sysroot, then link that archive with the separate production Native entry and the real VitaSDK CRT/libs into an intermediate game ELF (no SELF/VPK).'
# The wrapper and the generator it calls run on one and the same real interpreter, so the lz4
# importlib check below and tools/gen.py see the same site-packages.  Nothing here resolves
# python3 off PATH: an external venv that invoked `make` stays the interpreter of record.
PYTHON = getattr(sys, 'executable', '') or 'python3'

# Guest load addresses, as used by the upstream `make gen` recipe.
MODULES = (('main', 'exefs/main', 0x00200000, False), ('sdk', 'exefs/sdk', 0x02400000, True))
# Upstream supports exactly one game version: runtime/main.c reads exefs/main's build id prefix
# (NSO header +0x40, 8 bytes) and requires 1.4.0.  Only main has a stated rule; nothing is
# invented for the other modules, whose header still has to match the metadata byte for byte.
SUPPORTED_BUILD_ID = {'main': 'fb08f1d20fd1204f'}
# The generation instruction policy of every generate run this orchestrator starts: emit the
# original lifted instructions and keep the known-site expected-word checks, but do not inject
# the upstream runtime C replacements (gen.py PATCHES).  The flag is passed explicitly to both
# modules; a direct local gen.py run without it keeps the reference generator behaviour.  The
# policy is written into the generate manifest and is part of gamelib_id, so the same generator
# sources in two policies cannot share an identity; archive refuses a manifest whose policy is
# missing or different.
INSTRUCTION_POLICY = 'original-instructions'
# Target CPU semantics for the Vita (ARMv7-A / Cortex-A9), spelled out because the front end is
# Clang and not the VitaSDK gcc: --target=armv7a-none-eabihf, -mthumb, -mfpu=neon and
# -mfloat-abi=hard repeat what the VitaSDK toolchain reports as its own defaults (see the
# mhgu-aot-toolchain-scope-v1 evidence, actual `gcc -Q` output), so no part of the ABI is guessed
# here.  They are part of the list on purpose: the real target semantics belong in gamelib_id.
# The --sysroot is derived from --vitasdk per command and stays out of the list, exactly like the
# include directories, so the id does not move with the checkout path.  Upstream semantics kept:
# C11, -O1, -fno-strict-aliasing, -ffp-contract=off, -fno-math-errno.  No -march=x86-64-v3, no
# -fPIC or -shared, no desktop loader flags, no -Wno-* suppression and no fake definition to hide
# an error: __attribute__((musttail)) return, __builtin_bitreverse32 and the cpu.h static
# assertions are compiled as generated -- only the front end changed, never the game code.
GEN_CFLAGS = ['--target=armv7a-none-eabihf', '-std=c11', '-march=armv7-a', '-mtune=cortex-a9',
              '-mthumb', '-mfpu=neon', '-mfloat-abi=hard', '-O1', '-fno-strict-aliasing',
              '-ffp-contract=off', '-fno-math-errno', '-fshort-enums']
# Same source set the upstream Makefile hashes for GAMELIB_ID (its GAMELIB_SRCS), resolved through
# src_path() below: the four AOT tools are THIS project's copies under tools/aot (gen/neon/nso are
# byte-identical to the reference, lifter.py carries the one Rt=r15 doubleword guard), everything
# else is still the read-only reference tree.  gen_game.py itself is deliberately NOT in the list:
# it is the orchestrator, not an input to the generated C.
# The GAMELIB_SRCS entry naming the new memory-bridge header, resolved by src_path() to
# src/aot/include/aot_memory.h -- the header the generated C really includes.  Defined before GAMELIB_SRCS
# because that tuple is its first use.
AOT_MEMORY_HEADER = 'aot/aot_memory.h'
GAMELIB_SRCS = ('tools/gen.py', 'tools/lifter.py', 'tools/neon.py', 'tools/nso.py', 'tools/gamelib_entry.c',
                'runtime/hle/hle_symbols.txt', 'runtime/cpu.h', 'runtime/vfp.h', 'runtime/neon_rt.h',
                'runtime/gamelib.h', AOT_MEMORY_HEADER)
# aot_memory.h is a real generated-C header and stays in GAMELIB_SRCS, so editing its declaration changes
# GAMELIB_ID naturally (the parent regenerates).  rt.h, loader.c and gamelib_static.c are runtime-native
# inputs, not generated-C inputs: they are recorded by path/hash in the archive manifest, never inserted
# into this tuple to fake the identity.
# The GAMELIB_SRCS entries this project maintains; every other entry is read from --reference.
AOT_TOOLS = ('tools/gen.py', 'tools/lifter.py', 'tools/neon.py', 'tools/nso.py')
# The runtime headers THIS build compiles are this project's copies under src/aot/include: byte-copied from
# the reference, then adapted so cpu.h reaches guest memory through aot_memory.h instead of a fixed
# GUEST_BASE bias.  The names above keep upstream's reference-relative spelling so the source set stays
# comparable, and src_path() resolves them -- and the new aot_memory.h -- to the files that actually
# compile, so the id never hashes a header the build did not use.
AOT_HEADERS = ('runtime/cpu.h', 'runtime/vfp.h', 'runtime/neon_rt.h', 'runtime/gamelib.h')
# Real native C compiled into the same ARM archive next to the game code: the guest memory bridge, the
# kernel mutex leaf it locks, the NSO loader that maps through the bridge, the static game-code binder,
# the Vita platform leaves, the kernel/dispatch/HLE/IPC runtime that drives the bridge, the fsp-srv
# save/SD filesystem (fs.c) and the ETC1 store (etc1_store.c).  These are runtime inputs, not generated
# C: they stay out of GAMELIB_SRCS and are recorded by their real bytes/paths in
# the archive manifest.  Never stubbed.
# The production entry calls rt_boot_start directly and presents no host-timed flow screen, opening
# CG or offline menu, so gxm_menu.c, native_cg.c, avc_probe_video.c and avc_probe_audio.c are not
# part of this archive (nor NATIVE_STRICT/RUNTIME_HEADERS below).  Their sources and standalone
# probe tools are untouched; gxm_scene/res_screen diagnostics and the shared movie/audio HLE stay.
NATIVE_SRCS = ('references/tools/hactool/lz4.c', 'src/platform/vita/aot_memory.c', 'src/platform/vita/native_mutex.c',
               'src/platform/vita/native_gxm.c',
               'src/platform/vita/resource_check.c',
               'src/platform/vita/res_screen.c',
               'src/platform/vita/gxm_scene.c',
               'src/platform/vita/movie_store.c',
               'src/platform/vita/native_aac.c',
               'src/platform/vita/native_avc.c',
               'src/platform/vita/movie_video.c',
               'src/platform/vita/movie_catalog.c',
               'src/platform/vita/title_frame.c',
               'src/platform/vita/title_texture.c',
               'src/platform/vita/title_texture_binding.c',
               'src/platform/vita/title_font_atlas.c',
               'src/platform/vita/native_cpu_store.c',
               'src/runtime/sha256.c',
               'src/aot/runtime/loader.c', 'src/aot/runtime/gamelib_static.c',
               'src/platform/vita/platform_vita.c', 'src/aot/runtime/kernel.c',
               'src/aot/runtime/dispatch.c', 'src/aot/runtime/simd_int.c',
               'src/aot/runtime/trace.c',
               'src/aot/runtime/neon.c', 'src/aot/runtime/ipc.c',
               'src/aot/runtime/time.c',
               'src/aot/runtime/fs.c', 'src/platform/vita/etc1_store.c',
               'src/aot/hle/fs_mount.c',
               'src/aot/hle/libc.c', 'src/aot/hle/abort.c', 'src/aot/hle/input.c',
               'src/aot/hle/ngc.c',
               'src/aot/hle/vi.c',
               'src/aot/hle/movie.c',
               'src/aot/hle/title_movie_capture.c',
               'src/aot/hle/title_movie_present.c',
               'src/aot/hle/audio.c',
               'src/aot/hle/audio_renderer.c',
               'src/aot/hle/nvn.c',
               'src/aot/hle/lm.c',
               'src/aot/hle/am.c', 'src/aot/hle/misc.c',
               'src/aot/hle/set.c',
               'src/aot/hle/os_mem.c',
               'src/aot/hle/native_resources.c',
               'src/aot/hle/title_gui_capture.c',
               'src/aot/hle/title_gui_present.c',
               'src/aot/hle/title_glyph_capture.c',
               'src/aot/runtime/boot.c')
# This project's own bridge/loader/static-binder/kernel/dispatch C gets no warning suppression at all:
# -Wall -Wextra -Werror, no -Wno-*, no NDEBUG.  platform_vita.c and native_mutex.c keep the plain flags
# they were always built with.
# The one flag in the tuple that is not about warnings is the TLS ABI, and it too applies to
# NATIVE_STRICT alone: -femulated-tls.  aot_memory.c, kernel.c and dispatch.c really have thread storage,
# and Clang on the bare-metal --target=armv7a-none-eabihf does not emulate TLS by itself -- the object
# read in aot-memory-tls-attributes-v1 carries R_ARM_TLS_LE32, a fixed thread-pointer layout that
# something would have to hand to it.  The real VitaSDK gcc objects of the thread CRT that links this
# archive reach their own thread storage through __emutls_get_address, so those sources are compiled to
# that same ABI instead of assuming a bare-metal TP.  Nothing is silenced: the generated C has no TLS and
# keeps GEN_CFLAGS untouched, native_mutex.c and platform_vita.c have none either, and no __emutls_* /
# TLS stub, fake thread owner or __exidx_* bound is defined here -- those references stay undefined for
# the parent's real link.
NATIVE_CFLAGS = ('-Wall', '-Wextra', '-Werror', '-femulated-tls')
NATIVE_STRICT = ('src/platform/vita/aot_memory.c', 'src/platform/vita/native_gxm.c',
                 'src/platform/vita/resource_check.c',
                 'src/platform/vita/res_screen.c',
                 'src/platform/vita/gxm_scene.c',
                 'src/platform/vita/movie_store.c',
                 'src/platform/vita/native_aac.c',
                 'src/platform/vita/native_avc.c',
                 'src/platform/vita/movie_video.c',
                 'src/platform/vita/movie_catalog.c',
                 'src/platform/vita/title_frame.c',
                 'src/platform/vita/title_texture.c',
                 'src/platform/vita/title_texture_binding.c',
                 'src/platform/vita/title_font_atlas.c',
                 'src/platform/vita/native_cpu_store.c',
                 'src/runtime/sha256.c',
                 'src/aot/runtime/loader.c',
                 'src/aot/runtime/gamelib_static.c', 'src/aot/runtime/kernel.c',
                 'src/aot/runtime/dispatch.c', 'src/aot/runtime/simd_int.c',
                 'src/aot/runtime/trace.c',
                 'src/aot/runtime/neon.c', 'src/aot/runtime/ipc.c',
                 'src/aot/runtime/time.c',
                 'src/aot/runtime/fs.c', 'src/platform/vita/etc1_store.c',
                 'src/aot/hle/fs_mount.c',
                 'src/aot/hle/libc.c', 'src/aot/hle/abort.c', 'src/aot/hle/input.c',
                 'src/aot/hle/ngc.c',
                 'src/aot/hle/vi.c',
                 'src/aot/hle/movie.c',
                 'src/aot/hle/title_movie_capture.c',
                 'src/aot/hle/title_movie_present.c',
                 'src/aot/hle/audio.c',
                 'src/aot/hle/audio_renderer.c',
                 'src/aot/hle/nvn.c',
                 'src/aot/hle/lm.c',
                 'src/aot/hle/am.c', 'src/aot/hle/misc.c',
                 'src/aot/hle/set.c',
                 'src/aot/hle/native_resources.c',
                 'src/aot/hle/title_gui_capture.c',
                 'src/aot/hle/title_gui_present.c',
                 'src/aot/hle/title_glyph_capture.c',
                 'src/aot/runtime/boot.c')
GAMELIB_STATIC = 'src/aot/runtime/gamelib_static.c'
# The SDK's real bits/posix_opt.h, pre-included before the first header of every native TU.  The SDK
# pthread.h reaches pte_types.h -> sys/types.h (the FIRST include of the single-guard sys/_pthreadtypes.h)
# at :47, before its own bits/posix_opt.h at :179; _POSIX_THREADS/_POSIX_BARRIERS/_POSIX_SPIN_LOCKS/
# _POSIX_READER_WRITER_LOCKS are then still undefined and the optional types never come back.  The same
# header is the only place that defines _POSIX_TIMERS/_POSIX_MONOTONIC_CLOCK, which newlib time.h needs for
# platform_vita.c's clock_gettime/nanosleep/CLOCK_MONOTONIC.  It is the SDK's own header (resolved through
# --sysroot; the local newlib override carries only sys/), never a fake typedef, a -Wno-* or an SDK edit,
# and it is deliberately NOT in GEN_CFLAGS: the generated game C keeps its upstream flag line and
# GAMELIB_ID does not move.
NATIVE_PREINCLUDE = ('-include', 'bits/posix_opt.h')
# The second real flag every native TU needs, next to that pre-include: the standard POSIX.1-2008
# feature-test define.  The SDK's own string.h guards strdup with __MISC_VISIBLE || __POSIX_VISIBLE >=
# 200809 || __XSI_VISIBLE >= 4, so dispatch.c's strdup call is implicit-int without it; the fix is the
# standard define, not a fake declaration, a cast or a -Wno-*.  A -D is a CPP predefined macro handled
# before the -include above, so the pre-include keeps its place ahead of the first sys/types.h.  Like the
# pre-include it is deliberately NOT in GEN_CFLAGS: the generated game C keeps its upstream flag line
# and GAMELIB_ID does not move.
NATIVE_DEFINES = ('-D_POSIX_C_SOURCE=200809L',)


# Match the per-unit production flags used by v320. Generated guest C
# retains GEN_CFLAGS, including -O1. Later options override the default.
TITLE_O3 = frozenset("""
    aot_memory native_aac title_frame native_cpu_store loader dispatch time fs
    libc input title_movie_capture title_movie_present nvn am native_resources
    title_gui_capture title_gui_present lz4
""".split())


def native_extra_flags(rel_src: str) -> list[str]:
    """The exact extra flags one native TU is compiled with: the strict tuple where it is declared, plus
    the real SDK pre-include every native source needs.  The archive manifest records this same call."""
    flags: list[str] = list(NATIVE_CFLAGS) if rel_src in NATIVE_STRICT else []
    stem = os.path.splitext(os.path.basename(rel_src))[0]
    if stem in TITLE_O3:
        flags.append('-O3')
    if stem == 'aot_memory':
        flags.append('-munaligned-access')
    if stem == 'lz4':
        flags.append('-femulated-tls')
    return flags + list(NATIVE_DEFINES) + list(NATIVE_PREINCLUDE)
RUNTIME_HEADERS = ('references/tools/hactool/lz4.h', 'src/aot/include/rt.h', 'src/aot/include/kernel.h', 'src/aot/include/platform.h',
                   'src/aot/include/os_mem.h',
                   'src/aot/include/hle.h', 'src/aot/include/ipc.h',
                   'src/aot/include/trace.h',
                   'src/platform/vita/etc1_store.h',
                   'src/platform/vita/native_gxm.h',
                   'src/platform/vita/gxm_scene.h',
                   'src/platform/vita/movie_store.h',
                   'src/platform/vita/native_aac.h',
                   'src/platform/vita/native_avc.h',
                   'src/platform/vita/movie_video.h',
                   'src/platform/vita/movie_catalog.h',
                   'src/platform/vita/title_frame.h',
                   'src/platform/vita/title_player.h',
                   'src/platform/vita/title_player.inc',
                   'src/platform/vita/title_player_gxp.h',
                   'src/platform/vita/title_frame_gxp.h',
                   'src/platform/vita/title_gui_2d_gxp.h',
                   'src/platform/vita/title_glyph_gxp.h',
                   'src/platform/vita/title_texture.h',
                   'src/platform/vita/title_texture_binding.h',
                   'src/platform/vita/title_font_atlas.h',
                   'src/platform/vita/native_cpu_store.h',
                   'src/runtime/sha256.h',
                   'src/platform/vita/resource_check.h',
                   'src/platform/vita/res_screen.h',
                   'src/platform/vita/res_screen_image.h',
                   'src/platform/vita/res_screen_font.h',
                   'src/platform/vita/render_config.h',
                   'src/platform/vita/debug_ui_gxp.h',
                   'src/aot/include/boot.h',
                   'src/aot/include/native_resources.h',
                   'src/aot/include/title_glyph_capture.h',
                   'src/aot/include/title_gui_capture.h',
                   'src/aot/include/title_gui_present.h',
                   'src/aot/include/title_movie_capture.h',
                   'src/aot/include/title_movie_present.h')

# The link stage is not part of the archive/GID source set: it binds the accepted archive to the
# separate production Native entry and the real VitaSDK CRT/libs.  These are the real SDK start/end
# files, the explicit libraries the accepted REL already proved, and the current SDK gcc's automatic
# stub names used only for recording/resolving actual files (the raw -dumpspecs output is kept too;
# the final map, not this list, proves what the linker really used).
LINK_ENTRY = 'src/platform/vita/aot_main.c'
# The only entry --diagnostic-scene accepts.  This mode is a diagnostic scene probe, not a
# replacement for the production AOT game route; it links the canonical scene entry with a
# lazily searched archive and records the mode-specific symbol closure below.
DIAGNOSTIC_ENTRY = 'src/platform/vita/aot_main.c'
DIAGNOSTIC_REQUIRED_SYMBOLS = ('main', 'gxm_scene_show', 'res_screen_show',
                               'mhgu_aot_log_line', 'mhgu_etc1_progress')
DIAGNOSTIC_FORBIDDEN_SYMBOLS = ('mhgugame_tables',)
DIAGNOSTIC_FORBIDDEN_PREFIXES = ('_block_',)
LINK_CFLAGS = ('-march=armv7-a', '-mtune=cortex-a9', '-mthumb', '-mfpu=neon', '-mfloat-abi=hard')
LINK_FORCE_PTHREAD = ('pthread_cancel', 'pthread_getspecific', 'pthread_key_create',
                      'pthread_mutex_init', 'pthread_mutex_lock', 'pthread_mutex_unlock',
                      'pthread_once', 'pthread_setspecific')
LINK_EXPLICIT_STUBS = ('libSceSysmem_stub.a', 'libSceLibKernel_stub.a', 'libSceGxm_stub.a',
                       'libSceKernelThreadMgr_stub.a', 'libSceIofilemgr_stub.a',
                       'libSceRtc_stub.a', 'libSceAppUtil_stub.a', 'libSceCtrl_stub.a',
                       'libSceVideodec_stub.a', 'libSceCommonDialog_stub.a',
                       'libSceDisplay_stub.a', 'libSceAudiodec_stub.a', 'libSceAudio_stub.a')
LINK_AUTO_STUBS = ('libSceRtc_stub.a', 'libSceSysmem_stub.a', 'libSceKernelThreadMgr_stub.a',
                   'libSceKernelModulemgr_stub.a', 'libSceIofilemgr_stub.a',
                   'libSceProcessmgr_stub.a', 'libSceLibKernel_stub.a', 'libSceNet_stub.a',
                   'libSceNetCtl_stub.a', 'libSceSysmodule_stub.a')
LINK_STARTFILES = ('crti.o', 'crtbegin.o', 'crt0.o')
LINK_ENDFILES = ('crtend.o', 'crtn.o')


def repo_root() -> str:
    """The REAL path of the checkout: every containment check below compares directories as they
    actually are, not as a path string happens to look."""
    return os.path.realpath(os.path.dirname(os.path.dirname(os.path.dirname(__file__))))


def aot_dir() -> str:
    """The REAL directory holding the maintained AOT generator copies (repo tools/aot)."""
    return os.path.join(repo_root(), 'tools', 'aot')


def aot_include() -> str:
    """The REAL directory holding the runtime headers this build compiles against (repo src/aot/include)."""
    return os.path.join(repo_root(), 'src', 'aot', 'include')


def native_path(rel_src: str) -> str:
    """The REAL path of one native source of the archive (repo-relative, never rewritten or copied)."""
    return os.path.join(repo_root(), rel_src)


def src_path(ref: str, relf: str) -> str:
    """The actual file behind one GAMELIB_SRCS entry: the tools/aot copy for the four AOT tools, the
    src/aot/include copy for the runtime headers and for aot_memory.h, the reference tree for everything
    else.  Input checks AND gamelib_id both go through here, so the id hashes exactly the files that run
    -- no reference-original shortcut, and no header left out of the id."""
    if relf in AOT_TOOLS:
        return os.path.join(aot_dir(), relf[len('tools/'):])
    if relf in AOT_HEADERS or relf == AOT_MEMORY_HEADER:
        return os.path.join(aot_include(), os.path.basename(relf))
    return os.path.join(ref, relf)


def die(code: int, msg: str) -> NoReturn:
    os.write(2, f'gen_game: {msg}\n'.encode())
    raise SystemExit(code)


def io_die(what: str, exc: BaseException) -> NoReturn:
    """Turn one filesystem/JSON error into the usual refusal line instead of a bare traceback.

    The build still stops on the first I/O problem - that is this script's contract - but it now
    says which step failed, so a failed run never has to be reconstructed from a stack trace.
    """
    die(EXIT_REFUSED, f'{what}: {exc}')


def ap(path: str) -> str:
    """Absolute AND real: a symlink inside build/ that points into references/ or into the game
    files must not turn a --out into a write inside an input tree."""
    return os.path.realpath(os.path.expanduser(path))


def rel(path: str) -> str:
    root = repo_root()
    return os.path.relpath(path, root) if path.startswith(root + os.sep) else path


def need_file(path: str, what: str) -> None:
    if not os.path.isfile(path):
        die(EXIT_REFUSED, f'missing {what}: {path}')


def fresh_out(out: str, protected: list[str]) -> str:
    """Exclusive mkdir of a directory that must not exist and must not sit in an input tree."""
    build = os.path.join(repo_root(), 'build')
    try:  # real containment, not string prefixing: build/../x, buildfoo and build itself all fail
        inside = out != build and os.path.commonpath([out, build]) == build
    except ValueError:
        inside = False
    if not inside:
        die(EXIT_REFUSED, f'--out must be a directory under {build} (references and game files are never written): {out}')
    for p in protected:
        p = ap(p)
        if out == p or out.startswith(p + os.sep) or p.startswith(out + os.sep):
            die(EXIT_REFUSED, f'--out may not overlap an input directory: {out} vs {p}')
    if os.path.lexists(out):
        die(EXIT_REFUSED, f'--out already exists and is never reused or cleaned: {out}')
    try:
        os.makedirs(os.path.dirname(out), exist_ok=True)
        os.mkdir(out)
    except OSError as e:
        io_die('cannot create --out', e)
    return out


def sha256_file(path: str) -> str:
    h = hashlib.sha256()
    try:
        with open(path, 'rb') as f:
            for blk in iter(lambda: f.read(1 << 20), b''):
                h.update(blk)
    except OSError as e:
        io_die(f'cannot hash {path}', e)
    return h.hexdigest()


def nso_build_id(path: str) -> str:
    """The build id straight from the NSO header (same offset as tools/nso.py: 0x40, 32 bytes)."""
    try:
        with open(path, 'rb') as f:
            head = f.read(0x60)
    except OSError as e:
        io_die(f'cannot read {path}', e)
    if len(head) < 0x60:
        die(EXIT_REFUSED, f'{path}: too small to be an NSO')
    if head[:4] != b'NSO0':
        die(EXIT_REFUSED, f'{path}: not an NSO0 module (magic {head[:4]!r})')
    return head[0x40:0x60].hex()  # all 32 bytes, never trimmed


def check_build_id(name: str, nso: str, modules_json: str) -> dict:
    """Compare the module header against the repack metadata; a mismatch is a refusal, not a warning.

    Both sides are the full 32-byte build id field: nothing is trimmed, so metadata that only
    carries a prefix -- or a header differing in the tail -- is refused.  On top of that, main must
    be the version upstream's runtime/main.c supports (1.4.0): a self-consistent pair from some
    other version is not accepted, because the recompiled code is 1.4.0's.
    """
    try:
        with open(modules_json) as f:
            meta = json.load(f)
    except (OSError, ValueError) as e:
        io_die(f'cannot read {modules_json}', e)
    entry = next((m for m in meta if m.get('name') == name), None)
    if entry is None or 'build_id' not in entry:
        die(EXIT_REFUSED, f'{modules_json}: no build_id for module {name}')
    want = str(entry['build_id']).lower()
    if len(want) != 64 or any(c not in '0123456789abcdef' for c in want):
        die(EXIT_REFUSED, f'{modules_json}: build_id for {name} is not 32 bytes of hex: {entry["build_id"]}')
    got = nso_build_id(nso)
    if got != want:
        die(EXIT_REFUSED, f'{nso}: build id {got} does not match {modules_json} ({entry["build_id"]})')
    supported = SUPPORTED_BUILD_ID.get(name)
    if supported is not None and not got.startswith(supported):
        die(EXIT_REFUSED, f'{nso}: build id {got} is not the version upstream supports '
                          f'(runtime/main.c: MHGU 1.4.0, exefs/main build id starting {supported})')
    return {'metadata_build_id': entry['build_id'], 'header_build_id': got}


def run(argv: list[str], cwd: str, stdout_log: str, stderr_log: str | None = None,
        env: dict[str, str] | None = None) -> int:
    """One subprocess, no shell, no timeout, no retry; both streams kept raw and separate."""
    stderr_log = stderr_log or stdout_log
    cmd = ('$ ' + ' '.join(argv) + '\n').encode()
    try:
        p = subprocess.run(argv, cwd=cwd, env=env, capture_output=True)
    except OSError as e:
        try:
            with open(stdout_log, 'ab') as f:
                f.write(cmd + f'spawn failed: {e}\n'.encode())
        except OSError as log_exc:  # the spawn failure is the real reason, so it still wins
            io_die('cannot write the command log', log_exc)
        die(EXIT_SPAWN, f'cannot run {argv[0]}: {e}')
    same = stdout_log == stderr_log
    try:
        with open(stdout_log, 'ab') as f:
            f.write(cmd + p.stdout)
        with open(stderr_log, 'ab') as f:
            if not same:
                f.write(cmd)
            f.write(p.stderr)
    except OSError as e:
        io_die('cannot write the command log', e)
    return p.returncode


def write_record(out: str, rec: dict) -> None:
    try:
        with open(os.path.join(out, 'manifest.json'), 'w', newline='\n') as f:
            json.dump(rec, f, indent=2, sort_keys=True)
            f.write('\n')
    except OSError as e:
        io_die('cannot write the stage manifest', e)


def read_generation_manifest(gen_dir: str) -> dict:
    """The manifest a generate run left behind.  The archive stage trusts that, not the mere
    presence of .c files, so a failed or half-done generation is never compiled as if it worked."""
    path = os.path.join(gen_dir, 'manifest.json')
    need_file(path, 'generation manifest (run the generate stage first)')
    try:
        with open(path) as f:
            gen = json.load(f)
    except ValueError as e:
        die(EXIT_REFUSED, f'{path}: not readable JSON ({e})')
    if not isinstance(gen, dict) or gen.get('stage') != 'generate':
        die(EXIT_REFUSED, f'{path}: not a generate manifest')
    return gen


def stage_generate(a: argparse.Namespace) -> None:
    ref, game = ap(a.reference), ap(a.game)
    gen = os.path.join(aot_dir(), 'gen.py')  # THIS project's generator copy, not the reference one
    need_file(gen, 'AOT generator copy (tools/aot/gen.py)')
    for relf in GAMELIB_SRCS:  # every one, resolved as gamelib_id hashes them: tools/aot + reference
        need_file(src_path(ref, relf), 'generator input')
    npdm = os.path.join(game, 'exefs', 'main.npdm')
    need_file(npdm, 'main.npdm')
    modules_json = os.path.join(os.path.dirname(game), 'modules.json')
    need_file(modules_json, 'repack module metadata (build ids)')
    if importlib.util.find_spec('lz4') is None:
        die(EXIT_REFUSED, 'tools/nso.py needs the lz4 module for the compressed NSOs; it is not importable')
    out = fresh_out(ap(a.out), [ref, game])
    # The generator imports its siblings (lifter/neon/nso) from tools/aot; keep their __pycache__
    # out of the maintained copies.
    env = dict(os.environ, PYTHONDONTWRITEBYTECODE='1')
    gid, _id_text = gamelib_id(ref, INSTRUCTION_POLICY)  # the source set this run generated against; archive re-derives it
    rec = {'stage': 'generate', 'reference': rel(ref), 'game': rel(game), 'out': rel(out),
           'generator': rel(gen), 'python': PYTHON, 'gamelib_id': gid,
           'instruction_policy': INSTRUCTION_POLICY, 'modules': []}
    for name, sub, base, use_hle in MODULES:
        nso = os.path.join(game, sub)
        need_file(nso, f'{name} NSO')
        mod = {'name': name, 'nso': rel(nso), 'nso_bytes': os.path.getsize(nso),
               'nso_sha256': sha256_file(nso), 'base': hex(base)}
        mod.update(check_build_id(name, nso, modules_json))
        odir = os.path.join(out, name)
        try:
            os.mkdir(odir)
        except OSError as e:
            io_die(f'cannot create {odir}', e)
        rec['modules'].append(mod)  # in the record BEFORE it runs: a failing module keeps its entry
        argv = [PYTHON, gen, name, nso, hex(base), odir, '--original-instructions']
        if use_hle:
            argv += ['--hle', os.path.join(ref, 'runtime', 'hle', 'hle_symbols.txt')]
        mod['argv'] = argv
        mod['rc'] = None  # None = did not finish; written now so a spawn failure stays visible
        write_record(out, rec)
        rc = run(argv, aot_dir(), os.path.join(out, f'{name}-gen.stdout.log'),
                 os.path.join(out, f'{name}-gen.stderr.log'), env)
        mod['rc'] = rc
        if rc:
            write_record(out, rec)
            die(EXIT_FAILED, f'{name} generation failed (rc {rc}); see {rel(out)}/{name}-gen.stderr.log')
        try:
            cs = sorted(f for f in os.listdir(odir) if f.endswith('.c'))
        except OSError as e:
            io_die(f'cannot list {odir}', e)
        mod['chunks'] = len(cs) - 1  # the chunks, not counting <name>_table.c
        mod['table'] = f'{name}_table.c' in cs
        mod['c_bytes'] = sum(os.path.getsize(os.path.join(odir, f)) for f in cs)
        if not mod['table']:
            write_record(out, rec)
            die(EXIT_FAILED, f'{name}: {odir} has no {name}_table.c (the function tables are required)')
    write_record(out, rec)
    print(f'gen_game: generated under {rel(out)}')


def gamelib_id(ref: str, instruction_policy: str) -> tuple[str, str]:
    """Upstream's id rule: sha256 over its GAMELIB_SRCS plus the flag line, first 16 hex chars.

    The flag line here is THIS build's semantic flags (the sysroot and every absolute path stay out, and
    the include directories are spelled by their repo-relative -I name only, so the id does not move with
    the checkout path).  It carries the generation instruction policy too, so the same generator sources
    run with and without the upstream runtime patches cannot share an identity.  The four AOT tools are
    hashed as the tools/aot copies that actually run (src_path), the runtime headers, gamelib_entry.c and
    hle_symbols.txt as the reference files.  Computed with hashlib, never by shell or git; the
    generate and archive stages call this same function, so a stale generated tree is refused.
    """
    id_text = ' '.join(GEN_CFLAGS) + f' -Isrc/aot/include -Iruntime instruction-policy={instruction_policy}'
    h = hashlib.sha256()
    for relf in GAMELIB_SRCS:
        try:
            with open(src_path(ref, relf), 'rb') as f:
                h.update(f.read())
        except OSError as e:
            io_die(f'cannot read {relf}', e)
    h.update(id_text.encode() + b'\n')
    return h.hexdigest()[:16], id_text


def resolve_cc(spec: str) -> str:
    """The ARM C front end for the archive stage: a bare name is looked up off PATH with
    shutil.which, a full path is taken as given, and either way it must be a real executable.

    VitaSDK gcc 10 cannot compile the generated C: it has no __builtin_bitreverse32 and rejects
    `__attribute__((musttail)) return` (build/vita-aot-game/switch-1.4-v1/archive.log).  Neither
    the attribute nor the intrinsic is dropped, faked or silenced -- the front end changes instead.
    Clang brings only the front end; the target ABI, sysroot, headers and archive stay VitaSDK's.
    """
    cc = spec if os.path.isabs(os.path.expanduser(spec)) else shutil.which(spec)
    if cc is None:
        die(EXIT_REFUSED, f'--cc {spec!r} is not an executable on PATH; install it or pass a full path')
    cc = ap(cc)
    need_file(cc, 'C compiler (--cc)')
    try:
        executable = os.access(cc, os.X_OK)
    except OSError as e:
        io_die(f'cannot check {cc}', e)
    if not executable:
        die(EXIT_REFUSED, f'--cc is not executable: {cc}')
    return cc


TITLE_UNITS = {
    'main_165.c': 'limit_video_queue.py',
    'main_219.c': 'pin_vertex_reads.py',
    'main_221.c': 'limit_video_queue.py',
    'main_302.c': 'limit_video_queue.py',
}


def title_sources(gen_dir: str, archive_dir: str, *, prepare: bool) -> dict:
    """Preserve generator output. Bind each replacement to input, tool and result."""
    dest = os.path.join(archive_dir, 'title-units')
    if prepare:
        os.mkdir(dest)
    records = {}
    for name, tool in TITLE_UNITS.items():
        src = os.path.join(gen_dir, 'main', name)
        script = os.path.join(repo_root(), 'tools', 'vita', tool)
        path = os.path.join(dest, name)
        if prepare and run([sys.executable, '-B', script, src, path], repo_root(),
                           os.path.join(dest, 'prepare.log')):
            die(EXIT_FAILED, f'{name}: title preparation failed, see {dest}/prepare.log')
        for item in (src, script, path):
            need_file(item, 'title specialization')
        records[name] = dict(source=sha256_file(src), tool=sha256_file(script),
                             result=sha256_file(path), path=rel(path))
    return records


def stage_archive(a: argparse.Namespace) -> None:
    ref, gen_dir, vitasdk = ap(a.reference), ap(a.generated), ap(a.vitasdk)
    cc = resolve_cc(a.cc)
    ar = os.path.join(vitasdk, 'bin', 'arm-vita-eabi-ar')
    need_file(ar, 'VitaSDK archiver')
    # The SDK's own target root, straight from --vitasdk (never from the compiler's install dir):
    # --cc supplies the front end, VitaSDK supplies the ABI, the headers and the libraries, so no
    # desktop runtime, no SDK library path and no include hack is invented for the C stage.
    sysroot = os.path.join(vitasdk, 'arm-vita-eabi')
    if not os.path.isdir(sysroot):
        die(EXIT_REFUSED, f'missing VitaSDK sysroot for --cc: {sysroot}')
    newlib = ap(a.newlib_headers)
    if not os.path.isdir(newlib):
        die(EXIT_REFUSED, f'missing local newlib header override: {newlib}')
    entry = os.path.join(ref, 'tools', 'gamelib_entry.c')
    need_file(entry, 'upstream game library entry')
    runtime_hdr = os.path.join(ref, 'runtime')  # still behind the AOT headers, for what the AOT copy lacks
    aot_hdr = aot_include()  # the header group the generated C really includes
    for relf in AOT_HEADERS + (AOT_MEMORY_HEADER,):  # the same resolver gamelib_id uses: no header skipped
        need_file(src_path(ref, relf), 'AOT runtime header')
    for rel_src in NATIVE_SRCS:
        need_file(native_path(rel_src), 'native archive source')
    for rel_src in RUNTIME_HEADERS:
        need_file(native_path(rel_src), 'runtime native header')
    sources: list[tuple[str, str]] = []
    counts = {}
    for name, _sub, _base, _hle in MODULES:
        d = os.path.join(gen_dir, name)
        if not os.path.isdir(d):
            die(EXIT_REFUSED, f'no generated {name} directory (run the generate stage first): {d}')
        try:
            cs = sorted(f for f in os.listdir(d) if f.endswith('.c'))
        except OSError as e:
            io_die(f'cannot list {d}', e)
        if not cs:
            die(EXIT_REFUSED, f'{d} holds no generated C')
        need_file(os.path.join(d, f'{name}_table.c'), f'{name} function table')
        counts[name] = len(cs)
        sources += [(name, f) for f in cs]
    gen = read_generation_manifest(gen_dir)
    if gen.get('reference') != rel(ref) or gen.get('out') != rel(gen_dir):
        die(EXIT_REFUSED, f'{gen_dir}: manifest is from reference {gen.get("reference")!r} into '
                          f'{gen.get("out")!r}, not from {rel(ref)!r} into this directory')
    recorded = {m.get('name'): m for m in gen.get('modules') or [] if isinstance(m, dict)}
    for name, _sub, _base, _hle in MODULES:
        m = recorded.get(name)
        if m is None:
            die(EXIT_REFUSED, f'{gen_dir}: manifest records no {name} module; that run never got to it')
        if m.get('rc') != 0 or m.get('table') is not True:
            die(EXIT_REFUSED, f'{gen_dir}: {name} did not complete (rc {m.get("rc")}, table '
                              f'{m.get("table")}); a failed generation is never archived')
    policy = gen.get('instruction_policy')
    if policy != INSTRUCTION_POLICY:
        die(EXIT_REFUSED, f'{gen_dir}: manifest records instruction policy {policy!r}, not '
                          f'{INSTRUCTION_POLICY!r}; a generation without this policy (old artifact) is '
                          f'not archived as this mode')
    gid, id_text = gamelib_id(ref, policy)  # what THIS reference tree would compile against now
    if gen.get('gamelib_id') != gid:
        die(EXIT_REFUSED, f'{gen_dir}: generated against a different generator/runtime source set '
                          f'(manifest {gen.get("gamelib_id")}, current {gid}); regenerate before archiving')
    out = fresh_out(ap(a.out), [ref, gen_dir, vitasdk])
    # The AOT header group comes first, so the generated C and gamelib_entry.c both get THIS project's
    # cpu.h / vfp.h / neon_rt.h / gamelib.h and its aot_memory.h; the reference runtime directory stays
    # behind it for anything the AOT copy does not carry.  The newlib override still leads, as before.
    includes = ['-isystem', newlib, '-I', aot_hdr, '-I', runtime_hdr]
    log = os.path.join(out, 'archive.log')
    # One list for every translation unit of the archive, in archive order: the generated chunks, the
    # upstream entry, and the real native bridge, platform, kernel and dispatch C.
    units: list[tuple[str, str, list[str], list[str]]] = []  # (source, object, defines, extra flags)
    replacements = title_sources(gen_dir, out, prepare=True)
    for module, fn in sources:
        src = (ap(replacements[fn]['path']) if module == 'main' and fn in replacements
               else os.path.join(gen_dir, module, fn))
        units.append((src, os.path.join(out, 'obj', module, fn[:-2] + '.o'), [], []))
    units.append((entry, os.path.join(out, 'obj', 'gamelib_entry.o'), [f'-DGAMELIB_ID="{gid}"'], []))
    for rel_src in NATIVE_SRCS:  # strict native C; the static binder gets the same gid as the entry
        extra: list[str] = native_extra_flags(rel_src)  # strict flags where declared + the SDK pre-include
        defines: list[str] = ([f'-DGAMELIB_EXPECTED_ID="{gid}"'] if rel_src == GAMELIB_STATIC else [])
        units.append((native_path(rel_src),
                      os.path.join(out, 'obj', 'native', os.path.basename(rel_src)[:-2] + '.o'),
                      defines, extra))
    jobs = a.jobs
    objs = [obj for _src, obj, _defines, _extra in units]  # archive order: the source list, never completion
    obj_root = os.path.join(out, 'obj')
    report_path = os.path.join(out, 'compile-report.json')
    report: dict = {'stage': 'archive-compile', 'generated': rel(gen_dir), 'out': rel(out), 'jobs': jobs,
                    'units': len(units), 'dispatched': 0, 'compile': [], 'failure': None, 'driverExit': None}

    def write_compile_report() -> None:
        # Only the driver thread calls this; each worker owns just its two per-TU stream logs.
        report['completed'] = len(report['compile'])
        ordered = dict(report, compile=sorted(report['compile'], key=lambda r: r['index']))
        try:
            with open(report_path, 'w', newline='\n') as f:
                json.dump(ordered, f, indent=2, sort_keys=True)
                f.write('\n')
        except OSError as e:
            io_die('cannot write the compile report', e)

    def unit_logs(i: int) -> tuple[list[str], str, str]:
        src, obj, defines, extra = units[i]
        argv = [cc] + GEN_CFLAGS + [f'--sysroot={sysroot}'] + includes + extra + defines + ['-c', src, '-o', obj]
        stem = os.path.splitext(os.path.relpath(obj, obj_root))[0]  # keep main/sdk/native subdirs, no basename collision
        return argv, os.path.join(out, 'logs', stem + '.stdout.log'), os.path.join(out, 'logs', stem + '.stderr.log')

    def compile_one(i: int) -> tuple[int, int, list[str], str, str]:
        argv, stdout_log, stderr_log = unit_logs(i)
        try:  # the worker owns these two logs, so it also creates their directories
            os.makedirs(os.path.dirname(units[i][1]), exist_ok=True)
            os.makedirs(os.path.dirname(stdout_log), exist_ok=True)
        except OSError as e:
            io_die(f'cannot prepare the object directories for {units[i][0]}', e)
        rc = run(argv, repo_root(), stdout_log, stderr_log)  # no shell/timeout/retry; both raw streams stay separate
        try:
            with open(stdout_log, 'ab') as f:
                f.write(f'rc {rc}\n'.encode())
        except OSError as e:
            io_die(f'cannot append the rc line to {stdout_log}', e)
        return i, rc, argv, stdout_log, stderr_log

    first: tuple[int, int] | None = None
    with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
        futures: dict[concurrent.futures.Future, int] = {}
        next_i = 0

        def submit(i: int) -> None:
            futures[pool.submit(compile_one, i)] = i
            report['dispatched'] += 1

        while next_i < len(units) and len(futures) < jobs:  # bounded window: never queue all 401
            submit(next_i)
            next_i += 1
        write_compile_report()
        while futures:
            done, _pending = concurrent.futures.wait(futures, return_when=concurrent.futures.FIRST_COMPLETED)
            for fut in done:
                i = futures.pop(fut)
                failure_code = None
                detail = None
                try:
                    _i, rc, argv, stdout_log, stderr_log = fut.result()
                except SystemExit as e:  # run() refused to spawn: the compiler never ran
                    rc = None
                    argv, stdout_log, stderr_log = unit_logs(i)
                    code = e.code if isinstance(e.code, int) and e.code != 0 else EXIT_FAILED
                    state = 'spawn-failed' if code == EXIT_SPAWN else 'driver-exit'
                    failure_code = code
                    detail = f'SystemExit({e.code!r})'
                except Exception as e:  # an unexpected driver failure is a failure, never success
                    rc = None
                    argv, stdout_log, stderr_log = unit_logs(i)
                    state = f'future-error:{type(e).__name__}'
                    failure_code = EXIT_FAILED
                    detail = f'{type(e).__name__}: {e}'
                else:
                    state = 'ok' if rc == 0 else 'failed'
                    if rc:
                        failure_code = EXIT_FAILED
                rec = {'index': i, 'source': rel(units[i][0]), 'object': rel(units[i][1]),
                       'argv': argv, 'stdout': rel(stdout_log), 'stderr': rel(stderr_log),
                       'state': state, 'compilerRc': rc, 'detail': detail}
                report['compile'].append(rec)
                if failure_code is not None and (first is None or i < first[0]):
                    first = (i, failure_code)
                    report['driverExit'] = failure_code
                    report['failure'] = {'index': i, 'source': rec['source'], 'state': state,
                                         'compilerRc': rc, 'driverExit': failure_code,
                                         'detail': detail}
                write_compile_report()
            # A failure stops every new TU; already-started TUs finish naturally and keep their logs/objects.
            while first is None and next_i < len(units) and len(futures) < jobs:
                submit(next_i)
                next_i += 1
    report['dispatched'] = next_i
    write_compile_report()
    try:
        with open(log, 'wb') as dst:  # driver thread only, after drain, in units source order
            dst.write(f'# archive compile: {len(units)} units, {jobs} jobs, {report["dispatched"]} dispatched, '
                      f'{report["completed"]} completed, driverExit={report["driverExit"]}\n'.encode())
            for rec in sorted(report['compile'], key=lambda r: r['index']):
                dst.write(f'\n===== {rec["source"]} [{rec["state"]}] =====\n'.encode())
                for stream in ('stdout', 'stderr'):
                    path = rec[stream]
                    if not os.path.isabs(path):
                        path = os.path.join(repo_root(), path)
                    if os.path.isfile(path):
                        dst.write(f'--- {stream} ---\n'.encode())
                        try:
                            with open(path, 'rb') as src:
                                shutil.copyfileobj(src, dst)
                        except OSError as e:
                            io_die(f'cannot append {path} to the archive log', e)
                    else:
                        dst.write(f'--- {stream}: missing ---\n'.encode())
            if report['dispatched'] < len(units):
                dst.write(f'\n# {len(units) - report["dispatched"]} units not dispatched after failure\n'.encode())
                for i in range(report['dispatched'], len(units)):
                    dst.write(f'# not dispatched: {rel(units[i][0])}\n'.encode())
    except OSError as e:
        io_die('cannot write the archive log', e)
    if first is not None:
        i, code = first
        die(code, f'{rel(units[i][0])} failed ({report["failure"]["state"]}, compilerRc '
                  f'{report["failure"]["compilerRc"]}, driverExit {code}, jobs {jobs}); '
                  f'see {rel(report_path)} and {rel(log)}')
    archive = os.path.join(out, 'libmhgugame.a')
    rc = run([ar, 'rcs', archive] + objs, repo_root(), log)
    if rc or not os.path.isfile(archive) or os.path.getsize(archive) == 0:
        die(EXIT_FAILED, f'libmhgugame.a was not produced (rc {rc}); see {rel(log)}')
    write_record(out, {
        'stage': 'archive', 'generated': rel(gen_dir), 'out': rel(out), 'reference': rel(ref),
        'vitasdk': rel(vitasdk), 'compiler': rel(cc), 'compiler_role': 'Clang ARM C front end; '
                                                                        'target ABI, sysroot, '
                                                                        'headers and ar are '
                                                                        'VitaSDK',
        'sysroot': rel(sysroot), 'archiver': rel(ar),
        'newlib_headers': rel(newlib),
        'c_files': counts | {'gamelib_entry.c': 1, 'aot_memory.c': 1, 'native_mutex.c': 1,
                              'native_gxm.c': 1,
                              'loader.c': 1, 'gamelib_static.c': 1, 'platform_vita.c': 1,
                              'kernel.c': 1, 'boot.c': 1, 'dispatch.c': 1, 'simd_int.c': 1, 'neon.c': 1,
                              'ipc.c': 1, 'time.c': 1, 'fs.c': 1, 'etc1_store.c': 1, 'libc.c': 1,
                              'abort.c': 1, 'input.c': 1, 'audio.c': 1, 'audio_renderer.c': 1, 'movie.c': 1, 'lm.c': 1, 'am.c': 1, 'misc.c': 1, 'trace.c': 1,
                              'native_cpu_store.c': 1, 'sha256.c': 1, 'native_resources.c': 1},
        'title_units': replacements,
        'native_sources': list(NATIVE_SRCS),
        'native_source_sha256': {rel_src: sha256_file(native_path(rel_src)) for rel_src in NATIVE_SRCS},
        'native_strict_sources': list(NATIVE_STRICT),
        'native_cflags_by_source': {rel_src: native_extra_flags(rel_src) for rel_src in NATIVE_SRCS},
        'native_defines': list(NATIVE_DEFINES),
        'native_preinclude_cflags': list(NATIVE_PREINCLUDE),
        'runtime_headers': list(RUNTIME_HEADERS),
        'runtime_header_sha256': {rel_src: sha256_file(native_path(rel_src)) for rel_src in RUNTIME_HEADERS},
        'native_cflags': list(NATIVE_CFLAGS),
        'cflags': GEN_CFLAGS, 'includes': includes,
        'gamelib_id': gid, 'gamelib_id_text': id_text, 'gamelib_abi': 1,
        'instruction_policy': policy,
        'jobs': jobs, 'compile_report': rel(report_path),
        'compile': sorted(report['compile'], key=lambda r: r['index']),
        'objects': len(objs), 'archive': rel(archive), 'archive_bytes': os.path.getsize(archive),
        'archive_sha256': sha256_file(archive),
        'note': 'static ARM archive only: HLE libc/abort, IPC core/sm and the CPU/NEON/CRC helpers are '
                'compiled into the archive; target TLS-runtime, newlib and real SDK symbols remain external; '
                'no final link, no ELF/VPK; loader.c maps main+sdk through the real aot_memory.c bridge (no '
                'GUEST_BASE bias) and finalizes the three kernel_init views; kernel.c verifies those six '
                'views, maps TLS and implements the heap/range/MapMemory SVCs; dispatch.c supplies the static '
                'tables, hooks and profiler; a known original Nintendo media subsdk0 is recognized by its '
                'full 32-byte id but is NOT mapped or executed, and native media HLE is still required; '
                'unknown mod/subsdk/NRO inputs are rejected, with no interpreter; there is no boot/main '
                'caller and no SDK service run: the archive links real HLE providers for hid (input.c), '
                'audio (audio.c audout:u and audio_renderer.c audren:u) and am/apm (am.c), but no '
                'SDK-side init or device/service run is claimed; input.c is a real nn::hid HLE provider on '
                'the VitaSDK SceCtrl port 0 (the builtin pad and its FullKey style only, with no sensor, '
                'actuator, touch or external device, no HID service and no hid shared-memory page), so the '
                'game hid imports bind to it and to nothing else while any SDK-side init stays unproven; '
                'time.c is a real RTC/RNG/steady provider, but its '
                'shared clock is published only after the local, steady and genuine network contexts were '
                'all initialized from native samples, so offline Network time is not claimed and the local/'
                'steady services stay independent; the fsp-srv RomFS/save/SD file systems are '
                'compiled in but their native roots are never set here, so the archive is not a playable game',
    })
    print(f'gen_game: {rel(archive)} ({len(objs)} objects, GAMELIB_ID {gid})')


class LinkError(Exception):
    """A real link-stage failure: the report keeps the step, child rc, spawn error and raw logs."""

    def __init__(self, state: str, step: str, child_rc: int | None, argv: list[str],
                 stdout: str, stderr: str, spawn_error: str | None, detail: str):
        super().__init__(detail)
        self.state = state
        self.step = step
        self.child_rc = child_rc
        self.argv = argv
        self.stdout = stdout
        self.stderr = stderr
        self.spawn_error = spawn_error
        self.detail = detail


def canonical(path: str) -> str:
    return os.path.realpath(os.path.abspath(path))


def write_report_file(path: str, rec: dict) -> None:
    try:
        with open(path, 'w', newline='\n') as f:
            json.dump(rec, f, indent=2, sort_keys=True)
            f.write('\n')
    except OSError as e:
        io_die('cannot write the link report', e)


def write_report_or_stop(path: str, rec: dict, step: str, child_rc: int | None) -> None:
    try:
        write_report_file(path, rec)
    except OSError as e:
        os.write(2, f'gen_game link report write failed: step={step} childRc={child_rc!r} '
                    f'errno={e.errno}: {e}\n'.encode())
        die(EXIT_FAILED, f'{step}: cannot write {path}: errno={e.errno}: {e}; childRc={child_rc!r}')


def run_logged(argv: list[str], stdout_log: str, stderr_log: str,
               state: str, step: str) -> tuple[int | None, str, str | None]:
    """One real child; a log-IO failure keeps the actual child rc, and only a subprocess OSError is spawn."""
    cmd = ('$ ' + ' '.join(argv) + '\n').encode()
    try:
        p = subprocess.run(argv, cwd=repo_root(), capture_output=True)
    except OSError as e:
        spawn = f'errno={e.errno}: {e}'
        try:
            with open(stdout_log, 'ab') as f:
                f.write(cmd + f'spawn failed: {spawn}\n'.encode())
            with open(stderr_log, 'ab') as f:
                f.write(cmd + f'spawn failed: {spawn}\n'.encode())
        except OSError as le:
            raise LinkError(state, step, None, argv, stdout_log, stderr_log, spawn,
                            f'spawn failed: {spawn}; log write also failed: errno={le.errno}: {le}') from le
        return None, '', spawn
    try:
        with open(stdout_log, 'ab') as f:
            f.write(cmd)
            f.write(p.stdout)
        with open(stderr_log, 'ab') as f:
            f.write(cmd)
            f.write(p.stderr)
    except OSError as e:
        raise LinkError(state, step, p.returncode, argv, stdout_log, stderr_log, None,
                        f'log write failed after child rc {p.returncode}: errno={e.errno}: {e}') from e
    return p.returncode, p.stdout.decode('utf-8', 'replace'), None


def size_or_refuse(path: str, what: str) -> int:
    try:
        return os.path.getsize(path)
    except OSError as e:
        die(EXIT_REFUSED, f'{what}: cannot stat {path}: errno={e.errno}: {e}')


def sha256_or_refuse(path: str, what: str) -> str:
    try:
        return sha256_file(path)
    except OSError as e:
        die(EXIT_REFUSED, f'{what}: cannot hash {path}: errno={e.errno}: {e}')


def sha256_link(path: str, state: str, step: str, argv: list[str],
                stdout: str, stderr: str, child_rc: int | None) -> str:
    try:
        return sha256_file(path)
    except OSError as e:
        raise LinkError(state, step, child_rc, argv, stdout, stderr, None,
                        f'cannot hash {path}: errno={e.errno}: {e}') from e


def sdk_file(gcc: str, name: str, logs: str, libgcc: bool = False) -> str:
    argv = [gcc] + list(LINK_CFLAGS) + (
        ['-print-libgcc-file-name'] if libgcc else [f'-print-file-name={name}'])
    stdout = os.path.join(logs, 'sdk.stdout.log')
    stderr = os.path.join(logs, 'sdk.stderr.log')
    rc, text, spawn = run_logged(argv, stdout, stderr, 'preflight-failed', f'sdk-path:{name}')
    if rc is None:
        raise LinkError('preflight-failed', f'sdk-path:{name}', None, argv, stdout, stderr,
                        spawn, f'cannot spawn {argv[0]} while resolving {name}')
    if rc != 0:
        raise LinkError('preflight-failed', f'sdk-path:{name}', rc, argv, stdout, stderr, None,
                        f'{name}: gcc -print-file-name returned rc {rc}')
    path = text.strip()
    if not path or not os.path.isfile(path):
        raise LinkError('preflight-failed', f'sdk-path:{name}', rc, argv, stdout, stderr, None,
                        f'{name}: SDK path not found: {path!r}')
    return os.path.abspath(path)


def resolve_sdk_inputs(gcc: str, logs: str) -> tuple[list[dict], dict[str, str]]:
    wanted = [(n, 'startfile') for n in LINK_STARTFILES] + [(n, 'endfile') for n in LINK_ENDFILES]
    wanted += [('libc.a', 'lib'), ('libm.a', 'lib'), ('libgcc.a', 'libgcc'),
               ('libpthread.a', 'explicit-lib')]
    wanted += [(n, 'explicit-lib') for n in LINK_EXPLICIT_STUBS]
    wanted += [(n, 'auto-lib') for n in LINK_AUTO_STUBS]
    entries: dict[str, dict] = {}
    by_key: dict[str, str] = {}
    stdout = os.path.join(logs, 'sdk.stdout.log')
    stderr = os.path.join(logs, 'sdk.stderr.log')
    for name, role in wanted:
        path = sdk_file(gcc, name, logs, libgcc=(name == 'libgcc.a'))
        by_key.setdefault(name, path)
        try:
            size = os.path.getsize(path)
            sha = sha256_file(path)
            mtime = os.stat(path).st_mtime_ns
        except OSError as e:
            raise LinkError('preflight-failed', f'sdk-hash:{name}', None, [], stdout, stderr,
                            None, f'{name}: cannot hash {path}: errno={e.errno}: {e}') from e
        entry = entries.setdefault(path, {'key': name, 'path': rel(path), 'roles': [],
                                          'bytes': size, 'sha256': sha, 'mtime_ns': mtime})
        if role not in entry['roles']:
            entry['roles'].append(role)
    return sorted(entries.values(), key=lambda item: item['path']), by_key


def stage_link(a: argparse.Namespace) -> None:
    """Bind the accepted AOT archive to the separate production Native entry and the real SDK CRT.

    The archive/GID source set is not changed: the entry is a separate strict Native TU compiled
    here, never added to NATIVE_SRCS or the archive.  The SDK gcc supplies its ordinary automatic
    crti/crtbegin/crt0 ... crtend/crtn start/end files and its automatic libc/stub group; this stage
    only adds the explicit group the accepted REL already proved and records what really ran.
    """
    diagnostic = bool(getattr(a, 'diagnostic_scene', False))
    ref, archive_dir = ap(a.reference), ap(a.archive_dir)
    vitasdk = ap(a.vitasdk)
    cc = resolve_cc(a.cc)
    gcc = canonical(os.path.join(vitasdk, 'bin', 'arm-vita-eabi-gcc'))
    ar = canonical(os.path.join(vitasdk, 'bin', 'arm-vita-eabi-ar'))
    readelf = canonical(os.path.join(vitasdk, 'bin', 'arm-vita-eabi-readelf'))
    for path, what in ((gcc, 'VitaSDK gcc'), (ar, 'VitaSDK ar'), (readelf, 'VitaSDK readelf')):
        need_file(path, what)
    sysroot = os.path.join(vitasdk, 'arm-vita-eabi')
    if not os.path.isdir(sysroot):
        die(EXIT_REFUSED, f'missing VitaSDK sysroot: {sysroot}')
    newlib = ap(a.newlib_headers)
    if not os.path.isdir(newlib):
        die(EXIT_REFUSED, f'missing local newlib header override: {newlib}')
    archive = os.path.join(archive_dir, 'libmhgugame.a')
    manifest = os.path.join(archive_dir, 'manifest.json')
    need_file(archive, 'V17 AOT archive')
    need_file(manifest, 'archive manifest')
    try:
        with open(manifest) as f:
            am = json.load(f)
    except ValueError as e:
        die(EXIT_REFUSED, f'{manifest}: not readable JSON ({e})')
    if not isinstance(am, dict) or am.get('stage') != 'archive':
        die(EXIT_REFUSED, f'{manifest}: stage is not archive')
    policy = am.get('instruction_policy')
    if policy != INSTRUCTION_POLICY:
        die(EXIT_REFUSED, f'{manifest}: instruction policy {policy!r}, not {INSTRUCTION_POLICY!r}')
    gid, id_text = gamelib_id(ref, policy)
    if am.get('gamelib_id') != gid or am.get('gamelib_id_text') != id_text:
        die(EXIT_REFUSED, f'{manifest}: gid/flag text does not match the current source set')
    if am.get('gamelib_abi') != 1:
        die(EXIT_REFUSED, f'{manifest}: gamelib ABI {am.get("gamelib_abi")!r}, not 1')
    old_archive = am.get('archive')
    if not isinstance(old_archive, str) or canonical(old_archive) != canonical(archive):
        die(EXIT_REFUSED, f'{manifest}: archive path does not name {rel(archive)}')
    archive_bytes = size_or_refuse(archive, 'archive')
    archive_sha = sha256_or_refuse(archive, 'archive')
    if am.get('archive_bytes') != archive_bytes:
        die(EXIT_REFUSED, f'{manifest}: archive bytes do not match {rel(archive)}')
    if am.get('archive_sha256') != archive_sha:
        die(EXIT_REFUSED, f'{manifest}: archive sha256 does not match {rel(archive)}')
    for key, now in (('reference', ref), ('vitasdk', vitasdk), ('sysroot', sysroot),
                     ('newlib_headers', newlib), ('compiler', cc), ('archiver', ar)):
        old = am.get(key)
        if not isinstance(old, str) or canonical(old) != canonical(now):
            die(EXIT_REFUSED, f'{manifest}: {key} {old!r} is not the actual {rel(now)}')
    gen_raw = am.get('generated')
    if not isinstance(gen_raw, str) or not gen_raw:
        die(EXIT_REFUSED, f'{manifest}: no generated path')
    gen_dir = ap(gen_raw)
    if canonical(gen_raw) != canonical(gen_dir) or not os.path.isdir(gen_dir):
        die(EXIT_REFUSED, f'{manifest}: generated directory is missing: {gen_raw!r}')
    if am.get('cflags') != GEN_CFLAGS:
        die(EXIT_REFUSED, f'{manifest}: cflags do not match this build')
    if am.get('native_cflags') != list(NATIVE_CFLAGS):
        die(EXIT_REFUSED, f'{manifest}: native cflags do not match this build')
    if am.get('native_defines') != list(NATIVE_DEFINES):
        die(EXIT_REFUSED, f'{manifest}: native defines do not match this build')
    if am.get('native_preinclude_cflags') != list(NATIVE_PREINCLUDE):
        die(EXIT_REFUSED, f'{manifest}: native preinclude does not match this build')
    if am.get('native_strict_sources') != list(NATIVE_STRICT):
        die(EXIT_REFUSED, f'{manifest}: strict native source set does not match this build')
    if am.get('native_sources') != list(NATIVE_SRCS):
        die(EXIT_REFUSED, f'{manifest}: native source set does not match this build')
    if am.get('runtime_headers') != list(RUNTIME_HEADERS):
        die(EXIT_REFUSED, f'{manifest}: runtime header set does not match this build')
    expected_extra = {rel_src: native_extra_flags(rel_src) for rel_src in NATIVE_SRCS}
    if am.get('native_cflags_by_source') != expected_extra:
        die(EXIT_REFUSED, f'{manifest}: per-source native flags do not match this build')
    expected_native_sha = {rel_src: sha256_or_refuse(native_path(rel_src), rel_src) for rel_src in NATIVE_SRCS}
    if am.get('native_source_sha256') != expected_native_sha:
        die(EXIT_REFUSED, f'{manifest}: native source hashes do not match the current files')
    expected_hdr_sha = {rel_src: sha256_or_refuse(native_path(rel_src), rel_src) for rel_src in RUNTIME_HEADERS}
    if am.get('runtime_header_sha256') != expected_hdr_sha:
        die(EXIT_REFUSED, f'{manifest}: runtime header hashes do not match the current files')
    runtime_hdr = os.path.join(ref, 'runtime')
    aot_hdr = aot_include()
    includes = ['-isystem', newlib, '-I', aot_hdr, '-I', runtime_hdr]
    if am.get('includes') != includes:
        die(EXIT_REFUSED, f'{manifest}: include/flag context does not match this build')
    entry_src = native_path(LINK_ENTRY)
    if diagnostic and (LINK_ENTRY != DIAGNOSTIC_ENTRY or
                       canonical(entry_src) != canonical(native_path(DIAGNOSTIC_ENTRY))):
        die(EXIT_REFUSED, f'--diagnostic-scene only accepts the canonical diagnostic entry '
                          f'{DIAGNOSTIC_ENTRY}, not {rel(entry_src)}')
    need_file(entry_src, 'production Native entry')
    need_file(os.path.join(aot_hdr, 'boot.h'), 'boot.h')
    need_file(os.path.join(aot_hdr, 'aot_memory.h'), 'aot_memory.h')
    gen = read_generation_manifest(gen_dir)
    if gen.get('reference') != rel(ref) or gen.get('out') != rel(gen_dir):
        die(EXIT_REFUSED, f'{gen_dir}: generation manifest is for another reference/out')
    recorded = {m.get('name'): m for m in gen.get('modules') or [] if isinstance(m, dict)}
    for name, _sub, _base, _hle in MODULES:
        m = recorded.get(name)
        if m is None or m.get('rc') != 0 or m.get('table') is not True:
            die(EXIT_REFUSED, f'{gen_dir}: {name} generation is incomplete')
    if gen.get('instruction_policy') != policy or gen.get('gamelib_id') != gid:
        die(EXIT_REFUSED, f'{gen_dir}: policy/gid does not match the archive and current sources')
    game_raw = gen.get('game')
    if not isinstance(game_raw, str) or not game_raw:
        die(EXIT_REFUSED, f'{gen_dir}: generation manifest has no game path')
    game = ap(game_raw)
    if canonical(game_raw) != canonical(game) or not os.path.isdir(game):
        die(EXIT_REFUSED, f'{gen_dir}: game directory is missing: {game_raw!r}')
    modules_json = os.path.join(os.path.dirname(game), 'modules.json')
    need_file(modules_json, 'repack module metadata (build ids)')
    for name, sub, base, _hle in MODULES:
        m = recorded[name]
        nso = os.path.join(game, sub)
        need_file(nso, f'{name} NSO')
        if m.get('nso') != rel(nso) or m.get('base') != hex(base):
            die(EXIT_REFUSED, f'{gen_dir}: {name} input path/base does not match the current game tree')
        if m.get('nso_bytes') != os.path.getsize(nso) or m.get('nso_sha256') != sha256_or_refuse(nso, f'{name} NSO'):
            die(EXIT_REFUSED, f'{gen_dir}: {name} NSO bytes/sha256 do not match the current input')
        now = check_build_id(name, nso, modules_json)
        if m.get('metadata_build_id') != now.get('metadata_build_id') or m.get('header_build_id') != now.get('header_build_id'):
            die(EXIT_REFUSED, f'{gen_dir}: {name} build id record does not match the current input')
    sources: list[tuple[str, str]] = []
    for name, _sub, _base, _hle in MODULES:
        d = os.path.join(gen_dir, name)
        if not os.path.isdir(d):
            die(EXIT_REFUSED, f'{gen_dir}: no generated {name} directory')
        try:
            cs = sorted(f for f in os.listdir(d) if f.endswith('.c'))
        except OSError as e:
            io_die(f'cannot list {d}', e)
        if not cs:
            die(EXIT_REFUSED, f'{d}: no generated C')
        need_file(os.path.join(d, f'{name}_table.c'), f'{name} function table')
        sources += [(name, f) for f in cs]
    entry = os.path.join(ref, 'tools', 'gamelib_entry.c')
    need_file(entry, 'upstream game library entry')
    replacements = title_sources(gen_dir, archive_dir, prepare=False)
    if am.get('title_units') != replacements:
        die(EXIT_REFUSED, f'{manifest}: title specializations changed since archive')
    expected = [replacements[fn]['path'] if module == 'main' and fn in replacements
                else rel(os.path.join(gen_dir, module, fn)) for module, fn in sources]
    expected.append(rel(entry))
    expected += [rel(native_path(rel_src)) for rel_src in NATIVE_SRCS]
    recs = am.get('compile')
    if not isinstance(recs, list) or len(recs) != am.get('objects') or am.get('objects') != len(expected):
        die(EXIT_REFUSED, f'{manifest}: compile record count/source set does not match the archive')
    if [r.get('source') for r in recs] != expected:
        die(EXIT_REFUSED, f'{manifest}: compile record source order does not match the current tree')
    if any(r.get('state') != 'ok' or r.get('compilerRc') != 0 for r in recs):
        die(EXIT_REFUSED, f'{manifest}: a compile record is not ok/rc0')
    driver_path = os.path.abspath(__file__)
    driver_sha = sha256_or_refuse(driver_path, 'driver')
    cc_sha = sha256_or_refuse(cc, 'compiler')
    entry_bytes = size_or_refuse(entry_src, 'entry')
    entry_sha = sha256_or_refuse(entry_src, 'entry')
    out = fresh_out(ap(a.out), [ref, archive_dir, gen_dir, vitasdk, newlib])
    logs = os.path.join(out, 'logs')
    report_path = os.path.join(out, 'link-report.json')
    elf = os.path.join(out, 'mhgugame-native.elf')
    map_path = os.path.join(out, 'mhgugame-native.map')
    report: dict = {
        'stage': 'link', 'state': 'started', 'out': rel(out),
        'link_mode': 'diagnostic-scene' if diagnostic else 'production-aot',
        'diagnostic_scene': diagnostic,
        'archive': rel(archive), 'archive_bytes': archive_bytes,
        'archive_sha256': archive_sha, 'gamelib_id': gid, 'gamelib_id_text': id_text,
        'instruction_policy': policy, 'gamelib_abi': 1,
        'driver': {'path': rel(driver_path), 'sha256': driver_sha},
        'compiler': {'path': rel(cc), 'sha256': cc_sha,
                     'note': 'current compiler binary hash; the archive manifest records the path, not this hash'},
        'entry': {'path': rel(entry_src), 'bytes': entry_bytes,
                  'sha256': entry_sha, 'argv': None,
                  'stdout': None, 'stderr': None, 'rc': None},
        'link': {'argv': None, 'stdout': None, 'stderr': None, 'rc': None,
                 'mode': 'diagnostic-scene' if diagnostic else 'production-aot',
                 'whole_archive': not diagnostic, 'gc_sections': diagnostic,
                 'force_pthread_roots': not diagnostic,
                 'archive_search': 'lazy' if diagnostic else 'whole-archive'},
        'sdk_inputs': [], 'sdk_specs': None,
        'outputs': {'elf': rel(elf), 'map': rel(map_path), 'report': rel(report_path)},
        'checks': {'policy': policy, 'gid': gid, 'archive_sha256': archive_sha,
                   'source_set': True, 'flags': True, 'nsos': True,
                   'sdk_inputs': False, 'archive_members': False, 'abi': False},
        'postlink': {'owner': 'parent', 'required': [
            'nm -g --format=posix: no strong U; _start/main defined; __start/__stop_{services,hle_impls} defined',
            'readelf -SW: combined hle_impls=560, services=40, .ARM.exidx size>0; no separate input-240 section claim',
            'readelf -sW: __exidx_start/__exidx_end defined and ordered',
            'nm/readelf relocs: the 30 input entries are a real subset of the combined 69+8B anchor',
            'objdump -d --disassemble=main: real call to rt_boot_start',
            'map: crti/crtbegin/crt0/crtend/crtn and all libs recorded',
        ]},
        'failure': None,
        'boundaries': ['NoSELFNoVPKNoDeviceOrGameRun', 'NoGCNoDummySymbolsOrEmptyRegistries',
                       'AutomaticSdkStartfilesNoManualCrt0OrNostdlib',
                       'ExplicitGroupMirrorsAcceptedREL', 'GccAutoStubsRecordedNotManuallyAdded',
                       'LinkedStateMeansLdRc0Only_NotAcceptedOrPlayable'],
    }
    if diagnostic:
        report['postlink']['required'] = [
            ('readelf -sW: main and the scene roots gxm_scene_show/res_screen_show/'
             'mhgu_aot_log_line/mhgu_etc1_progress defined'),
            'readelf -sW: no strong (GLOBAL) undefined symbol',
            'readelf -sW: mhgugame_tables and _block_* are NOT defined',
            ('objdump -d --disassemble=main: real call to gxm_scene_show; rt_boot_start is not '
             'required in this diagnostic scene mode'),
            ('map: crti/crtbegin/crt0/crtend/crtn recorded; libmhgugame.a searched lazily, '
             'not --whole-archive'),
            ('diagnostic scene-only link is NOT the production AOT final-link verification and '
             'does not prove hardware boot'),
        ]
        report['postlink']['not_production_aot_verification'] = True
        report['boundaries'].append(
            'DiagnosticSceneOnly_NotProductionAotLinkVerification_NoHardwareBootClaim')
    write_report_or_stop(report_path, report, 'started', None)
    try:
        try:
            os.makedirs(logs, exist_ok=True)
        except OSError as e:
            raise LinkError('preflight-failed', 'mkdir-logs', None, [], '', '', None,
                            f'cannot create {logs}: errno={e.errno}: {e}') from e
        sdk_entries, sdk_by_key = resolve_sdk_inputs(gcc, logs)
        report['sdk_inputs'] = sdk_entries
        report['checks']['sdk_inputs'] = True
        specs_stdout = os.path.join(logs, 'sdk-specs.stdout.log')
        specs_stderr = os.path.join(logs, 'sdk-specs.stderr.log')
        specs_argv = [gcc] + list(LINK_CFLAGS) + ['-dumpspecs']
        rc, _specs_text, spawn = run_logged(specs_argv, specs_stdout, specs_stderr,
                                            'preflight-failed', 'sdk-specs')
        if rc is None:
            raise LinkError('preflight-failed', 'sdk-specs', None, specs_argv, specs_stdout,
                            specs_stderr, spawn, 'gcc -dumpspecs could not be spawned')
        if rc != 0:
            raise LinkError('preflight-failed', 'sdk-specs', rc, specs_argv, specs_stdout,
                            specs_stderr, None, f'gcc -dumpspecs rc {rc}')
        report['sdk_specs'] = {
            'argv': specs_argv, 'stdout': rel(specs_stdout),
            'sha256': sha256_link(specs_stdout, 'preflight-failed', 'sdk-specs-hash',
                                  specs_argv, specs_stdout, specs_stderr, rc),
            'gcc': {'path': rel(gcc),
                    'sha256': sha256_link(gcc, 'preflight-failed', 'gcc-hash',
                                          specs_argv, specs_stdout, specs_stderr, rc)},
            'auto_stub_resolution': 'fixed current-SDK list only; the final map proves actual participation',
        }
        members_stdout = os.path.join(logs, 'archive-members.stdout.log')
        members_stderr = os.path.join(logs, 'archive-members.stderr.log')
        members_argv = [ar, 't', archive]
        rc, members_text, spawn = run_logged(members_argv, members_stdout, members_stderr,
                                             'preflight-failed', 'archive-members')
        if rc is None:
            raise LinkError('preflight-failed', 'archive-members', None, members_argv,
                            members_stdout, members_stderr, spawn, 'ar t could not be spawned')
        if rc != 0:
            raise LinkError('preflight-failed', 'archive-members', rc, members_argv,
                            members_stdout, members_stderr, None, f'ar t rc {rc}')
        members = [line for line in members_text.splitlines() if line]
        expected_members = [os.path.basename(str(r.get('object', ''))) for r in recs]
        if members != expected_members:
            raise LinkError('preflight-failed', 'archive-members', rc, members_argv,
                            members_stdout, members_stderr, None,
                            'archive member order/set does not match the manifest compile records')
        report['checks']['archive_members'] = True
        abi_stdout = os.path.join(logs, 'archive-abi.stdout.log')
        abi_stderr = os.path.join(logs, 'archive-abi.stderr.log')
        abi_argv = [readelf, '-h', '-A', archive]
        rc, abi_text, spawn = run_logged(abi_argv, abi_stdout, abi_stderr,
                                         'preflight-failed', 'archive-abi')
        if rc is None:
            raise LinkError('preflight-failed', 'archive-abi', None, abi_argv, abi_stdout,
                            abi_stderr, spawn, 'readelf could not be spawned')
        if rc != 0:
            raise LinkError('preflight-failed', 'archive-abi', rc, abi_argv, abi_stdout,
                            abi_stderr, None, f'readelf rc {rc}')
        abi_lines = abi_text.splitlines()
        n_elf32 = sum(1 for line in abi_lines if 'Class:' in line and 'ELF32' in line)
        n_v7 = sum(1 for line in abi_lines if 'Tag_CPU_arch:' in line and 'v7' in line)
        n_vfp = sum(1 for line in abi_lines if 'Tag_ABI_VFP_args:' in line and 'VFP registers' in line)
        if (n_elf32, n_v7, n_vfp) != (am['objects'],) * 3:
            raise LinkError('preflight-failed', 'archive-abi', rc, abi_argv, abi_stdout,
                            abi_stderr, None,
                            f'ABI counts ELF32={n_elf32} v7={n_v7} VFP={n_vfp}, expected {am["objects"]} each')
        report['checks']['abi'] = {'elf32': n_elf32, 'v7': n_v7, 'vfp': n_vfp}
        entry_obj = os.path.join(out, 'obj', 'aot_main.o')
        entry_stdout = os.path.join(logs, 'aot_main.stdout.log')
        entry_stderr = os.path.join(logs, 'aot_main.stderr.log')
        # The entry banner must describe the link that really happened: only a diagnostic
        # (gc-sections + lazy archive search) link may claim the game AOT library was not linked.
        link_mode_defines = ['-DMHGU_DIAGNOSTIC_SCENE_LINK=1'] if diagnostic else []
        compile_argv = ([cc] + GEN_CFLAGS + [f'--sysroot={sysroot}'] + includes +
                        list(NATIVE_CFLAGS) + list(NATIVE_DEFINES) + list(NATIVE_PREINCLUDE) +
                        link_mode_defines +
                        ['-c', entry_src, '-o', entry_obj])
        try:
            os.makedirs(os.path.dirname(entry_obj), exist_ok=True)
        except OSError as e:
            raise LinkError('compile-failed', 'mkdir-obj', None, compile_argv,
                            entry_stdout, entry_stderr, None,
                            f'cannot create {os.path.dirname(entry_obj)}: errno={e.errno}: {e}') from e
        if diagnostic:
            # Diagnostic scene-only link: a normal archive search extracts only the native
            # scene objects the entry really needs; --gc-sections drops unreferenced sections.
            # No whole-archive and no -u roots retained only for the full AOT game library.
            link_argv = ([gcc] + list(LINK_CFLAGS) +
                         ['-Wl,-q', '-Wl,--gc-sections', f'-Wl,-Map,{map_path}', '-o', elf,
                          entry_obj, archive] +
                         ['-Wl,--start-group', sdk_by_key['libpthread.a']] +
                         [sdk_by_key[name] for name in LINK_EXPLICIT_STUBS] +
                         ['-lc', '-lm', '-lgcc', '-Wl,--end-group'])
        else:
            link_argv = ([gcc] + list(LINK_CFLAGS) +
                         ['-Wl,-q', '-Wl,--no-gc-sections', f'-Wl,-Map,{map_path}', '-o', elf, entry_obj,
                          '-Wl,--whole-archive', archive, '-Wl,--no-whole-archive'] +
                         [f'-Wl,-u,{sym}' for sym in LINK_FORCE_PTHREAD] +
                         ['-Wl,--start-group', sdk_by_key['libpthread.a']] +
                         [sdk_by_key[name] for name in LINK_EXPLICIT_STUBS] +
                         ['-lc', '-lm', '-lgcc', '-Wl,--end-group'])
        report['link']['actual_flags'] = {
            'whole_archive': not diagnostic,
            'gc_sections': diagnostic,
            'keep_relocations': True,
            'force_pthread_roots': [] if diagnostic else list(LINK_FORCE_PTHREAD),
            'archive_search': 'lazy' if diagnostic else 'whole-archive',
            'start_group': ['libpthread.a'] + list(LINK_EXPLICIT_STUBS) +
                           ['libc.a', 'libm.a', 'libgcc.a'],
        }
        report['entry']['argv'] = compile_argv
        report['link']['argv'] = link_argv
        report['entry']['stdout'] = rel(entry_stdout)
        report['entry']['stderr'] = rel(entry_stderr)
        report['state'] = 'preflight'
        write_report_or_stop(report_path, report, 'preflight', None)
        rc, _entry_out, spawn = run_logged(compile_argv, entry_stdout, entry_stderr,
                                           'compile-failed', 'compile')
        report['entry']['rc'] = rc
        if rc is None:
            raise LinkError('compile-failed', 'compile', None, compile_argv, entry_stdout,
                            entry_stderr, spawn, 'entry compiler could not be spawned')
        if rc != 0:
            raise LinkError('compile-failed', 'compile', rc, compile_argv, entry_stdout,
                            entry_stderr, None, f'entry compile rc {rc}')
        report['state'] = 'compiled'
        write_report_or_stop(report_path, report, 'compiled', rc)
        link_stdout = os.path.join(logs, 'link.stdout.log')
        link_stderr = os.path.join(logs, 'link.stderr.log')
        report['link']['stdout'] = rel(link_stdout)
        report['link']['stderr'] = rel(link_stderr)
        rc, _link_out, spawn = run_logged(link_argv, link_stdout, link_stderr,
                                          'link-failed', 'link')
        report['link']['rc'] = rc
        if rc is None:
            raise LinkError('link-failed', 'link', None, link_argv, link_stdout,
                            link_stderr, spawn, 'SDK gcc link could not be spawned')
        if rc != 0:
            raise LinkError('link-failed', 'link', rc, link_argv, link_stdout,
                            link_stderr, None, f'SDK gcc link rc {rc}')
        if not os.path.isfile(elf):
            raise LinkError('link-failed', 'elf-missing', rc, link_argv, link_stdout,
                            link_stderr, None, 'link rc 0 but no ELF was produced')
        try:
            elf_bytes = os.path.getsize(elf)
        except OSError as e:
            raise LinkError('link-failed', 'elf-stat', rc, link_argv, link_stdout,
                            link_stderr, None, f'cannot stat {elf}: errno={e.errno}: {e}') from e
        if elf_bytes == 0:
            raise LinkError('link-failed', 'elf-empty', rc, link_argv, link_stdout,
                            link_stderr, None, 'link rc 0 but the ELF is empty')
        report['outputs']['elf_bytes'] = elf_bytes
        report['outputs']['elf_sha256'] = sha256_link(elf, 'link-failed', 'elf-hash',
                                                      link_argv, link_stdout, link_stderr, rc)
        if diagnostic:
            sym_stdout = os.path.join(logs, 'elf-symbols.stdout.log')
            sym_stderr = os.path.join(logs, 'elf-symbols.stderr.log')
            sym_argv = [readelf, '-sW', elf]
            rc, sym_text, spawn = run_logged(sym_argv, sym_stdout, sym_stderr,
                                              'postlink-failed', 'diagnostic-symbols')
            if rc is None:
                raise LinkError('postlink-failed', 'diagnostic-symbols', None, sym_argv,
                                sym_stdout, sym_stderr, spawn,
                                'readelf could not be spawned for the diagnostic symbol closure')
            if rc != 0:
                raise LinkError('postlink-failed', 'diagnostic-symbols', rc, sym_argv,
                                sym_stdout, sym_stderr, None,
                                f'readelf -sW rc {rc} for the diagnostic symbol closure')
            defined: dict[str, str] = {}
            strong_undefined: list[str] = []
            for line in sym_text.splitlines():
                fields = line.split()
                if len(fields) < 8 or not fields[0].endswith(':') or not fields[0][:-1].isdigit():
                    continue
                name = fields[7]
                if not name or name.startswith('$'):
                    continue
                if fields[6] == 'UND':
                    if fields[4] == 'GLOBAL':
                        strong_undefined.append(name)
                    continue
                defined.setdefault(name, f'{fields[4]}:{fields[3]}:{fields[6]}')
            missing = [s for s in DIAGNOSTIC_REQUIRED_SYMBOLS if s not in defined]
            forced = [s for s in DIAGNOSTIC_FORBIDDEN_SYMBOLS if s in defined]
            forced += sorted(n for n in defined
                             if any(n.startswith(p) for p in DIAGNOSTIC_FORBIDDEN_PREFIXES))
            problems = []
            if missing:
                problems.append('missing defined scene roots: ' + ', '.join(missing))
            if strong_undefined:
                problems.append('strong undefined symbols: ' +
                                ', '.join(sorted(set(strong_undefined))))
            if forced:
                problems.append('refusing a lightweight diagnostic success: game AOT forced into '
                                'the final ELF: ' + ', '.join(sorted(set(forced))))
            closure = {
                'mode': 'diagnostic-scene',
                'argv': sym_argv, 'stdout': rel(sym_stdout), 'stderr': rel(sym_stderr), 'rc': rc,
                'required_defined': list(DIAGNOSTIC_REQUIRED_SYMBOLS),
                'missing_required': missing,
                'strong_undefined': sorted(set(strong_undefined)),
                'forced_game_code': sorted(set(forced)),
                'problems': problems,
                'not_production_aot_verification': True,
            }
            report['checks']['diagnostic_scene'] = closure
            write_report_or_stop(report_path, report, 'postlink', rc)
            if problems:
                raise LinkError('postlink-failed', 'diagnostic-symbols', rc, sym_argv,
                                sym_stdout, sym_stderr, None, '; '.join(problems))
        report['state'] = 'linked'
        write_report_or_stop(report_path, report, 'linked', rc)
        if diagnostic:
            print(f'gen_game: {rel(elf)} (diagnostic scene-only link rc 0; unused game AOT not '
                  'linked; not production AOT verification; no SELF/VPK/device run)')
        else:
            print(f'gen_game: {rel(elf)} (link rc 0; not accepted/playable; no SELF/VPK/device run)')
    except LinkError as e:
        if e.step == 'compile':
            report['entry']['rc'] = e.child_rc
        elif e.step == 'link':
            report['link']['rc'] = e.child_rc
        report['state'] = e.state
        report['failure'] = {'step': e.step, 'childRc': e.child_rc, 'spawnError': e.spawn_error,
                             'argv': e.argv, 'stdout': e.stdout, 'stderr': e.stderr,
                             'detail': e.detail}
        write_report_or_stop(report_path, report, e.step, e.child_rc)
        code = EXIT_SPAWN if e.child_rc is None and e.spawn_error is not None else EXIT_FAILED
        die(code, f'{e.step}: {e.detail}; see {rel(report_path)}')


def main() -> int:
    root = repo_root()
    p = argparse.ArgumentParser(description=DESCRIPTION)
    sub = p.add_subparsers(dest='stage', required=True)
    g = sub.add_parser('generate', help='run the maintained tools/aot AOT generator into a fresh directory')
    a = sub.add_parser('archive', help='cross-compile generated C into a fresh libmhgugame.a')
    for s in (g, a):
        s.add_argument('--reference', default=os.path.join(root, 'references', 'MHGURecomp'))
        s.add_argument('--out', default=os.path.join(root, 'build', 'mhgu-gen', 'game-v1'))
    g.add_argument('--game', default=os.path.join(root, 'references', 'repacks', 'switch_pack', 'updated'))
    a.set_defaults(out=os.path.join(root, 'build', 'vita-aot-game', 'game-v1'))
    a.add_argument('--generated', default=os.path.join(root, 'build', 'mhgu-gen', 'game-v1'))
    a.add_argument('--vitasdk', default=os.environ.get('VITASDK', '/usr/local/vitasdk'))
    a.add_argument('--newlib-headers',
                   default=os.path.join(root, 'build', 'vita-local-deps', 'vita-newlib-headers-0da3cb1dbdb8'))
    a.add_argument('--cc', default='clang',
                   help='ARM C front end for this stage: a bare name is resolved off PATH, a full path '
                        'is used as given. VitaSDK gcc 10 cannot build the generated C (musttail, '
                        '__builtin_bitreverse32); the sysroot, headers and arm-vita-eabi-ar stay VitaSDK.')
    a.add_argument('--jobs', type=int, choices=range(1, 5), default=1,
                   help='ARM C compile workers for this archive (1..4, default 1); each TU keeps its own '
                        'stdout/stderr logs and ar member order stays the source-list order')
    link_parser = sub.add_parser('link', help='link the fresh archive with the separate production Native entry into an intermediate game ELF')
    link_parser.add_argument('--reference', default=os.path.join(root, 'references', 'MHGURecomp'))
    link_parser.add_argument('--archive-dir', required=True,
                   help='directory holding the accepted libmhgugame.a and its manifest.json')
    link_parser.add_argument('--out', required=True,
                   help='fresh directory for the intermediate ELF, map and link report')
    link_parser.add_argument('--vitasdk', default=os.environ.get('VITASDK', '/usr/local/vitasdk'))
    link_parser.add_argument('--newlib-headers',
                   default=os.path.join(root, 'build', 'vita-local-deps', 'vita-newlib-headers-0da3cb1dbdb8'))
    link_parser.add_argument('--cc', default='clang',
                   help='ARM C front end for the separate production Native entry; the link itself is '
                        'the real VitaSDK gcc with its ordinary automatic startfiles')
    link_parser.add_argument('--diagnostic-scene', action='store_true', default=False,
                   help='DIAGNOSTIC ONLY, not a game-route replacement: link only the canonical '
                        f'{DIAGNOSTIC_ENTRY} native scene entry with ordinary lazy archive '
                        'extraction and --gc-sections; the full AOT game archive is not '
                        '--whole-archive linked and mhgugame_tables() must stay out')
    args = p.parse_args()
    if args.stage == 'generate':
        stage_generate(args)
    elif args.stage == 'archive':
        stage_archive(args)
    else:
        stage_link(args)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
