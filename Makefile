VERSION ?= 1.4.0
ZIP_OUT := ChargePilot-tide_v$(VERSION).zip

CORE_SRCS := src/exec_util.c src/config.c src/predictor.c src/engine.c src/hal.c src/oplus.c src/op_control.c src/op_enum.c src/scene.c src/telemetry.c src/app_policy.c src/app_activity.c
ALL_SRCS := $(CORE_SRCS) src/main.c
HEADERS := src/node_io.h src/common.h src/exec_util.h src/config.h src/predictor.h src/engine.h src/hal.h src/oplus.h src/op_control.h src/scene.h src/telemetry.h src/app_policy.h src/app_activity.h

WARN_FLAGS := -Wall -Wextra -Werror
FIXTURE_CSV := tests/fixtures/warsaw_oem_replay.csv

# Auto-detect local Android hachimia glibc sandbox toolchain vs standard Linux cross-compiler
HACHIMIA_CC := $(firstword $(wildcard /data/user/0/ha.chi.mia/files/loader-bin/aarch64-linux-android-clang /data/user/0/ha.chi.mia/files/usr/bin/clang))
HACHIMIA_GLIB := /data/user/0/ha.chi.mia/files/usr/glibc/lib
HACHIMIA_GINC := /data/user/0/ha.chi.mia/files/usr/glibc/include
HACHIMIA_RT := /data/user/0/ha.chi.mia/files/usr/lib/clang/21/lib/linux/libclang_rt.builtins-aarch64-android.a

ifeq ($(origin CROSS_CC), undefined)
ifneq ($(wildcard $(HACHIMIA_CC)),)
  USE_HACHIMIA_TOOLCHAIN := 1
endif
endif

ifdef USE_HACHIMIA_TOOLCHAIN
  HOST_CC ?= $(HACHIMIA_CC)
  STRIP ?= llvm-strip
  BUILD_EXEC_DIR ?= /data/user/0/ha.chi.mia/files/home/.cache/charge-pilot-build
  STATIC_BUILD_CMD = $(HACHIMIA_CC) \
    --target=aarch64-linux-gnu --sysroot=/data/user/0/ha.chi.mia/files/usr/glibc \
    -isystem $(HACHIMIA_GINC) -O2 $(WARN_FLAGS) -DCP_STATIC_GLIBC \
    -fno-PIC -fno-PIE -fno-unwind-tables -fno-asynchronous-unwind-tables -static -nostdlib \
    $(HACHIMIA_GLIB)/crt1.o $(HACHIMIA_GLIB)/crti.o $(LINK_SRCS) src/static_stubs.c \
    -Wl,--start-group $(HACHIMIA_GLIB)/libc.a $(HACHIMIA_GLIB)/libm-2.44-0.a $(HACHIMIA_GLIB)/libmvec.a $(HACHIMIA_RT) -Wl,--end-group \
    $(HACHIMIA_GLIB)/crtn.o -o $@
else
  CROSS_CC ?= aarch64-linux-gnu-gcc
  HOST_CC ?= gcc
  STRIP ?= aarch64-linux-gnu-strip
  BUILD_EXEC_DIR ?= build/test-bin
  WARN_FLAGS := -Wall -Wextra -Werror -Wno-format-truncation
  STATIC_BUILD_CMD = $(CROSS_CC) -O2 $(WARN_FLAGS) -static $(LINK_SRCS) -lm -o $@
endif

HOST_CFLAGS := -O2 $(WARN_FLAGS)

.PHONY: all daemon test lint package clean

all: daemon

daemon: module/bin/charged module/bin/app-sync-parser

module/bin/charged: LINK_SRCS := $(ALL_SRCS)
module/bin/charged: $(ALL_SRCS) $(HEADERS) src/static_stubs.c
module/bin/app-sync-parser: LINK_SRCS := module/app-sync-parser.c
module/bin/app-sync-parser: module/app-sync-parser.c src/static_stubs.c
module/bin/charged module/bin/app-sync-parser:
	@mkdir -p module/bin
	$(STATIC_BUILD_CMD)
	@$(STRIP) --strip-all $@ 2>/dev/null || true
	@file $@

