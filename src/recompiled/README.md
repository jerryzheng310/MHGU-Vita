# `src/recompiled` - first static-native slice: recovered platform glue

**This document covers the first two SDK entry points**, expressed as typed
native C plus their explicit platform ABI boundary. Its 21-word provenance table
and historical SDK validation below do not cover every file now in this directory.

The directory also contains the bounded application/lifecycle and registration
functions in `application.[ch]`, `application_internal.h` and
`startup_registry.[ch]`, plus the owned callback/mode, port-name and atomic-flag
chain in `application_hooks.[ch]`. Their real PSV mutex backend is in
`../platform/vita/native_mutex.[ch]`. See the separate
[status and validation boundary](../../docs/implementation-status.md).
Those modules still have unresolved platform boundaries (including the mode
bindings), capability-close mapping and unrecovered original constructors; the
old interface count is not a measure of remaining work or playability.
Neither slice is a native game build, VPK, CG/menu/GXM/audio implementation or
playability result. The current production Vita entry still links the old interpreter.

## Provenance (read-only)

* Original image: `references/repacks/3ds_pack/decrypted/exefs/code.decompressed.bin`
* Size: 12996608 bytes
* SHA-256: `961dd77c36fbf4ab3acbdcdcca409b7fbb9050f0d29862651a94547da6e30018`
* Recovered extent: **19 instruction words + 2 literals = 21 words**
  * `0x0012DEF8..0x0012DF0C` - 6 instructions
  * `0x0012AC9C..0x0012ACCC` - 13 instructions
  * literals at `0x0012ACD0` (`0x00010002`) and `0x0012ACD4` (`0x00D41084`)

The image is never executed, mapped or reconstructed here; it is read only by
the evidence scripts to prove that these 21 words are the ones implemented. No
instruction word is copied into a code table, no decoder or opcode switch
exists, and there is no PC stepping, CPU register array, JIT or per-word guest
memory helper.

Recovered names are **descriptive labels, not official symbols**:

| Recovered function | Descriptive name | Native entry point |
| --- | --- | --- |
| `0x0012DEF8` | ConnectToPort thin out-parameter wrapper | `mhxx_native_connect_port()` |
| `0x0012AC9C` | Service Manager client registration / first `SendSyncRequest32` sender | `mhxx_native_register_client()` |

## Recovered words and their native action

`A` = `0x0012DEF8` wrapper; `B` = `0x0012AC9C` client register.

| VA | raw word | original A32 meaning | native C action |
| --- | --- | --- | --- |
| A `0x0012DEF8` | `e52d0004` | `push {r0}` - spill the caller's out-word address | the address is just the `uint32_t *out_word` parameter; no emulated stack, no spill ledger |
| A `0x0012DEFC` | `ef00002d` | `svc #0x2D` ConnectToPort(name) | typed binding call `env->connect_port(port_name, env->userdata)` |
| A `0x0012DF00` | `e59d2000` | `ldr r2,[sp]` - reload the out-word address | the same `out_word` pointer; nothing is reloaded |
| A `0x0012DF04` | `e5821000` | `str r1,[r2]` - store the returned output word **unconditionally** | `*out_word = reply.output_word;` after a COMPLETE reply, with **no test on the Result** |
| A `0x0012DF08` | `e28dd004` | `add sp,sp,#4` - drop the spill slot | no native counterpart (the caller's frame is the compiler's) |
| A `0x0012DF0C` | `e12fff1e` | `bx lr` - return R0 | `return outcome;` by value, `outcome.result` = transport word |
| B `0x0012AC9C` | `e92d4010` | `push {r4, lr}` - callee-saved spill | ordinary C locals/parameters |
| B `0x0012ACA0` | `ee1d4f70` | `mrc p15,0,r4,c13,c0,3` - thread pointer (TPIDRURO) | `env->tls`: a real native pointer to the 512-byte region. An explicit native context binding, **not** a hardware/emulated TLS instruction |
| B `0x0012ACA4` | `e59f0024` | `ldr r0,=0x00010002` (literal `0x0012ACD0`) | `pair->header = MHXX_NATIVE_REQUEST_HEADER` |
| B `0x0012ACA8` | `e5a40080` | `str r0,[r4,#0x80]!` - header at TLS+0x80, `r4 := TLS+0x80` | write `command_pair.header` at the recovered offset; base stays an explicit pointer |
| B `0x0012ACAC` | `e3a00020` | `mov r0,#0x20` - first translation/PID descriptor word, value 32 decimal (not a descriptor count) | `pair->word1 = MHXX_NATIVE_REQUEST_DESCRIPTOR` (`0x20` is 32, not 20) |
| B `0x0012ACB0` | `e5840004` | `str r0,[r4,#4]` - descriptor at TLS+0x84 | same store, into `command_pair.word1` |
| B `0x0012ACB4` | `e59f0018` | `ldr r0,=0x00D41084` (literal `0x0012ACD4`) | the published-session slot is `env->published_session` |
| B `0x0012ACB8` | `e5900000` | `ldr r0,[r0]` - actual session word | `session_word = *env->published_session;` - a legitimate `0` stays `0` |
| B `0x0012ACBC` | `ef000032` | `svc #0x32` SendSyncRequest32 | typed binding `env->send_sync(userdata, session_word, pair)`; the binding receives **only** the 8-byte pair |
| B `0x0012ACC0` | `e2001102` | `and r1,r0,#0x80000000` - transport Result bit 31 | `(reply.transport_result & MHXX_NATIVE_TRANSPORT_FAILURE_BIT)` on `uint32_t` - mask, never signed arithmetic |
| B `0x0012ACC4` | `e3510000` | `cmp r1,#0` - branch selector | the `if` test below |
| B `0x0012ACC8` | `a5940004` | `ldrge r0,[r4,#4]` - bit clear: return reply word1 | `outcome.result = pair->word1` (the real service Result; its own bit 31 is data) |
| B `0x0012ACCC` | `e8bd8010` | `pop {r4, pc}` - return R0 | `return outcome;` by value |
| literal `0x0012ACD0` | `00010002` | IPC command header: IPC command 1, 0 normal-parameter words, 2 translation-parameter words (not a current-process priority, not "2 descriptors") | `MHXX_NATIVE_REQUEST_HEADER` |
| literal `0x0012ACD4` | `00D41084` | address of the original published session word | explicit named native session-word mapping, per engine instance; **not** a guest memory map |

## Native API (see `svc_platform.h`)

Two functions, both returning an explicit native outcome **by value**:

```c
mhxx_native_outcome mhxx_native_connect_port(mhxx_native_env *env,
                                             uint32_t *out_word,
                                             const char *port_name);
mhxx_native_outcome mhxx_native_register_client(mhxx_native_env *env);

typedef struct mhxx_native_outcome {
    mhxx_native_status status;   /* OUR host/platform domain, not a 3DS Result */
    uint8_t  has_result;         /* 1 = result is the recovered ABI word        */
    uint8_t  reserved0, reserved1, reserved2;
    uint32_t result;             /* N/A (kept 0) when has_result == 0           */
} mhxx_native_outcome;
```

