## Result
Single edit applied to `src/platform/vita/avc_probe_video.c` only: the two GXP copies now live in a new 4096-byte `mhgu_avc_prog` block (`USER_RW_UNCACHE`, `avc_block_map(... SCE_GXM_MEMORY_ATTRIB_READ, "prog")`, VS@0 / FS@512), and the two `_Alignas(16)` BSS arrays are gone. Note: the fresh snapshot already carried `W1_baseline_disabled_depth` at line 1218, so no rename was needed — I added the naming rationale plus the W1/W2/worst-case reading rules as a comment instead. File's existing owner policy is retention-only (no unmap/free anywhere in it), so the program block is retained to process exit and never freed early.

## Evidence
- Constants: `avc_probe_video.c:26-28` (`AVC_PREVIEW_PROG_BYTES 4096u`, `VS_OFFSET 0u`, `FS_OFFSET 512u`); state member `:124` `AvcPreviewBlock prog_mem;`
- Rationale comment + hard checks (offsets 16-aligned, VS must not reach 512, FS must fit 4096, sizes 308/320 fit): `:138-170`; deleted `static _Alignas(16) unsigned char g_prog_vs/g_prog_fs[...]` (former `:143-144`; repo-wide grep for `g_prog_vs|g_prog_fs|bss_process_lifetime` → "No matches found")
- Alloc/map, required-not-optional, real rc via existing fail path: `:892-907` (`avc_fail("prog-alloc", rc)` / `avc_fail("prog-map", rc)`)
- One-time copy into block slots (`g_prog_backing_ready`, once inside start), pointers redirected, both logs now `storage=uncached_mapped_memblock gpu_map=READ changed_from_v3_to_v8=1 sdk_public_alignment_constant=none` with unchanged src/base/bytes/mod16/byte_equal fields: `:1010-1046`; `%16` + full-size memcmp guard → `avc_fail("program-backing", 0)` at `:1047-1055`
- Ladder comment (read rules) `:1268-1279`; variants/order unchanged, W1 name `W1_baseline_disabled_depth` `:1281`
- Shutdown retained logs now carry `prog_uid/prog_mapped` and `prog=`: `:1481-1506` (arg order matches format specifiers)
- Wrote exactly once (one `edit` call, 7 hunks); ran no commands of any kind (no shell/Python/helper/compile/test/lint/git). Tool reported "C/C++ clean".

## Open questions
None needed from the user; one observation for the parent: requirement 5's rename was already present in the pre-edit snapshot.