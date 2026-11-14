## Result
v16 preview now owns four real 2 MiB PHYCONT_NC output slots in a free-list + pending queue, while every `sceAvcdecDecode`/`DecodeStop` call still uses `numOfElm == cap == 1` and exactly one picture pointer rotated onto a free slot; frames are presented strictly at `display_rank == next_display_rank` directly from the owned slot (no RGBA copy), with the returned tag mapped once onto the verified source timeline. ABC/Audio/GXM/Stop budget/guards/verdicts are untouched, CONTENT is emitted only after a real latch in display order, and all four slots are unmap-then-free in cleanup with `out2/out3` added to `any_retained`. Static review only: no build/test/git was run (forbidden).

## Evidence

**Edit counts (bounded writer contract)**
- `src/platform/vita/avc_probe_main.c`: **2 edit calls total** — call 1 had 38 non-overlapping entries and applied **37/38** (entry for the CONTENT-order line failed on a wrong line-wrap); call 2 was the parent fresh-GO single entry (authorized after I stopped and reported). Net: 38 applied changes.
- `tools/vita/build_avc_probe.py`: **1 edit call, 1 entry** (lines 66-67).

**Version/log/packaging** (req. 8)
- `avc_probe_main.c:137` `PROBE_LOG_PATH "ux0:/data/mhxx/avc-abi-probe-v16.log"`; `:3873` `PROBE mhgu-avc-abi-probe-v16 started`; `tools/vita/build_avc_probe.py:66-67` `mhgu-avc-abi-probe-v16` / `MHGU-AVC-LoopProbe16.vpk`. Sources/libs list untouched.

**Pool / cap-1 lifecycle** (req. 1, 2)
- Defines `:171-178` (`PROBE_OUT_SLOTS 2u` kept for ABC, `PROBE_OUT_POOL_SLOTS 4u`, `PROBE_SLOT_NONE`); `PreviewPending` `:226-247` (picture struct + slot/tag/PTS/rank/arrival/AU/kind + 16 words/fp/sample_us; whole RGBA never copied); runtime fields `:296-330`; out memblock names/tags `:357-362`.
- Helpers `:1748-1830`: `preview_pool_take/put`, `preview_pending_by_rank`, `preview_tag_display_rank` (unique tag→rank, equal-PTS/unknown/duplicate refused, **no PTS guess**).
- Per-call rotation: `decode_call :2545-2568` (`preview_pool_take` → `slot_prepare(slot, 0)` → `pics[0] = &slots[i].pic`; `numOfElm = cap` unchanged at `:2570`); post-call pointer array checks unchanged `:2600-2640`; preview guard on the in-flight slot `:2642-2656`; output dispatch `:2678-2692` (numOut==1 → that exact slot; numOut==0 → slot back to free `:2685`).
- Arrival: `preview_enqueue :2349-2466` (slot-identity check, tag→rank, late/duplicate rank conflict, queue-full, 64-byte sample once at `:2435`, `arrival_ordinal :2449`, `QUEUE enqueue :2459`), then drain.
- Present: `preview_present_entry :2009-2344` (rank==next check `:2049`, live-slot + stored-picture pointer `:2062-2072`, guard `:2074`, meta from the stored picture `:2083-2089`, rank-PTS consistency `:2129-2141`, unchanged v15 pacing/timed present, counters `:2262-2266`, CONTENT record `:2271`, dequeue + slot free only after real OK `:2333-2349`).
- Drain loop `preview_present_ready :2471-2513` (one decode round may present several frames; no-progress is a hard failure).

**Overflow / cancel / EOF paths** (req. 3, 4, 5)
- Queue overflow: `QUEUE pool-exhausted :2551` (free list empty, `hard_fail=1 no_overwrite=1 no_drop=1`) and `QUEUE queue-full :2423`; both keep the owner and never overwrite an unpresented slot.
- Cancel: presenter `AVC_PROBE_VIDEO_CANCELLED` leaves the entry queued and `g_preview_frames` unmoved; `case_cleanup :2989-3012` counts `cancelled_pending` (runtime + CONTENT summary) and only then releases payloads; `stop_drain` cancel path unchanged.
- EOF: `stop_drain :2949` still enforces `PROBE_STOP_BUDGET 8` (`:180`) with cap-1 calls that each take a free slot; Stop tail frames go through the same enqueue/drain; clip-complete gate now requires `out_count == preview_outputs(decoded) == preview_presents == next_display_rank == g_expected_count`, `queue_empty`, `cancelled_pending==0`, `overflow/tag/rank-conflict==0` plus the unchanged multiset/meta/backpressure/stop-budget checks `:3557-3577`, followed by the unchanged `PREVIEW integrity` line and the explicit `QUEUE summary :3572`.
- Cleanup over all four slots: payload-release loop `:3073-3095` then `block_release(..., g_out_block_tags[i]) :3085-3093`; `retain_flags :1202-1205`, `any_retained :707`, `RETAINED ... out0..out3 :4164-4170`, CLEAN begin/delete-fail/term-fail/end now print out2/out3; UID 0 path unchanged in `block_release`.

**CONTENT / observation** (req. 6, 7)
- Sample once at arrival (`:2435`), compare once per present in display order (`content_note_sample :1391`, comment states `comparison_order=display_rank`), `CONTENT order ordinal=<rank+1> display_rank= arrival_ordinal= pool_slot= ... pixel_tag_assoc=opening_samples_supported_not_general_sdk_guarantee :1458-1466`, `CONTENT summary-v16 ... cancelled_pending= ... enqueue_not_shown=1 :1506`; existing summary semantics kept (`outputs_seen`=arrival, `shown_records`=post-latch).
- `meas_add` still runs once per real decoder output in `process_picture :1930` (before enqueue), never on present; `avc_probe_video_present_timed` call site/shader/geometry/viewport/texture/vblank and audio calls untouched (only the slot pointer handed to it changed).

**Static diagnosis (no compilation executed)**
- Reviewed every changed format string/arg count (QUEUE summary 17/17, enqueue 12/12, dequeue 7/7, cancel 4/4, error lines, CLEAN/RETAINED lines); all new lines are far below the 768-byte `log_printf` buffer.
- Confirmed no new unused statics/parameters remain (the one `-Wunused-parameter` break introduced by the partial apply was fixed by the fresh-GO entry — `arrival_ordinal`/`pool_slot` now read).
- Confirmed `PROBE_OUT_SLOTS` survives only in the two ABC cap guards (`:2537`, `:3156`) and the `pics[2]` array (`:306`), i.e. ABC traversal semantics are unchanged.
- Presenter capacity check: `avc_probe_video.c:49-50` `AVC_PREVIEW_DIRECT_MAX 4u` equals the pool size, and `avc_probe_video_release_payload` (`:2478-2507`) removes each mapping, so 4 rotating payload pointers fit and are re-mappable.

## Open questions
none