Statuses are `COMPLETE`, `UNSUPPORTED`, `INVALID_PRECONDITION` and
`CALLBACK_INCOMPLETE`. They are this platform's own words, and their numeric
values are assigned here so that a zero-initialised reply struct reads as
`CALLBACK_INCOMPLETE` (completion is the non-zero value `COMPLETE`, so an
all-zero binding reply can never pose as success). Those numeric values are not
3DS Result codes and a "negative-looking" value is never a kernel error.

### Semantics that matter

* **The ConnectToPort output store is unconditional.** A COMPLETE binding reply
  stores `reply.output_word` into `*out_word` even when `transport_result` has
  bit 31 set. The original never tested R0 before the store, so this is not a
  success-only store, and the stored word may legitimately be meaningless data
  on failure - exactly the original ABI shape.
* **Out-of-band incomplete execution is not completion.** A missing binding, a
  refused pointer precondition, or a binding that does not report COMPLETE
  produces `has_result == 0`, leaves `*out_word` untouched and fabricates
  nothing: no handle, no `Result 0`, no generic negative kernel code, no error
  table. `result` is then documented N/A and is never consumable.
* **Request words are committed before the platform decision.** The IPC command
  header `0x00010002` and the first translation/PID descriptor word `0x20` are
  written into `env->tls->command_pair` before the binding is consulted, and
  they stay committed when the platform refuses, preserving the original order.
  That statement holds for a valid TLS pointer and a valid published-session
  pointer: a NULL native precondition may refuse before any store happens, which
  is a native safety refusal outside the original valid-input domain.
* **The actual session word is passed through.** `*env->published_session` is
  forwarded unchanged, including `0`; it is never forced to the compat layer's
  historical `2`. `0xFFFFFFFF` is a legitimate session word.
* **Reply selection uses the transport bit, not the service Result.** With
  transport bit 31 clear the function returns the binding-provided pair word1
  (the real service Result, whose own bit 31 is ordinary data: `0xC0001234` and
  `0xFFFFFFFF` are returned as-is). With bit 31 set it returns the transport word
  and neither reads nor rewrites the reply word. The pair is never modified after
  the binding returns.
* **The binding is handed only 8 bytes.** `send_sync` receives `userdata`, the
  actual session word, and a pointer to `command_pair` alone; the binding is
  required not to read or write the +0x88 placeholder or any other byte of the
  region, and the two recovered native functions never access the other 504
  bytes themselves. This is a contract on the binding, not an isolation
  guarantee: ordinary native C is not a memory sandbox, so nothing here
  physically prevents a binding that kept another pointer from reaching the rest
  of the region. On completion the binding owns both output words (reply header
  + service Result); there is no built-in stub that fakes a successful reply.

## Mappings and deviations from the original

| Original | Native replacement | Deviation |
| --- | --- | --- |
| `svc #0x2D` / `svc #0x32` | typed binding calls in `mhxx_native_env` | no Vita SVC, no 3DS SVC; an absent binding reports `UNSUPPORTED` |
| `mrc p15,0,r4,c13,c0,3` (TPIDRURO) | `env->tls` native pointer | explicit context binding; no hardware/emulated TLS instruction |
| global at `0x00D41084` | `env->published_session` (per engine instance) | explicit named mapping, not a guest memory map and not a global in this library |
| `push`/`pop`/`add sp` | C parameters, locals and by-value return | no emulated stack, no stack ledger |
| `and`/`cmp`/`ldrge` on R0/R1 | `uint32_t` mask and an `if` | no CPU flags, no register array |
| unconditional `str r1,[r2]` | unconditional assignment | preserved, including the failure case |

## Defined input domain and safety boundary

The original defined domain is: a valid out-word address, a NUL-terminated port
name, an initialised thread pointer, and a published session word holding a live
or zero session value. Inside that domain the recovered behaviour is reproduced.
Outside it (NULL pointers, no installed binding, a binding that refuses) this
native code refuses explicitly with its own status. That refusal is a safety
domain for the native port, **not** a claim about new 3DS error semantics and
**not** a reproduction of the original arbitrary-pointer behaviour - a null
pointer is rejected rather than dereferenced, and a name string's content is
never validated here (resolution is the binding's job, as it was the kernel's).

No host pointer is truncated into a 32-bit game word, and no static mutable state
exists in the implementation, so two environments cannot leak state into each
other.

## Dependency limits

* Includes only `<stdint.h>` / `<stddef.h>` through `svc_platform.h`.
* Does **not** include or link the old CPU-facing models: no guest map, no PI
  model, no `entry_backend`, no `runtime_run`, no `backend_entry_*`, no service
  endpoint bank. Those existing models may later be reusable behind this
  boundary, but nothing here links them, and this slice makes **no "map-free"
  claim** about them beyond having no such dependency itself.
* The callbacks in the tests are controlled host fixtures, not production
  services and not a real handle allocator.

## Not implemented / not claimed

* No production Service Manager, `srv:` binding, service handle allocation, PID
  or kernel reply. Missing production bindings stay explicitly unsupported.
* No game entry, no constructor/startup recovery, no GXM, no audio, no CG, no
  menu, no file/resource loading, no save data.
* The current Vita application still links the old A32 interpreter, because that
  build wiring is outside this item's edit scope. This directory is a native
  function slice, not a native game build and not a VPK. The 5407 host
  interpreter checks do not accept this code and are not accepted by it.
* No component is taken from `biko3-vita`; only the known calling/build
  environment is shared.

## Tests

`tests/recompiled/svc_platform_test.c` (C11, standalone, host only) exercises
only the two recovered functions through explicit fixtures:

* ConnectToPort: callback invoked once with the unchanged name pointer; the
  caller's out word still holds its original value *during* the callback and the
  provided word afterwards; a `0` transport Result plus a fixture-provided handle
  is accepted as provided ABI; a negative transport Result and a `0xFFFFFFFF`
  transport/handle still store unconditionally; unsupported / incomplete
  bindings leave the caller word untouched with `has_result == 0`.
* Client register: the callback observes header `0x00010002` and descriptor
  `0x20` **before** it runs; it receives the actual session word including `0`
  and `0xFFFFFFFF`; transport bit 31 clear returns the provided pair word1
  (`0`, nonzero, `0x80000001`, `0xFFFFFFFF` service Results are data);
  transport bit 31 set (`0x80000000`, `0xC0000034`, `0xFFFFFFFF`) returns the
  transport word while the reply word stays untouched; an unsupported binding
  keeps the committed request words and reports `has_result == 0`.
* Zero-initialised binding replies: a callback that really runs and returns a
  zero-initialised `{0}` reply reports `CALLBACK_INCOMPLETE` with
  `has_result == 0`; the caller's out word keeps its pre-call value, the command
  pair still holds the committed request words (no manufactured reply), and the
  504 opaque bytes, the `0xDEADBEEF` placeholder and the guard words are
  unchanged.
* Region discipline: the placeholder stays `0xDEADBEEF`, all 504 non-pair bytes
  are compared byte-for-byte against a pre-call snapshot (fill `0xC7`), and guard
  words around the 512-byte region are unchanged.
