## Result
已把 v64 实机验收与正确的骨线／纹理路线收口为活动文档：12 个已有文件更新、3 个新 README；plan 的队列已回到 RomFS／boot 监管 → 原版 CG → 可操作菜单。核对事实：12 个可写文件修改前 SHA 全部匹配 manifest；v64 日志 56/56 Draw、55 个原 Draw pair；场景 44 mesh／46 texture，转换 corpus 51 sheet／487 mip；归档 414 对象、GID `7a0d2ff5f685605a`、诊断 ELF 仅 3 个图形对象。边界：v64 是诊断原资源场景而非 game boot，RomFS storage／生产 boot 监管未实施，LMT／完整材质／mip／草／光照未闭合；无越界、无第二写，未跑构建或验证命令。

## Evidence
实际路径／行数：
- `AGENTS.md` 32、`README.md` 32、`docs/README.md` 35、`docs/status.md` 59、`docs/plan.md` 31、`docs/graphics.md` 106、`docs/textures.md` 72、`docs/decisions.md` 45、`docs/mhgu-recomp-reuse.md` 44、`src/aot/README.md` 52、`src/platform/vita/README.md` 26、`docs/evidence/vita-uniform-lifetime-v1/README.md` 64。
- 新写：`docs/archive/README.md` 13、`docs/evidence/vita-native-scene-accepted-v64-v1/README.md` 36、`docs/evidence/v64-mainline-return-v1/README.md` 24。

只读核对输出：
- `sha256sum` 12 个可写文件 → 12/12 与 `docs-before`／`evidence-readme-before` manifest 匹配。
- `wc -l` → graphics 106（<160）、textures 72（<180）、status 59（<130）、plan 31（<75）。
- `grep -a` `debug/aot.log` → `totalCalls=56 successCalls=56`、`completedPairs=55`、`pack: 18993152 bytes, 44 meshes, 46 textures`。
- `python3` 读 `native-area-v56-v1/manifest.json` → meshes 44、textures 46；archive manifest 3 条 `body_byte_identical=true`。
- 未运行 build／link／test；父做链接与文档审核。

## Open questions
none