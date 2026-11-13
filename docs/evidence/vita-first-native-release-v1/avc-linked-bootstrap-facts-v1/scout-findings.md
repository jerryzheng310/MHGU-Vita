# Code Context

## Files Retrieved
1. `docs/evidence/vita-first-native-release-v1/avc-public-client-v1/moonlight-vita-701a8e7f.c` (lines 344-351; whole-file grep) - real HW client: calls `sceVideodecInitLibrary` directly; zero `sceSysmodule*` matches in the file.
2. `https://raw.githubusercontent.com/xyzz/vita-moonlight/701a8e7f/src/main.c` (line 105, fetched this run) - the only sysmodule load in that client is NET.
3. `https://raw.githubusercontent.com/xyzz/vita-moonlight/701a8e7f/CMakeLists.txt` (line 172, fetched this run) - `-lSceVideodec_stub` (link-time import only).
4. `docs/evidence/vita-first-native-release-v1/avc-public-drain-v1/wiliwili-ffmpeg.patch` (lines 267-268, 1526; whole-file grep) - second real client: `check_lib ... sceVideodecInitLibrary -lSceVideodec_stub -lSceCodecEngine_stub`, then `sceVideodecInitLibraryWithUnmapMemInternal`; zero `sceSysmodule*` matches.
5. `src/platform/vita/avc_probe_main.c` (lines 1892-1935 guard, 2047-2049 abort, 1399-1402 term) - the gate that stops the probe.
6. `debug/avc-abi-probe-v2.log` (lines 12-14, 17-21) - `SYS isloaded id=0x0054 rc=0x805A1000` → `unexpected_isloaded no_load=1`, `cases_run=0`, `PROBE done overall=2`.
7. `/usr/local/vitasdk/arm-vita-eabi/include/psp2/sysmodule.h` (19-21, 103, 111, 118; internal enum 140-178) - `LOADED=0`, `INVALID_VALUE=0x805A1000`, `UNLOADED=0x805A1001`, `AVPLAYER=0x004C`, `AVCDEC=0x0054`, `INTERNAL_AUDIOCODEC=0x80000002` (audio only; internal enum has no AVCDEC, only `INTERNAL_VIDEO_EXPORT=0x80000020`).
8. `docs/evidence/vita-first-native-release-v1/avc-probe-sdk-inspect-v2/readelf.stdout` (28-29) and `nm.stdout` (374-377) - probe VELF already imports library `SceVideodecUser` (`.vitalink.fstubs.SceVideodecUser`), thunks at 0x81004630/40.
9. `/usr/local/vitasdk/arm-vita-eabi/lib/libSceVideodec_stub.a` (ar t) - objects named `SceVideodec_SceVideodecUser_*`: the linked library name is `SceVideodecUser`, not sysmodule id 0x54.
10. `src/platform/vita/native_aac.c` (180-205), `native_aac.h` (51) - project precedent: AAC uses public 0x0037 with IsLoaded guard; no HW rc captured in evidence dirs.
11. `docs/evidence/vita-first-native-release-v1/avc-loop-psv-capture-v2/avc-abi-probe-v2.log` (13-14) - identical captured log.

## Key Code
moonlight `vita.c:347`
```c
ret = sceVideodecInitLibrary(SCE_VIDEODEC_TYPE_HW_AVCDEC, init);
```
moonlight `main.c:105`
```c
ret = sceSysmoduleLoadModule(SCE_SYSMODULE_NET);
```
guard `avc_probe_main.c:1899-1916`
```c
rc = sceSysmoduleIsLoaded(SCE_SYSMODULE_AVCDEC);
if (rc == (int)SCE_SYSMODULE_LOADED) { ... return 1; }
if ((uint32_t)rc != (uint32_t)SCE_SYSMODULE_ERROR_UNLOADED) {
    log_printf("SYS unexpected_isloaded rc=0x%08X no_load=1\n", rc);
    return 0;                    /* 0x805A1000 lands here */
}
```
`avc_probe_main.c:2047-2049`
```c
if (!ensure_avcdec_module()) { overall = 2; goto out; }
```

## Architecture
- Real HW clients never gate on sysmodule 0x54: they link `SceVideodec_stub` (library `SceVideodecUser`), which the process loader resolves at start, then call `sceVideodecInitLibrary` immediately. Two independent clients agree (moonlight, wiliwili FFmpeg hwaccel), so "IsLoaded must succeed" is not part of the working ABI.
- The probe already links the same stub (VELF sections 4-5), so init is reachable without any Load call; the 0x54 gate precedes and blocks it.
- 0x805A1000 is `INVALID_VALUE`, not `UNLOADED` (0x805A1001). The guard treats it as fatal, never attempts `sceSysmoduleLoadModule`, so hardware acceptance of 0x54 is untested/unproven.
- The header enum is reverse-engineered: `AVCDEC=0x54` is listed but there is no client usage evidence; `INTERNAL_AUDIOCODEC=0x80000002` is audio, not video, and no captured client uses internal IDs.
- Production entry (`aot_main.c`, `platform_vita.c`) has no videodec import at all, so there is no evidence of a missing startup init step there; only the probe imports `SceVideodecUser`.

## Start Here
`src/platform/vita/avc_probe_main.c:1892` - the guard is the single blocking point; everything downstream (init/query/create/decode) is never reached.