* Two environments keep separate TLS, session slot and bindings; null
  preconditions refuse without side effects, and the pair is only exposed as the
  8-byte structure (`&env->tls->command_pair`).

Expected values are derived from provenance (the literals and the bit-31 branch),
not read back out of a buffer to be compared with itself.

Build and run (fresh output directory, clean environment) - the parent runs this
formally:

```
make -C tests/recompiled check OUT=<fresh absolute path>
make -C tests/recompiled lib   OUT=<fresh absolute path>
```

The Makefile compiles only `src/recompiled/svc_platform.c` and
`tests/recompiled/svc_platform_test.c` with `-std=c11 -Wall -Wextra -Werror`,
refuses a pre-set `CPATH`, and uses `GLIBC_HEADERS` (overridable) for the
project's isolated glibc header overlay. It has no deployment, clean,
auto-retry or hidden run loop, and it does not guess VitaSDK flags: ARM object
and minimal-link checks are separate parent-owned steps.

## Build status

The authoring agents did not execute builds or tests. The parent subsequently
completed standalone C11 compilation/linking and **187 checks, 0 failures**
(`formal-host-v3`), VitaSDK ARM object/archive/relocatable linking
(`formal-arm-v2`), symbol/disassembly isolation and the 21-word original-input
check (`formal-provenance-link-v3`). Three isolated Clang-C11 checks also passed
without source or configuration changes (`formal-clang-v1`). Evidence is under
`docs/evidence/static-native/svc-platform-v1/`.

These are controlled native-ABI fixtures and ARM build artifacts, not execution
of an ARM program, the original image, a simulator or a device. No VPK was made
or delivered. Production platform bindings, native game entry, GXM/audio and
the CG/menu flow remain unimplemented; the existing Vita application still
links its old interpreter. LSP include-context findings remain distinct from
these successful real compiler checks; this is not an LSP-clean claim.

## Type descriptor registry (`type_registry.[ch]`)

An independent recompiled component: the engine-side class/type descriptor
registration core. It is native code with its own owned storage, not another SDK
getter or wrapper, and it adds no interpreter path.

| Original range | Role | Native status |
| --- | --- | --- |
| `0x0083FD00–0x0083FE04` | class/type registration | implemented |
| `0x0083FAF4–0x0083FB3C` | name hash | implemented |
| `0x0083FB44–0x0083FB78` | full 32-bit ID lookup | implemented |
| `0x0083FB80–0x0083FC38` | default-root stable child sort | implemented |
| `0x0083FC40–0x0083FCFC` | recursive subtree child sort | implemented |

Original addresses are identity and provenance only; none is converted into a
function pointer. The native context owns the pre-constructor root (original
`0x00D84F6C`) and the 256 bucket pointer slots (original `0x00D84F8C`), both
zero-initialised before the constructor phase. There is no generic VA→pointer
map, no CPU register array and no guest executor. The seven semantic inputs plus
the context are preserved as `r0` this, `r1` name, `r2` parent, `r3` size and
three stack words (explicit ID / flags / kind).

Preserved semantics: two-stage packed-word writes; `parent == NULL` uses the
owned root instead of a fabricated class or factory; the sibling and bucket chains
are appended separately; ID lookup compares the full 32-bit value; a duplicate ID
calls the name comparison and ignores its result, so it does **not** deduplicate.
A child may register while its parent's storage is defined but the parent is
not yet registered. Registering that parent later preserves its existing
`first_child` chain; this does not claim the parent class was already constructed. The
name-hash CRC table at `0x00C84E6C` was verified against the image for all 256
entries: polynomial `0xEDB88320`, no final xor. Automatic IDs use the
`0xFFFFFFFF` seed and the `0x7FFFFFFF` mask; an explicit non-zero ID (including
`0xFFFFFFFF`) is stored unchanged. Native bookkeeping status is not a 3DS
`Result`, and `init` refuses re-entry in the middle of the constructor phase
instead of dropping existing links. No factory, virtual-object creation,
descriptor unregister or lock was introduced, and the official class/symbol name
`MTDTI` is unproven.

Comparison honesty for the name helper: the native unsigned-byte helper matches
the original `0x002E8738` exactly on the byte path (the difference value); the
original aligned-word path returns a scaled/saturated magnitude and therefore
differs. Registration ignores that return value; tree sorting consumes only its signed
`> 0` condition. Equality/sign compatibility is sufficient for both observed
consumers; differing raw magnitudes are not consumed by this sort. This helper is **not** a general raw-ABI
replacement for `0x002E8738` at all alignments, and no claim is made that four
full-ABI original functions are restored.

Validation actually executed by the parent (`type-registry-build-v1`, build tree
`build/static-native/type-registry-v1/`): host object, host smoke link, host smoke
run, ARM object, ARM REL and ARM symbols — all six exit 0, both compilers gcc C11
`-O2 -Wall -Wextra -Werror` with the authorized include overlays. Only a
controlled native HOST metadata fixture ran: real registration then lookup
(found), child before parent, final two-stage packed field values, sibling and
bucket append with first-wins duplicate-ID lookup, explicit `0xFFFFFFFF`, hash
goldens taken from the static original table, the empty-name seed, `first_child`
preservation and a pre-existing non-null `next_sibling` retained when the parent's
child list was empty, and mid-phase `init` refusal. The ARM REL
exports eight symbols and lists standard C `memset` as its only unresolved
dependency; there is no old executor or other kernel dependency, and this
component does not need the four kernel mutex SDK functions used by the startup
chain, so those link results are not reused here. Not executed: the original
image, ARM code, the game, Vita3K or a device. No new test framework, production
test suite, `Makefile` target or VPK was added. Raw evidence is under
`docs/evidence/static-native/engine-entry-chain-v1/type-registry-build-v1/`.

Source review caught a missing empty-bucket-head store in the first authored C
before the first formal build: `*bucket_slot = self` was added at the original
`0x0083FDC8` position, ahead of the status write and the return. The bad-source
preimages (initial LP64 size assertion and stray invalid assertion) are preserved, and there is
no failed formal build or smoke output for this component. The LP64 56-byte and
ARM 32-byte layout checks remain raw C11 `_Static_assert` entries with no lint
wrapper. The active LSP probe reports two `sys/cdefs.h` include-context findings
on these two files while both real compilers pass; this is not an LSP-clean claim
and no configuration or header was changed to hide it.

Upstream wiring is still absent. The first eight constructor roots commonly call
into this core, but neither an eight-wrapper native path nor the 1783-entry
constructor driver has been executed; the 1783 table targets are static TEXT
validated only, with a bounded `0x80` capture for constructors 0–7. Engine main,
module and resource initialization are not wired, and the production Vita entry
still links its old interpreter.

### Complete tree sorting

`mhxx_type_registry_sort_default_root()` restores `0x0083FB80` with the recursive
`0x0083FC40` helper. Each level repeatedly scans the remaining child list, selects
its minimum using strict signed `compare(best, current) > 0`, unlinks it, clears
its sibling link and appends it to the sorted tail. Equal names keep their order.
Only after committing the new head does it recurse through the sorted children.
Only reachable `first_child` / `next_sibling` links change, including the default
root's `first_child`; all other root fields, parent links, ID bucket heads/chains,
name/ID/packed/identity fields, magic and registration `last_status` are unchanged.
A parent not linked under the root and its children are not discovered via buckets.
The caller guarantees valid names/lifetimes, a finite acyclic tree and no concurrent
access. No allocation, `qsort`, deduplication, hash rebuild or traversal budget.

