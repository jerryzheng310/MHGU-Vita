# 原始接口核对：保持旧报告，采用新证据

## 电影接口

实际 17 个 HLE 名是 `_ZN5movie...`，即根 namespace `movie::`，不是 `_ZN2nn5movie...`。
`subsdk-movie-symbols-v1`、`movie-original-abi-symbols-v1` 的零匹配是错误过滤器结果，**不能证明实现不存在**。
匹配的原始 `subsdk0` BuildID `c2774fa4cace9ecc6a712bfc839214c19515f36e` 中，
`movie-original-abi-symbols-v2` 读取到 918 个相关符号，并证实 public Extractor 16 槽、Decoder 19 槽。
原库没有被加入生产映射或执行；这里只读符号／relocation／有界反汇编。

原始 Extractor vtable `0x524194`（module offset）证实：
slot3 是 memory SetDataSource(const void*,int)，slot8 是 SeekTo(int64_t)，r1 为 AAPCS 对齐位而不是 mode；
slot13 是 GetSampleMetaData(MediaData*)，原内部实现为成功空操作。不能把真实 no-op 误判为假成功，
也不能把未实现的 memory source 返回成功。
`MediaData::Find*` 是 bool；当前 `media_answer` 已返回 false／0，不是 `0x1000`，不虚报返回值 bug。

`movie-extractor-plt-v1` 与 `movie-extractor-fetch-v1` 只解码了明确列出的 ARM PLT 模式并对到原动态 relocation。
原转换函数 `AndroidErrorToNnError@0x336e00`：-1011→0x2000，-12→0x1000，-1004→0x1009。
Read／Advance／sample 查询还会在内层折叠错误，不能把所有 0x2000 一概称为物理 EOF，
也不能把 Read 容量不足擅自改为 0x1005。具体耗尽／IO／Seek／缓存范围仍由原条件链收口，未实现的端上路径不称通过。

## ARC 资源入口

`main_207.c` 的实际 PC-relative load 为 `0xd3a708 + 0xcfed48 = 0x1A39450`。
`arc-manager-static-words-v1` 证实它是 GOT slot，RELATIVE target 为 BSS `0x2326A64`；
后者初始为零，运行时才写 manager pointer，不能把原始字当作已构造对象／vptr。
此前 `0x1A3A650` 与由其推出的类布局均不作为依据；旧报告保留。

`main-movie-got-references-v2` 以静态 PC＋literal 实测找到 57 个该 GOT 引用，
不是只有单个 loader 的几处。v1 的 function-header regex 未接受 `Cpu *restrict c`，自检查失败，原失败保留。
此扫描只覆盖已声明的相邻指令形状，不是全程序数据流／无 writer 证明。

`arc-provider-vtable-v1` 的 23 槽是 archive 压缩 stream，不是资源 file 分配 provider；
byte +8 与 index8 不能混用，`+0x2c` 仅转发底层同槽，不能命名为 reset／close／析构。
已知 entry read 仍无条件解压，flags=0 不是已存在的 raw 模式。
工厂／实际资源类及其所有权未收口前，不替换成假 Stream、不把 native BC 冒充原 TEX／ARC。
