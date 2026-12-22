VERSION ?= 1.6.0-beta.1
ZIP_OUT := ChargePilot-tide_v$(VERSION).zip

CORE_SRCS := src/exec_util.c src/config.c src/predictor.c src/engine.c src/hal.c src/oplus.c src/op_control.c src/op_enum.c src/scene.c src/cpu_temp.c src/telemetry.c src/app_policy.c src/app_activity.c
ALL_SRCS := $(CORE_SRCS) src/main.c src/history.c
ZSTD_CROSS ?= -lzstd
HEADERS := src/tide_control.h src/tide_guard.h src/tide_pilot.h src/shadow.h src/thermal_observer.h src/history.h src/node_io.h src/common.h src/exec_util.h src/config.h src/predictor.h src/engine.h src/hal.h src/oplus.h src/op_control.h src/scene.h src/cpu_temp.h src/telemetry.h src/app_policy.h src/app_activity.h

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

.PHONY: all daemon test test-tide-daemon test-engine test-tide-guard test-thermal-quick lint package clean

all: daemon

daemon: module/bin/charged module/bin/app-sync-parser

# Only explicitly marked beta packages may carry the wired pilot.
PILOT_FLAG := $(shell grep -qx 'wiredPilot=1' module/module.prop && echo -DCP_WIRED_PILOT)
module/bin/charged: LINK_SRCS := $(PILOT_FLAG) $(ALL_SRCS) $(ZSTD_CROSS)
module/bin/charged: module/module.prop $(ALL_SRCS) $(HEADERS) src/static_stubs.c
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

test-engine:
	@mkdir -p "$(BUILD_EXEC_DIR)"
	$(HOST_CC) $(HOST_CFLAGS) -DCP_LIMIT_TEST src/exec_util.c src/config.c src/predictor.c src/engine.c src/hal.c src/oplus.c src/op_control.c src/op_enum.c src/scene.c tests/test_engine.c -lm -o "$(BUILD_EXEC_DIR)/test_engine"
	TMPDIR="$(BUILD_EXEC_DIR)" "$(BUILD_EXEC_DIR)/test_engine"

test-tide-guard:
	@mkdir -p "$(BUILD_EXEC_DIR)"
	$(HOST_CC) $(HOST_CFLAGS) tests/test_tide_guard.c -lm -o "$(BUILD_EXEC_DIR)/test_tide_guard"
	"$(BUILD_EXEC_DIR)/test_tide_guard"

test-thermal-quick: test-tide-guard
	@mkdir -p "$(BUILD_EXEC_DIR)"
	$(HOST_CC) $(HOST_CFLAGS) tools/thermal_dynamic.c src/config.c src/engine.c src/predictor.c -lm -o "$(BUILD_EXEC_DIR)/thermal_dynamic"
	python3 -B tools/test_thermal_dynamic.py --quick --loop "$(BUILD_EXEC_DIR)/thermal_dynamic"
	$(HOST_CC) $(HOST_CFLAGS) tools/test_thermal_recovery.c -lm -o "$(BUILD_EXEC_DIR)/test_thermal_recovery"
	"$(BUILD_EXEC_DIR)/test_thermal_recovery"

# Separate from daemon/package: the pilot is not a production grant.
.PHONY: test-wired-pilot
test-wired-pilot:
	@mkdir -p "$(BUILD_EXEC_DIR)"
	$(HOST_CC) $(HOST_CFLAGS) -DCP_WIRED_PILOT -DCP_PILOT_TEST $(ALL_SRCS) -lzstd -lm -o "$(BUILD_EXEC_DIR)/charged_pilot"
	TMPDIR="$(abspath $(BUILD_EXEC_DIR))" python3 -B tests/test_warsaw_pilot.py "$(BUILD_EXEC_DIR)/charged_pilot"
	TMPDIR="$(abspath $(BUILD_EXEC_DIR))" python3 -B tests/test_mca.py "$(BUILD_EXEC_DIR)/charged_pilot"