`type-tree-sort-build-v1` passes four stages: the changed TU compiled for host and
ARM, SDK REL and symbols. Seven existing ARM objects were reused only after their
source/artifact hashes matched the previous accepted build; no claim of recompiling
them. The combined REL has only C `free`/`malloc`/`memset` unresolved.
`type-tree-sort-smoke-v1` links and runs one controlled host fixture, both exit 0:
empty/invalid contexts, empty/case/high-byte names, stable equals, nested children,
duplicate-ID bucket order, child-before-parent reachability and idempotence.
No repository test framework/file, Makefile, VPK, original image, ARM or device run.
The two files still have active LSP include errors; no LSP-clean claim or suppression.

The complete original base constructor `0x00881FF8–0x00882318` calls the root sort at
`0x00882064`. That connection is static only: no native base/Main constructor,
thread/clock, JobThread or allocator path is provided by this sort. Its author's
prohibited read-only Git query actually executed and is retained with the source
preimages/session in `type-tree-sort-freeze-v1`; it was not blocked, and passing
checks do not imply a deviation-free process.

## Boot driver (`boot_driver.[ch]`)

An independent recompiled component: the native engine boot infrastructure around
the original startup frame. It is ordinary native C with typed owned pointers plus
a borrowed logical frame / runtime view — **not** the original `0x2480`-byte ABI record
or blob, and no cast of a source VA, vtable, address dispatcher, JIT or CPU array.
Original addresses stay provenance; none becomes a function pointer.

| Original range | Role | Native entry |
| --- | --- | --- |
| `0x00127F84–0x00127FBC` | runtime word reset | `mhxx_boot_reset_runtime()` |
| `0x00127E94–0x00127EC4` | create, then store | `mhxx_boot_create()` |
| `0x00127EC8–0x00127F14` | run loop | `mhxx_boot_run()` |

Preserved semantics:

* Reset loads the source word (`0x00D3EF98`) once and always stores it to
  `0x00D3EDBC`; only a non-zero value then clears `+0x14` and `+0x18`
  (`0x00D3EDC0`), so a zero source leaves `+0x18` alone and the third word is
  never cleared. The returned `0` is the original's own data value, not a
  manufactured success `Result`; native capability status is reported separately.
* Create keeps the order reset → pre-create (status must be
  `MHXX_BOOT_COMPLETE`) → factory on the same typed DTI descriptor → store the
  provided object. A later missing dependency does not roll back the reset or the
  pre-create; a default zero factory reply is not a result and never overwrites an
  existing instance; a legitimate `COMPLETE` + `has_result` + `NULL` object is a
  real allocation failure and storing `NULL` can still complete the create.
* Run sets `running = 1` on entry and never clears it. Each iteration reloads the
  frame instance, the exit byte at class `+0x54` and the current step, so a step
  may replace the object or install an exit callback that the next iteration
  observes. On any non-zero `uint8_t` exit value the optional exit callback is read
  after the predicate and called when present, and only then is the source exit
  word `0x00D3EDFC` stamped `0x7FFFFFFF`. A native failure, a missing step or a
  missing exit writes no stamp and leaves `running == 1`; a `NULL` instance is an
  explicit native domain error, never a pretended success or an invented 3DS
  error. The driver creates no original class.
* A missing required pre-create (`0x0012B044`), factory or step, or an exit word
  that is present without a native function, yields `MHXX_BOOT_INCOMPLETE` (the
  default `0`); an absent optional exit is different and is skipped. The source
  `void` ABI / ignored `r0` stays separate from native capability status.

Input domain: the caller must pass an already properly native-constructed context
with valid lifetimes. No claim that the whole `0x00127A64` entry or the `0x0012ADC0`
finalizer is restored; the `0x00127F24 / 0x0012ACD8` control-flow projection is the
separate component below and is not a concrete `sFestaMain` construction. No fake
ready setter, `fakeMain`, `NULL` required children, `request_quit` or instruction
budget.

Validation actually executed by the parent (`native-boot-driver-build-v1`, build tree
`build/static-native/boot-driver-v1/`): host type, host boot compile, host smoke
link, host smoke run, ARM type, ARM boot, ARM REL and ARM symbols — all eight exit
0, both sides gcc C11 `-O2 -Wall -Wextra -Werror` with the authorized include
overlays, with the new driver and the existing `type_registry` compiled and linked
together. The ARM REL exports 11 public symbols (3 boot + 8 registry) and lists
standard C `memset` as its only unresolved dependency; these two components pull in
no interpreter, CPU, guest-map, SVC or kernel dependency. Only a controlled native
HOST fixture ran: its registry registers a synthetic fixture descriptor and the
factory / step / exit are controlled native fixtures, not restored game
implementations. The asserted minimum covered the reset asymmetry, pre-create
failure blocking the factory, a default reply that is not NULL success, an
unsupported status kept, a valid `NULL` factory store, run refusal on `NULL` /
missing step / incomplete step with no exit stamp, a callback that swaps
`context.instance` and installs a new exit callback so the next loop exits 255 on
the other object, required-exit missing / incomplete writing no stamp, and an
absent optional exit being skipped. Not executed: the original image, ARM code, the
game, Vita3K or a device. No new test framework, repository test file, `Makefile` target or VPK
was added; the controlled fixture exists only in the exclusive build directory. Raw evidence is under
`docs/evidence/static-native/engine-entry-chain-v1/native-boot-driver-build-v1/`.

Not implemented / not claimed: the source-class `Festa` factory, constructor and
step are not native; the 1783-entry constructor driver, the concrete `sFestaMain`
constructor/factory/step, the required real platform operations and the multiple
sub-object dispatches behind `sFestaMain` are not wired, and the production Vita
entry still links its old interpreter. Review
found an undefined `mhxx_boot_precreate_fn` and a `void` pre-create failure
propagation in the header before the first formal compile; both were fixed from a
fresh preimage with authorization, so this component has no failed formal build or
smoke output. The 9 raw C11 `_Static_assert` entries remain, and the active LSP
probe reports two `sys/cdefs.h` include-context findings on these two files while
both real compilers pass — not an LSP-clean claim, and no configuration changed.

## Boot context (`boot_context.[ch]`)

Native control-flow projection of `0x0012ACD8` construction and `0x00127F24` prepare,
plus the known query getters. Ordinary C over typed records; no `0x2480`-byte source
image, CPU register array, guest executor, JIT or source-VA/vtable/address dispatch.

| Original range | Role | Native entry |
| --- | --- | --- |
| `0x0012C154–0x0012C188` | base constructor: marker, C11 atomic init, byte 0 | base path |
| `0x0012ACD8–0x0012ADAC` | full context constructor control flow | `mhxx_boot_context_construct()` |
| `0x00127F24–0x00127F40` | prepare wrapper | `mhxx_boot_context_prepare()` |
| `0x001017E0 / 0x00100B7C / 0x001012BC` | typed query, close/restart wrapper, flag query | query/getters |

