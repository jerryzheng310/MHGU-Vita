## Result
已新建 `/root/MHGU-Vita/src/platform/vita/shaders/calibration_tri_v.cg`（SHA256 `a1a757e2…ee22`）与 `calibration_tri_f.cg`（SHA256 `5e05fd36…b5f7`），各 write 一次，未编译、未集成、未读取第三方 CG/GXP、未改其它文件。

## Evidence
- `ls /root/MHGU-Vita/src/platform/vita/shaders` → Path not found（确认不存在后创建）
- `sha256sum …` 输出：
  - `a1a757e20b4f0c52e3b47751a6aacd6f166fa45bc87321fa9fd6b022a0d9ee22  calibration_tri_v.cg` (442 B)
  - `5e05fd363303b7c8a5a530d507e1ac03ed15075ac5f6491e01a8640f0217b5f7  calibration_tri_f.cg` (387 B)
- VS 为 clip-space passthrough（POSITION→POSITION）；FS 输出常量 `float4(0.0f,1.0f,1.0f,1.0f)`；两文件注释均说明无纹理/无 uniform、cyan 非原 UI 验收色。

## Open questions
none