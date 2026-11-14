## Result
**结论：显存/所有权 PASS；主播放+日志暂 BLOCK。** P1-1：`case_run` 在`avc_probe_main.c:2268/2288-2296`先启动音频worker并取首块submission anchor，之后才`:2325-2447`做解码器Init/Query/Create/out0分配，首帧target=anchor（`:1563`），故首帧必晚一个初始化时长并快放追赶；最小修法是把`avc_probe_audio_begin_loop`+anchor取得移到out槽就绪后、`feed_t0`前（`:2447-2466`）。P1-2：`:1566-1568`算出wait后先在`:1572-1589`格式化日志，再在`:1591`用旧wait相对睡眠，该行触发`:430-441`的64KiB/1s flush时present会晚于绝对target且日志wall/wait失真；最小修法是log后重读`preview_now_us()`重算wait，或wait后再log并另记actual。
P2：late anchor在`:652-662`被抬到current却仍置`origin_anchor=1`并打印`to=submission_wall_anchor`，应仅在`candidate>=current`时置anchor，否则记`late_anchor_ignored`；presenter的`avc_vlog`仍每帧格式化3行（`video.c:1712/1784/1820`），first8/64只覆盖main与`avc_seg_log`，建议对success行加同一gate；`wait_us`是请求值而`unaccounted`按加和算并标`components_nested_not_additive=1`（`:802-815`），口径需统一。Build前必须删6个只写不读全局`g_preview_deadline_us`(288/1564/2254/2300)、`g_preview_deadline_valid`(289/2255/2301)、`g_preview_audio_written_us`(314/756)、`g_preview_frame_audio_us`(323/1935)、`g_preview_frame_present_us`(325/1619/1937)、`g_preview_present_target_us`(337/766/1565)，并把`avc_probe_audio.h:73`的`movie_store.h`移到audio.c（其仍用MovieStore类型）；未build，不能称clean。

## Evidence
- **显存 PASS**：`video.c:1838-1848`仅`rc==0`才删记录，失败保留并置last_rc；`main.c:2154-2172` release成功后才free，失败`retain_flags`+return 0，`main.c:2637-2643/2211-2215`置stop；`video.c:1983-2010` shutdown只遍历仍记录mapping，无released指针；preview cap1=`main.c:244`；Finish在`video.c:850-852`，`main.c:1614` present返回后才进入下一AU。
- **音频 PASS**：`audio.c:350-364` anchor是Output调用起点t0且仅rc0置valid，不是played；解析候选movie05 `clip.idx`：video #0 PTS=0、audio #1535 PTS=0，source_start对齐；`main.c:615-619`按sorted ordinal累计delta，`:656-662` late switch取max，目标单调。
- **日志/ABC PASS（除P2）**：`main.c:633-635/647` guard在format前；preview batch `:2030-2039`，ABC原per-AU `:2042-2048`，phase末`:2819-2820`，case后`:2751` flush；ABC plans `:232-236`、zeroAU/Stop/PTS multiset/guard在diff中仅日志guard变化。
- 只读命令：4文件`diff -u`、`nl/grep`、python解析`clip.idx`；未修改/未build/未测试。

## Open questions
none