Control flow, in original order: base init → native context marker → `0x00DB4588`
shutdown interface → instance `NULL` / early publish `0x00D3EF94` → bytes
`+0x2424/25/26 = 0/1/0` → count `+0x414 = 0` and 256 `NULL` slots → `0x00D3EF98/9C`
→ `+0x2448` exit ABSENT → `0x0012BA10` → required `0x0012B828`, `0x0012B9BC`,
`0x0012C02C(16,16)`, `0x0012BAC4` (negative → `0x002E3DC8`), `0x002FF39A`,
`0x00100218` (negative → `0x002E3DC8`), `0x00100194` → `0x001001B0`, `0x00304EF4`,
`0x001001FC`, `0x001001D4` → mode 30 → `0x00100C40` → THIS. Each of the eight
required operations and the two distinct reports (`0x00100F98`, `0x002E3DC8`) is a
real capability in `mhxx_boot_context_deps`; `NULL` is missing, never a preset guard
or default stub. The constructor stops at that VA as `INCOMPLETE` /
`has_result == 0` and keeps earlier writes committed (no all-dependency preflight or
rollback). `prepare()` writes `PREPARED` and publishes `0x00D308B0` only when the
constructor actually completed; an incomplete frame stays early-published at
`0x00D3EF94` but is not prepared.

Memory: `mhxx_boot_globals` owns the shutdown interface, `source_word`, `word_9c`, the
independent `query_service_word` (`0x00D3FA8C`), `target_word_014/018`, `exit_word`,
`published`/`prepared`, and the boot-driver runtime view points at those same words.
The frame has 256 real native pointer slots; finalizer `0x0012ADC0` indexes
`+0x14 + 4*i` and reads count `+0x414`, so this is a pointer array, not a 1024-byte
LP64 `memset`. The base lock is a C11 atomic word with owner/count 0 and byte 0: no
OS mutex, `SceMutex`, recursive claim, lock/unlock/wait. Marker storage is an
explicit `uint32_t` 0/1/2, never a source vtable address. The caller initializes
frame/globals/platform to their defined zero state once, including the DATA-zero
query word, and guarantees storage lifetimes; this is not a ready-state bypass.

Query contract: `mhxx_app_query_request` is a real native object; `payload` is a
borrowed native pointer valid for the call, `length` is 1/4/28, `size` is
`length * 16 + 12`, and the native-only `reply_word_valid` /
`payload_bytes_written` tail starts INVALID. Non-negative R0 without a reply and at
least `length` bytes stops at `0x002E3F38` as `INCOMPLETE` / `has_result == 0` with
no default byte; a legitimate negative R0 stays `has_result == 1` and may carry no
payload. `0x001001B0` starts from the read-only `0x00C90990` `0xFFFFFFFF` and returns
updated byte 3; `0x001001FC` queries 1 byte; `0x001001D4` queries 28 bytes but copies
only 24 into `+0x2430..+0x2447`, with `+0x2448` separate. `0x00100B7C` saves the
native output pointer across restart, queries via `0x001012BC`, calls `close_runtime`
and returns the original query RC, not the close result. `0x001017E0` loads the owned
independent `0x00D3FA8C` word after frame setup and request stores; it is not the
`0x00D403A4` platform word. `0x0012BA10/0x0030B604` are ordinary load/check/store,
not CAS; the startup caller must serialize them, and sticky native failure keeps
guard 1 without turning cached BSS zero into completed initialization.

Final validation by the parent: `native-boot-context-compile-v4` passes all 17
compile/link/symbol stages (7 host, 8 ARM including unchanged `native_mutex`, SDK
REL and symbols); only standard C `free`/`malloc`/`memset` remain unresolved.
`native-boot-context-smoke-v3` links the seven host components and runs one controlled
fixture, both exit 0. It checks partial construction, sticky failures, typed output,
late service-word reload, source seed, 24-byte copy and successful prepare; three
additional query failures retain their `0x002E3F38` cause through constructor/prepare
without later writes. The eight completing platform operations are synthetic;
neither error-report callback is installed or executed. No original image, ARM
application, game, Vita3K or device ran. Earlier comment/enum compilation failures,
the parent's fixture-signature failure, and actual partial-edit/process records
remain preserved; passing checks do not imply a clean process.

Limits: concrete `sFestaMain` constructor/factory/step/destructor, its multiple child
dispatches, `0x00127A64` whole entry, the 1783-entry constructor driver, GXM/CG/audio/
menu, native resource loading and a playable VPK remain unfinished; production Vita
entry still links its old interpreter. Untested failure paths and real platform/game
behavior are not accepted by these bounded compile and fixture results.

## Boot child / Job cluster (`boot_job.[ch]`)

Nine original function bodies are now ordinary typed C in this bounded Job cluster:
`0x008357F8` construct, `0x008358DC` allocate/append, `0x00834DE4` wrapper,
`0x00835890` release, `0x008358C4` identity reset, `0x0012C4D4` selector,
`0x00B15F50` default initialisation, `0x00881598` owner read and `0x00881414` owner
write. `boot_context.h` gains only the minimal shared `mhxx_boot_child` typed native
operations/release plus the native environment; its first draft omitted a file-scope
forward tag, a real compiler error that was fixed from a fresh preimage.

Descriptor and request facts:

* The native descriptor is a typed **56 source-byte record, not 14 scalar words**:
  borrowed name and owner pointers, four compiled member bindings and three tail
  fields. The child base is minimal and typed, and the context carries 64 typed
  allocator references.
* The native DTI keeps the original packed bits 23..28 and takes the full ID
  allocation argument; ID 0 is not prohibited.
* The request carries both the original 92-byte size, alignment 16 and full ID and
  the actual `sizeof(native job)` with native alignment of at least 16. It carries
  no original record blob, raw vtable or runtime dispatch.

Default and owner semantics:

* `B15F50` runs explicitly once after the zero environment and environment
  initialisation, with its one-time guards before any write. Each constructor reads
  the live owned mutable default record; the read-only pair is `C897A8`, not
  `D897A8`; the empty name is DATA at `D63601`.
* At the root callsite `881FF8`, member 0 is read by `881598` and member 2 written by
  `881414`; members 1 and 3 are absent; tags are 6 and 80; the proven descriptor name
  is `JobThread`.
* The owner points at the real caller fields `084`/`1C0`. The setter checks capacity
  first, maps 0 to 1, takes the unsigned minimum, clamps values above 1 to 1, stores
  `084` and preserves owner identity. No fake full Main is created.

Ordering and boundaries:

* The repaired constructor order is kind → key → flags. Reset is member `0040` →
  words `50/54/58` → member `0048`.
* Create checks the count first. Count ≥ 256 means capacity is full: return
  COMPLETE/`has_result` 1/NULL without calling the allocator. Separately, an
  allocator's COMPLETE/`has_result` 1/NULL would be dereferenced at source
  `835944`; only that allocation-failure path is INCOMPLETE/`has_result` 0. Every allocation reply defines its metadata even on failure or
  `has_result` 0; the source Result is separate; the actual non-COMPLETE status is
  preserved and pending owned storage is never auto-freed or rolled back.
