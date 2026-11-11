## Result
核验完成：Scene54 的 SFO/ZIP/SELF/imports 均自洽，未见包损坏；与 Scene53 差异仅为 eboot 代码/数据增大 1,506,940 B 和 SFO 标题 2 字节，无新 NID/stub。最可能 pre-main（安装/加载/环境），但不能据此证明可启动；未运行、未安装、未改文件。

## Evidence
- 成员：两包均仅 sce_sys/param.sfo(912 B)+eboot.bin；Scene54 eboot 235,233,998 B、CRC 802f9245。ZIP testzip=None；central/local 的 name/CRC/size/method 一致；解压 SHA256=df966947...，等于磁盘 eboot。
- SFO：19 项/912 B；仅 0x2DE、0x312 两字节 '3'→'4'（TITLE/STITLE）。17 项同值：APP_VER 00.00；ATTRIBUTE 0x8000；ATTRIBUTE2 0xC；ATTRIBUTE_MINOR 16；BOOT_FILE/CONTENT_ID/NP_COMMUNICATION_ID 空；CATEGORY gd；EBOOT_APP_MEMSIZE/EBOOT_ATTRIBUTE/EBOOT_PHY_MEMSIZE/LAREA_TYPE/PARENTAL_LEVEL/PSP2_SYSTEM_VER=0；PSP2_DISP_VER 00.000；TITLE_ID MHGU00071；VERSION 00.00；APP_MEMSIZE 不存在。
- 模板：v94 磁盘模板 SHA=04053d38...，实为 Probe53；v93 模板为 Probe52；包内为 Probe54，不能用模板标题判断。
- SELF：SCE v3/header 0x1000；authid 0x2F00000000000001、self_type 8（fself同Scene53）；controlinfo 0x2C0（type4/5/6/7=0x50/0x110/0x110/0x50），type4 constant 同、digest 异；type6 is_used=1；3 段全 compression=1/encryption=2。
- 绑定：SELF 段与磁盘 VELF 仅差 4 字节 module NID（v93 0xFE077A65/v94 0x7097FA6D = SHA256(SHA256(velf)) 前 4 字节）；type4 digest=打补丁后 VELF 的 SHA256。
- imports：15 库/146 NID；.sceImport.rodata SHA 8fcc3355...、.sceFNID.rodata SHA eae72573... 两包相同。无新import；新增仅场景/actor符号。stub段hash同；reloc全在段内；init/main同Scene53。
- C1-14738-3：未查到官方定义；PlayStation 官方错误码页（playstation.com/en-us/support/error-codes/）只列 PS5/PS4/PC，无此码，不推断；仅非官方社区报告，不作证据。
- 现场：点图标立即报错；aot.log 首行仍 v53，mtime早于报告；v54_main_entered 未成立。main 第一句即写 aot.log（aot_main.c:82/165），无 v54 行更支持 pre-main；但 installed hash 未验证，不能排除传输/安装差异。runtime 仅在新日志出现 v54 行后成立。
- 最小日志：只启动一次，取 ux0:/data/mhxx/aot.log。若仍无 aot diagnostic-v54，核对实际 VPK SHA=d2f0...；不要卸载、删数据、改 TITLE_ID；不部署任何东西。