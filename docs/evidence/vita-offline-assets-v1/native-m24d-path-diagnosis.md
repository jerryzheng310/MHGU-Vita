# 首次离线构建参数错误

`native-m24d-build-v1`真实退出2：父命令把ARC相对路径写成`nativeNX/stage/m24d/a01.arc`，漏掉`arc/`。
真实文件是`nativeNX/arc/stage/m24d/a01.arc`。脚本在创建输出目录前拒绝了不存在的选择；没有原件改动、没有转换或ZIP成功。

保留原失败，不改脚本、不复用输出。父明确授权新的`native-m24d-build-v2`与全新`native-m24d-v2`输出，
仅改命令相对路径；不是自动重试，也不是转换算法修复。