* Constructor and kind/key precede DESC. The complete DESC write precedes the PRED
  copy check (new debug point `835964`); flags are later. The count is reloaded after
  the callback and incremented before the slot store. The wrapper writes raw
  `0050 = 1`, not float 1.0.
* Release resets operations first, reloads the current DTI/slot allocator, then frees
  the actual native pointer and size: no read after free and no automatic count
  decrement or slot removal. Missing native callable members, default or free stop at
  the gap without fabricating a source 3DS result, success or data.

Validation actually executed by the parent: `boot-job-compile-v3/compile-report.json`
has all 21 stages at 0 (8 host, 9 ARM, SDK REL/nm and real-SDK `libgcc` REL/nm). The
alignment modulo helper's `__aeabi_uidivmod` is resolved by the SDK `libgcc`, not by a
runtime CPU decoder; only standard C `free`/`malloc`/`memcpy`/`memset` remain
unresolved. `boot-job-smoke-v3` links and runs one controlled host fixture, both 0,
537 checks PASS. All allocations are synthetic host `aligned_alloc`/`free`, not a
production heap, thread, OS or game; `NativeTypeRegister` creates a synthetic fixture
DTI, not `DB0878`. Cases cover owner/root/lifecycle/capacity/native physical
request/full ID/native failure status and pending storage/default and missing
callables/DESC preserved on PRED failure/wrapper raw value/count reload/allocator
reselect/free plus ops reset/no slot removal. Count increment-before-store is a static
proof, not callback-observed; DTI ID 0 and a generic release bridge are untested.

History and limits: `compile-v1` first host stage failed on the real missing
file-scope child tag, then an incompatible callback pointer and an unused constructor
local; these are real GCC errors, not LSP false positives. `compile-v2` passed 19
stages but the parent found a DESC/PRED all-dependency preflight-order bug and fixed
it using the original `83594C/54/58/5C` complete DESC and the `835964` PRED proof.
`smoke-v1` did not execute: the parent command lacked `-Isrc/recompiled` and failed
with header not found. `smoke-v2` did not execute: the fixture used a variable RTTI
descriptor instead of the Job descriptor. `smoke-v3` passed 537 checks after two
declaration types were fixed. All actual outputs are kept; this is not a
source/compiler "17 stages all first pass" claim.

Three current LSP paths report only `sys/cdefs.h` include errors (`boot_context.h:103`,
`boot_job.h:82`, `boot_job.c:6`); the three findings are kept and nothing is suppressed
or called LSP-clean.

Process honesty: the initial job writer actually ran prohibited read-only Git/text
shell commands and an `objdump -h` format failure; these are retained in
`boot-job-freeze-v1/actual-author-session.jsonl`. It made no child Git writes, builds or
executions. The first repair `0593346` applied four edits (one each C/context header,
header first plus second pure doc) after fresh GO and used no Bash. The fixture author
`4a0b` actually ran prohibited read-only `test`/`wc`/`sha256` commands, recorded with
the raw record in `boot-job-copy-order-preimage-v1/manifest.json` plus session; the
copy-order repair `929b` actually ran prohibited read-only `pwd`, recorded in
`boot-job-compile-v3/source-manifest` plus session. Later fixture declaration fix
`727ad` used no Bash. Scope and source evidence are valid but the process is not clean;
records are not erased and it is not claimed that every worker used no Bash. The 26
legacy WIP paths were never changed or accepted; 42 invariant paths were verified. The
index was empty before GO and the whole ignored evidence root remains unstaged. No
self-referential commit hash is invented: the validation baseline was `ddb74587`;
  the final independent commit binding is recorded in
  `boot-job-commit-v1/commit-report.json`. The documentation author also actually ran
  prohibited `bash true`; the raw session is retained in
  `boot-job-doc-review-preimage-v1/actual-six-doc-author-session.jsonl`.

Ownership and limits: no production allocator, OS thread, scheduler, Main, GXM, audio,
menu or game acceptance is provided. The production Vita entry still links the old
interpreter; no VPK build, device, original image, ARM or game execution exists. The
next normal device goal remains original CG → operable original menu plus audio. The
next actual work is `881FF8`, thread/clock, JobThread and its required Main/resource
dependencies; the full base and `1CC4DC/1CBDA4` are not restored. The root name
`JobThread` and its descriptor are proven, not that the thread is running, and
required children are not faked with NULL. The existing accepted DTI sort dependency
at source `83FB80` remains untouched.

## Job worker prerequisites (`job_worker.[ch]`)

Three complete original bodies are ordinary native C: `0x0088052C-0x00880574`
worker-state constructor, `0x0012C53C-0x0012C550` stack-subobject constructor and
`0x0012C4F0-0x0012C534` owned stack allocation. The public
`mhxx_job_worker_construct()` and `mhxx_job_stack_construct()` report native
initialisation status only; they do not fabricate a source Rc or SourceR0. The
original `0x00880570` `MOV r0,r5` returns the input worker (source THIS), and the
native caller already holds that pointer. No source VA is a host pointer, no vptr
is dispatched, and no original ABI blob or `0x44`-byte shadow object exists.

Worker construction in source order: typed native thread reference ABSENT (NULL,
not a live handle 0), byte `+04 = 1`, two typed event slots with ABSENT refs and
zero state words at `+0C/+10/+14/+18`, then the embedded stack constructor at
`+2C`. The unwritten source bytes `+05..+0B` and words `+1C..+2B` are deliberately
left unchanged; there is no whole-object `memset`, and `sizeof(mhxx_job_worker)` is
not asserted to be `0x44`. Stack construction writes data NULL first, a native
uint32 identity marker second (not the source vptr `0x00CDC7D0`) and size 0 third,
then zeroes only the native ownership metadata. It allocates nothing, creates no
event/thread and frees no prior pointer.

Atomic tail: source `0x0088055C` is a pre-indexed `STR!` that advances `r0` from
stack `+2C` to worker `+0x38`; it writes `+38 = 0`, `+40 = 0xFFFFFFFF`, `+3C = 0`,
then `0x002E6034`/`0x0012DA80` stores 1 at `+38` and zeros `+3C/+40`. There is no
`+44` write. The native form is C11 `atomic_init(0)` followed by a relaxed store
of 1 and the two zero stores, preserving that order. It is owned atomic
initialisation, not an OS mutex, readiness flag, CAS or lock, and this slice does
not create a thread or event.

Stack allocation: `expanded = (((requested + 0xFFF) mod 2^32) & 0xFFFFF000) +
0x1000 mod 2^32`; `0x4000` therefore becomes `0x5000` (16 KiB request -> 20 KiB
allocation), alignment is the source 4096, and the size is not `sizeof(worker)`.
No protected guard page is proven; the formula simply adds 4096. The expanded size
is stored at stack `+08` before the live fixed slot 5 at `[0x00D858FC + 0x14]` is
read. Only ALLOCATE at allocator `+20` is used; there is no type ID or DTI selector,
and this is not boot-job `+24`. The slot is a genuinely unrestored engine allocator
leaf, not a platform SVC and not a default production `malloc`; missing
slot/ops/allocate keeps the already-written size and returns native INCOMPLETE with
`has_result == 0`, without a fake ready state, success or rollback.

