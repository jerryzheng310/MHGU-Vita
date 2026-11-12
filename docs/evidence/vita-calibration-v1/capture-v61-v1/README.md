# v61 PSV：绿色控制块正向校准成立，原场景仍黑

用户明确“实机纯黑之下右上角有个绿色方块”，原始`debug/aot.log`实际字节、SHA/mtime与出处见同目录`provenance.json`。

- 版本为v61；f0/f60 Fill typed ABGR、Finish均0；Copy回读每次1024个字全为`FF00FF00`，sentinel0、other0，hash `b372adc5`。
- 正常Set/Wait/Get匹配当前CDF；用户肉眼看到绿。因此该后台缓冲的GPU transfer写入、对应控制块回读与实际显示形成正向闭环。
- 这不是3D光栅／shader输出的证明：55次Draw提交0，天空CPU uniform为identity／tint1，但正常场景仍全黑。
- 原576采样仍clear，只能说明该观测未看到原场景覆盖；不能扩大为全屏所有位置零fragment。

此后不再优先猜改文件系统、CDRAM连续性、缓冲地址／LCD交接；这些路径已有具体正向控制。
GPU消费uniform／vertex／USSE、常规3D渲染及完整scene负载仍待闭合。

没有因为正向标记就把CG／原版菜单／骨架／纹理画面改判为PSV通过。当前未修改渲染源码或制作新包。
下一步最小3D对照仍处于只读方案阶段，不自动引入新shader或多phase测试框架。
