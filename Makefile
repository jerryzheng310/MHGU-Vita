# MHGU-Vita 根入口：测试汇总与只读验证（不下载、不部署、不装依赖、不打包原始资源）
PYTHON   ?= python3
HOSTCC   ?= gcc
VITASDK  ?= /usr/local/vitasdk
IVFC_REPORT  := docs/evidence/ivfc-full.json
ROMFS_REPORT := docs/evidence/romfs-index.json

.PHONY: help tools-test host-test sanitize test verify-inputs ivfc romfs vita-probe vita-ui recomp-leaf-test vita-recomp-probe vita-runtime vita-runtime-hosttest vita-runtime-check

help:
	@echo 'Targets:'
	@echo '  tools-test     Python 标准库 unittest 汇总 (tools/mhxx, test_*.py, -v)'
	@echo '  host-test      主机输入+UI 联动测试 (make -C tests test)'
	@echo '  sanitize       主机 sanitizer 套件 (make -C tests sanitize)'
	@echo '  test           tools-test + host-test（不含 Vita 真机）'
	@echo '  verify-inputs  fix_inputs.py --verify-only（0 写入）'
	@echo '  ivfc           verify_ivfc.py --out $(IVFC_REPORT)（只读输入）'
	@echo '  romfs          verify_romfs.py --out $(ROMFS_REPORT)（需已有匹配的 $(IVFC_REPORT)）'
	@echo '  vita-probe     子 make 构建探针 (VITASDK=$(VITASDK))，需 VitaSDK'
	@echo '  vita-ui        子 make 构建 uidemo (VITASDK=$(VITASDK))，需 VitaSDK'
	@echo '  recomp-leaf-test  独立六指令 leaf 单测 + 原字节 Unicorn/C 差分 + manifest 验证'
	@echo '  vita-recomp-probe 独立 headless leaf probe；仅本地 SDK 构建，DevicePending' 
	@echo '  vita-runtime      PSV 运行时引导 ARM 交叉构建 + VPK（TITLE_ID=MHXXPORT1，非游戏）'
	@echo '  vita-runtime-hosttest 运行时便携核心的主机单测（隔离 glibc 头，需干净 CPATH）'
	@echo '  vita-runtime-check    核验 vita-runtime 产物（ELF/ARM、SELF、TITLE_ID、VPK 内容）'

tools-test:
	$(PYTHON) -m unittest discover -s tools/mhxx -p 'test_*.py' -v

host-test:
	$(MAKE) -C tests test

sanitize:
	$(MAKE) -C tests sanitize

test: tools-test host-test

verify-inputs:
	$(PYTHON) tools/mhxx/fix_inputs.py --verify-only

ivfc:
	$(PYTHON) tools/mhxx/verify_ivfc.py --out $(IVFC_REPORT)

romfs:
	@test -f $(IVFC_REPORT) || { echo 'missing $(IVFC_REPORT); run "make ivfc" first' >&2; exit 1; }
	$(PYTHON) tools/mhxx/verify_romfs.py --out $(ROMFS_REPORT)

vita-probe:
	$(MAKE) -C src/platform/vita/probe VITASDK=$(VITASDK)

vita-ui:
	$(MAKE) -C src/platform/vita/uidemo VITASDK=$(VITASDK)

recomp-leaf-test:
	$(PYTHON) -B -m unittest discover -s tools/mhxx -p 'test_recomp_leaf.py' -v
	$(PYTHON) -B tools/mhxx/recomp_leaf.py test
	$(PYTHON) -B tools/mhxx/recomp_leaf.py validate

vita-recomp-probe:
	$(MAKE) -C src/platform/vita/recomp-probe VITASDK=$(VITASDK) PYTHON=$(PYTHON)

# --- PSV runtime bootstrap (first V0+V1 batch) -------------------------------
# Independent targets only: they build src/platform/vita/runtime into
# build/psv-runtime/. No existing probe/demo recipe is invoked, so no historical
# probe product is rebuilt, touched or overwritten.
PSV_RUNTIME_OUT  ?= $(CURDIR)/build/psv-runtime/runtime-v2
PSV_HOSTTEST_OUT ?= $(CURDIR)/build/psv-runtime/hosttest-v1

# Goes through the wrapper so the output directory is guaranteed fresh and
# nothing from an earlier run can be re-packed into a new VPK.
vita-runtime:
	$(PYTHON) tools/vita/build_runtime.py --out $(PSV_RUNTIME_OUT) --vitasdk $(VITASDK)

vita-runtime-hosttest:
	$(MAKE) -C src/platform/vita/runtime/hosttest CC=$(HOSTCC) OUT=$(PSV_HOSTTEST_OUT)

vita-runtime-check:
	$(PYTHON) tools/vita/check_artifacts.py $(PSV_RUNTIME_OUT)