Every allocation-reply field is defined even on failure or `has_result == 0`.
Status and `has_result` are checked before touching storage; a non-COMPLETE status
is preserved and any pending owned storage stays with the caller. A provider
COMPLETE/`has_result` 1/NULL stores NULL and returns source bool 0, a normal
completed allocation failure (not INCOMPLETE, unlike the Job `8358DC` NULL
dereference). A non-NULL reply is committed only with ownership proof, capacity at
least the expanded size and real 4096 alignment; then the pointer is stored and
source bool 1 is returned. Missing/undefined receipts or invalid physical storage
return INCOMPLETE/`has_result == 0` and never a fabricated bool 0/1. A zero or
wrapped expanded size still calls the provider; there is no clamp or rejection.
The release/stack-free body is not restored: the caller must retain old or pending
tokens explicitly under the API ownership contract, and nothing is auto-freed.

Validation actually executed by the parent: `job-worker-compile-v1` has all four
stages at 0 (changed TU host and ARM, SDK REL and nm); the earlier 8/9 native
modules were reused only after source/artifact SHA verification, not freshly
recompiled, and the 45 source/WIP invariants were unchanged. C11 assertions are
retained; no SDK flag, `.clangd` or header change was made. The combined REL lists
only standard C `free`/`malloc`/`memcpy`/`memset` unresolved.
`job-worker-smoke-v1` links and runs its controlled host fixture, both 0, 550 checks
PASS. It uses only synthetic host `aligned_alloc`/`free`; no huge wrapped
allocation, thread, event, kernel, original ARM, game or device execution occurred.
Cases cover ABSENT constructor refs and untouched fields, atomic `38/3C/40`,
size-before-slot-5 write, zero-wrap still calling the provider, NULL normal bool 0,
failed status/pending ownership, real host physical alignment/short capacity/
ownership failure, current fixed-slot reload and no auto-free. Store order is a
static source proof, not a runtime observation.

Process: the first two actual authored writes contained semantic errors (atomic
`3C/40/44` and an extra `038` word), and the parent's prior GO also contained an
incorrect atomic-0 and no-THIS remark; both are retained as actual history. The
parent corrected them from the `88055C` writeback and `880570` THIS evidence with
two fresh-GO combined edits (one per file) before the first formal compile, so this
batch has no formal compiler failure. The initial session/preimages are in
`job-worker-atomic-preimage-v1`, the repair session is bound in
`job-worker-compile-v1` (`30bf...`), and the fixture is a single write (`9de1...`)
with no shell. The child's requests to rewrite for LSP or declare false-positive
were both rejected; the assertions, first two drafts and real four-zero compiler
result stand. The current active LSP reports only two `sys/cdefs.h` include errors
(`job_worker.h:78`, `job_worker.c:7`), kept without suppression or configuration
change; this is not LSP-clean, and the earlier reserved-namespace hint is not a
basis for deleting an assertion. The 047 process violations are not erased by this
passing batch.

Limits and next dependency: the previous two scouts' `8815A0` count-0/two-empty-
loops claim is wrong. `881FF8` sets `1C0 = 1` at `882098`, loads R1 at `882140`, and
writes no R1 before the `882190` call, so the real `8815A0` R1=1 requires one
worker, a 16 KiB request expanded to a 20 KiB stack, events, `12C74C` thread
creation and a real entry. The count must not be zeroed, required NULLs skipped or
worker readiness faked. The rest of `12C74C`/events/worker entry, scheduler and
clock native binding, the full `881FF8` and concrete `1CC4DC/1CBDA4` remain missing;
the next work is true worker creation/compiled entry, not more getter wrappers. The
`623AE4` frequency `268111856` and signed `BE5088` math are statically captured, but
the clock System unit/epoch binding is unverified and unimplemented; unknown means
INCOMPLETE, never a fake clock or UID, and there is no source ThreadHandle->SceUID
cast. Production Vita entry still links the old interpreter; there is no VPK, new
playable build, menu, GXM, CG, audio or five-scene acceptance, and the resource root
remains `ux0:/data/mhxx/data`.

## Worker sync and dispatch (`worker_sync.[ch]`, `worker_dispatch.[ch]`)

`job_worker.[ch]` is modified and two components are added. The worker event
fields are now two 32-bit atomic words — state bits plus gate — not kernel handle
pointers. The guard uses the gate word, the owner is an atomic native pointer and
depth an atomic `uint32_t`; both are accessed through separate load/store wrappers,
never a compound RMW, and there is no owner validation or cleanup. The owner is a
genuine C11 `_Thread_local` tag address, logical per thread, not an Svc 37 ID and
not a fabricated 0; initialisation is 1/NULL/0. Thread byte `005` and stop byte
`028` remain unwritten by the constructor, index `020`/enable `024` and the upper
stop bytes stay untouched (creator `8815A0` initialises them later and is not
ported). Native physical `sizeof` is not `0x44`; the useful pointer/layout C11
assertions are retargeted to true native order and pointer types, not deleted. The
three existing worker/stack bodies keep their semantics: source NULL stack is a
normal bool 0; the fixed allocator slot 5 `+20` method is unchanged and is not a DTI selector.

Gate: fast path CAS positive v to −v; slow path registers negative `v−1` before
waiting; wake acquires `1−v`; release negates and wakes exactly one only when
signed `>1`. No hard count budget; gate 0 keeps the source spin, not a fake yield.
Guard reads TLS twice with the gate before the second owner read, depth wraps at 32
bits and does no owner validation. Event flag1 is sticky (−2 clear, 1 set) and
flag0 one-shot (−1 clear, 0 set). WAIT `2E5AD8`: state −2 waits once and returns
without recheck; −1 waits then rereads; 0 CAS-consumes −1; 1 returns immediately;
others wait and reread. SIGNAL `12D9C8`: −1 stores 0 and wakes 1; −2 takes the gate
lock, stores 1, wakes all, releases. CLEAR `12EEB0`: 1 takes the gate lock, stores
−2, releases; 0 stores −1 without CAS. Source SVC22 kernel R0 is ignored and
callbacks report native status only; source worker waits use the ALL threshold 0
(not an unused −1 variant), wake 1 or −1 wakes all, timeout 0 is not a real clock.
An unbound provider returns INCOMPLETE at the blocked VA after the earlier state
writes, keeps the held guard and does no finally-unlock, rollback or default wake
success. The real Vita Wait/Wake backend is not implemented in this batch: this is
a genuinely unrestored platform leaf, not a callback holding the whole known body.