test-tide-daemon:
	@mkdir -p "$(BUILD_EXEC_DIR)"
	$(HOST_CC) $(HOST_CFLAGS) $(ALL_SRCS) -lzstd -lm -o "$(BUILD_EXEC_DIR)/charged_host"
	$(HOST_CC) $(HOST_CFLAGS) -DCP_TIDE_FIXTURE $(ALL_SRCS) -lzstd -lm -o "$(BUILD_EXEC_DIR)/charged_fixture"
	TMPDIR="$(abspath $(BUILD_EXEC_DIR))" python3 -B tests/test_tide_daemon.py "$(BUILD_EXEC_DIR)/charged_fixture" "$(BUILD_EXEC_DIR)/charged_host"

test: lint test-tide-guard test-engine test-tide-daemon
	python3 -B tests/test_release.py
	@mkdir -p "$(BUILD_EXEC_DIR)"
	$(HOST_CC) $(HOST_CFLAGS) src/predictor.c tests/test_predictor.c -lm -o "$(BUILD_EXEC_DIR)/test_predictor"
	$(HOST_CC) $(HOST_CFLAGS) src/history.c tests/test_history.c -lzstd -o "$(BUILD_EXEC_DIR)/test_history"
	$(HOST_CC) $(HOST_CFLAGS) src/cpu_temp.c tests/test_cpu_temp.c -o "$(BUILD_EXEC_DIR)/test_cpu_temp"
	TMPDIR="$(BUILD_EXEC_DIR)" "$(BUILD_EXEC_DIR)/test_cpu_temp"
	$(HOST_CC) $(HOST_CFLAGS) tests/test_shadow.c -lm -o "$(BUILD_EXEC_DIR)/test_shadow"
	"$(BUILD_EXEC_DIR)/test_shadow"
	$(HOST_CC) $(HOST_CFLAGS) tools/thermal_loop.c src/config.c src/engine.c src/predictor.c -lm -o "$(BUILD_EXEC_DIR)/thermal_loop"
	$(HOST_CC) $(HOST_CFLAGS) tools/thermal_dynamic.c src/config.c src/engine.c src/predictor.c -lm -o "$(BUILD_EXEC_DIR)/thermal_dynamic"
	python3 -B tools/test_thermal_dynamic.py --loop "$(BUILD_EXEC_DIR)/thermal_dynamic"
	$(HOST_CC) $(HOST_CFLAGS) tools/test_thermal_recovery.c -lm -o "$(BUILD_EXEC_DIR)/test_thermal_recovery"
	"$(BUILD_EXEC_DIR)/test_thermal_recovery"
	$(HOST_CC) $(HOST_CFLAGS) tools/thermal_replay.c -lm -o "$(BUILD_EXEC_DIR)/thermal_replay"
	python3 -B tools/test_thermal_replay.py --replay "$(BUILD_EXEC_DIR)/thermal_replay" --daemon "$(BUILD_EXEC_DIR)/charged_host"
	python3 -B tools/test_thermal_long.py
	python3 -B tools/test_thermal_game.py --loop "$(BUILD_EXEC_DIR)/thermal_loop"
	python3 -B tools/test_thermal_profile.py
	python3 -B tools/test_thermal_joint.py
	python3 tests/test_history.py "$(BUILD_EXEC_DIR)/charged_host" "$(BUILD_EXEC_DIR)/test_history"
	"$(BUILD_EXEC_DIR)/test_predictor" "$(FIXTURE_CSV)"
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
	python3 -B tools/release.py "v$(VERSION)" "$(ZIP_OUT)" $(PACKAGE_EXTRA)
	@ls -lh "$(ZIP_OUT)"

clean:
	rm -rf module/bin/charged module/bin/app-sync-parser "$(BUILD_EXEC_DIR)" build "$(ZIP_OUT)" SHA256SUMS.txt