lint:
	@for f in module/customize.sh module/service.sh module/uninstall.sh module/action.sh \
	  module/META-INF/com/google/android/update-binary module/charge-control.sh module/app-sync.sh module/app-catalog.sh module/device-catalog.sh tests/test_device_catalog.sh tests/test_app_sync.sh tools/TidePLC.sh probe_device.sh tests/mock_loop_test.sh; do \
	  sh -n "$$f" || exit 1; \
	done
	@echo "PASS: all shell scripts passed sh -n"

test: lint
	@mkdir -p "$(BUILD_EXEC_DIR)"
	$(HOST_CC) $(HOST_CFLAGS) src/predictor.c tests/test_predictor.c -lm -o "$(BUILD_EXEC_DIR)/test_predictor"
	$(HOST_CC) $(HOST_CFLAGS) -DCP_LIMIT_TEST src/exec_util.c src/config.c src/predictor.c src/engine.c src/hal.c src/oplus.c src/op_control.c src/op_enum.c src/scene.c tests/test_engine.c -lm -o "$(BUILD_EXEC_DIR)/test_engine"
	$(HOST_CC) $(HOST_CFLAGS) $(ALL_SRCS) -lm -o "$(BUILD_EXEC_DIR)/charged_host"
	"$(BUILD_EXEC_DIR)/test_predictor" "$(FIXTURE_CSV)"
	TMPDIR="$(BUILD_EXEC_DIR)" "$(BUILD_EXEC_DIR)/test_engine"
	TMPDIR="$(BUILD_EXEC_DIR)" sh tests/mock_loop_test.sh "$(BUILD_EXEC_DIR)/charged_host"
	python3 tests/test_switch_guard.py "$(BUILD_EXEC_DIR)/charged_host"
	python3 tests/test_oplus.py "$(BUILD_EXEC_DIR)/charged_host"
	$(HOST_CC) $(HOST_CFLAGS) -DOP_TEST_DRIVER src/op_control.c src/op_enum.c src/config.c src/engine.c src/predictor.c tests/test_op_control.c -lm -o "$(BUILD_EXEC_DIR)/test_op_control"
	python3 tests/test_op_control.py "$(BUILD_EXEC_DIR)/charged_host" "$(BUILD_EXEC_DIR)/test_op_control"
	python3 tests/test_pjx_plc.py
	$(HOST_CC) $(HOST_CFLAGS) src/exec_util.c src/oplus.c tests/test_oplus_meter.c -o "$(BUILD_EXEC_DIR)/test_oplus_meter"
	"$(BUILD_EXEC_DIR)/test_oplus_meter"
	node tests/test_webui.mjs
	node tests/test_app_ui.mjs
	TMPDIR="$(abspath $(BUILD_EXEC_DIR))" sh tests/test_device_catalog.sh
	TMPDIR="$(abspath $(BUILD_EXEC_DIR))" sh tests/test_catalog.sh
	TMPDIR="$(abspath $(BUILD_EXEC_DIR))" CC="$(HOST_CC)" sh tests/test_app_sync.sh
	$(HOST_CC) $(HOST_CFLAGS) src/app_policy.c src/config.c tests/test_app_policy.c -lm -o "$(BUILD_EXEC_DIR)/test_app_policy"
	TMPDIR="$(BUILD_EXEC_DIR)" "$(BUILD_EXEC_DIR)/test_app_policy"
	$(HOST_CC) $(HOST_CFLAGS) src/app_activity.c src/exec_util.c tests/test_app_activity.c -lm -o "$(BUILD_EXEC_DIR)/test_app_activity"
	TMPDIR="$(BUILD_EXEC_DIR)" "$(BUILD_EXEC_DIR)/test_app_activity"

package: daemon module/bin/app-labels.jar
	@rm -f "$(ZIP_OUT)"
	@chmod 755 module/bin/charged module/service.sh module/uninstall.sh module/action.sh probe_device.sh 2>/dev/null || true
	cd module && zip -r "../$(ZIP_OUT)" \
		META-INF module.prop customize.sh service.sh uninstall.sh action.sh \
		config.conf games.list bin/charged bin/app-sync-parser bin/app-labels.jar app-catalog.sh device-catalog.sh app-sync.sh profiles webroot charge-control.sh \
		-x "runtime/*" "*.tmp" "*.DS_Store"
	@ls -lh "$(ZIP_OUT)"

clean:
	rm -rf module/bin/charged module/bin/app-sync-parser "$(BUILD_EXEC_DIR)" build "$(ZIP_OUT)" SHA256SUMS.txt