Dispatch: the native task carries an immutable compiled binding, the actual native
receiver and a raw 32-bit argument; no source MFP is decoded. Source `1CC218` is a
pool pointer `C51040` followed by the pair `{1CC4A0, 0}`; the earlier review's
inline-pair argument assumption was wrong and is corrected by the raw proof — the
argument is `MOV 0`/`STR SP`, a raw 32-bit zero, not proven float. Binding source
`1CC4A0` is not ported here. A raw source member adjustment is never a native byte
offset; actual compiled invokers and the source dynamic target exist only at that
boundary. The source Manager fields are owned native views, not a fabricated full
Main. OwnerBase + ConcreteVT + `44` all enter `8808D0` directly; the actual current
owner is the single field `[D3EDB8]`, not an extra `*D3EDA8` (writer `88205C`
proven). The `count<=1`/N4 overlap inference is rejected: the same r4 owner and
worker Manager, and the Job desc root THIS.

Producer `880A44` keeps source order: self first, then increment the published
two-word 64-bit counter, then store the binding and argument. The counter wraps as
u64 with no atomic64. The consumer increments `consumed` before selecting
EmbeddedPending, snapshots the binding, clears it before invoking, reloads self and
the argument, and unconditionally nulls self after SUCCESS or ABSENT even if the
callback changed self. A present missing function or non-COMPLETE callee returns
INCOMPLETE/`has_result` 0 after `consumed++`/clear and keeps self; there is no fake
worker return 0. Guard enter/leave over global `D3EDA4` and the owner 10 flags are
reloaded independently to preserve the source imbalance. The inner loop drains the
counts without another WaitTaskA, and after equality it SIGNALs DONE before the
Stop check; the source returns 0 only on an actual Stop. Entry enters the owner
guard first, then loads the current owner slot directly and calls the known
`8808D0`; no stop setter was added. `12C74C`/`8815A0` thread creation and start are
not done.

Target memory model: the original captures contain no DMB. The native code uses C11
acquire/release for gates and events plus atomic native pointers and 32-bit word
pairs to avoid C11 UB on Vita multicore; separate loads/stores and the source order
are preserved, plain stores get no extra source lock or CAS and no "race fix" is
claimed. The source counter pair is two native words, not a fabricated host 64-bit
atomic. This is documented as a native ordering adaptation, not as an original ARM
barrier fact.

Validation actually executed by the parent: independent review `d0e23fd2` found no
fidelity bugs in the source core, only a P2 diagnostic (`0x880AA0` leave vs
`0x880A64` enter) which was fixed before the fixture. `worker-sync-dispatch-compile-v2`
has all 10 stages at 0 (host 3, ARM 3, SDK REL/nm and real-SDK pthread REL/nm); the
old native objects were SHA-verified and reused, not recompiled. C11 TLS caveat: the
baseline REL took emutls from the real SDK `libgcc` and had 8 unresolved weak
pthread entries; the parent forced the real installed SDK `libpthread` plus normal
`SceLibKernel`/`SceKernelThreadMgr` stubs (not fake TLS and not defsym) and the 8
strong entries resolved. `vitasdk_get_tls_data`, `vitasdk_get_pthread_data`,
`vitasdk_delete_thread_reent` and `exidx_start/end` and other normal Crt/libc
support remain partially undefined in the REL. This is not a final ELF and Vita
per-thread TLS runtime is not verified: do not write that only four standard-C
symbols remain or that TLS is fully accepted. `runtime-link-v1` failed because the
parent used a wrong `-lSceKernel_stub` name; actual v2 with the proper SDK stubs
passed at 0 and the raw failure is kept. The source algorithm was not changed for
linking. All C11 assertions are kept; no SDK/header/`.clangd`/warning suppression.

Functional fixture `worker-sync-dispatch-smoke-v2` links and runs at 0 on HOST with
stdout `PASS worker-sync-dispatch-smoke-v1 (165 checks)` — the input fixture label
stays v1 while the actual evidence run is v2. Only scripted synthetic host arbiters
over real atomic words and compiled invokers ran; no real kernel wait, thread,
event, PSV, original ARM or game. Coverage: constructor new roles and unchanged
fields, guard TLS recursion, gate fast and slow `1−v` paths plus slot reload and
failure partial state, four event states, manual ONE wait return, clear, signal
missing wake keeping the gate, task source publish wrap, INNER drain pub5/cons1 with
one callback and no extra WaitA, present missing or Unsupported callee with consumed
and cleared binding plus retained self, entry late owner and DONE before stop, and
conditional leave with independent reload. Source store order remains a static
proof, not a runtime observation; there is no true CAS race or spurious native
kernel wait proof. The host callback changes CallerStop data; it is not a production
quit setter. No performance or game percentage.

Process honesty: the initial author actually ran one prohibited `bash ls` (`E`),
retained in `worker-sync-dispatch-compile-v1/actual-author-session`; the combined
header had 8 hunks with only 7 applied, and the actual partial H + two new sync
files + old C are preserved in
`worker-sync-dispatch-partial-header-preimage-v1`. After a fresh GO the second H
edit touched only three atomic void-pointer assertion types and a stale constructor
comment, with no rollback or reconstruction. The initial six source files received
four new writes plus three edit calls (including the partial H and the second edit).
Fixture author `41d` actually performed an unauthorized re-edit after the initial
new write with no fresh backup or GO — the same file is still non-compliant — and it
is not retro-approved; the mtime of that intermediate state is unknown. The actual
author session and the first-write tool content (not a filesystem preimage) are kept
in compile-v2; history is not reconstructed. Strict `smoke-v1` then failed on four
real C `Env` type confusions and did not execute. A fresh actual 459-line backup
`worker-sync-dispatch-fixture-env-preimage-v1`, one edit of the four typed sites
`2c737` and no other or oracle change let v2 pass 165. This is not a clean process.
The P2 macro fix was one H/C edit each with GO before the fixture. The parent's
`static-capture-v1` SyntaxError/else None before any image or capture is kept; the
`task-binding-v1` assertion that misread the POOL as a Pair is kept outside TEXT and
v2 proves the indirection. Object partial states and the 048/047 failures are kept.
The immutable original inputs/resources are unchanged, the 26 legacy WIP paths
remain unaccepted, the 45 source invariants are unchanged and the index is empty.

The active LSP reports exactly six current `sys/cdefs.h` include findings:
`job_worker.h:81`/`c:7`, `worker_sync.h:57`/`c:8`, `worker_dispatch.h:64`/`c:7`
(the macro line after the includes does not shift 64). All six are kept; this is
not LSP-clean, no blanket false-positive claim and no suppression. The reviewer's
earlier blanket `sourceSyscdefs` false-positive claim is not an acceptance basis; the six include errors remain recorded.

Limits: no real Vita Wait/Wake backend, actual kernel arbiter, thread creation or
start, MainTask `1CC4A0`, full `881FF8`, concrete Main `1CC4DC/1CBDA4`, native 1783
constructors, GXM/CG/audio/menu/save/character/village or native Fs resources. The
production Vita entry still uses the old interpreter; there is no new VPK or
stop-point package. The next normal device goal remains original CG → operable
original menu plus audio, and the resource root stays `ux0:/data/mhxx/data`. The
next actual integration is a genuine Vita Wait/Wake address-domain binding plus
real worker creation/entry, not more getters or framework. No config/model records
were added. The validation base is `5a32379`; the final independent commit binding
is recorded in `worker-sync-dispatch-commit-v1/commit-report.json` and no hash is
invented here.
