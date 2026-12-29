# SPDX-License-Identifier: MIT
# Lumen OS top-level build (PLAN.md §4). Run `make help` for targets.

ROOT  := $(abspath .)
BUILD := $(ROOT)/build
DEPS  := $(ROOT)/deps/src

.DEFAULT_GOAL := help
.PHONY: help all deps doctor host run-host core-iso run-core run-core-bios check check-quick \
        check-unit check-host check-core check-integration check-fuzz stylesheet compositor clean distclean

include mk/toolchain.mk
include mk/lvgl.mk
include mk/hostlib.mk
include shared/lib/libtheme/libtheme.mk
include shared/lib/libui/libui.mk
include core/kernel/kernel.mk
include mk/iso.mk
include shared/pal/host-sdl/host.mk
include shared/services/lbusd/lbusd.mk
include shared/cli/lbusctl/lbusctl.mk
include shared/services/compositor/compositor.mk
include tools/stylesheet/stylesheet.mk
include shared/cli/lumenfs/lumenfs.mk
include tests/unit/unit.mk
include tests/integration/integration.mk
include tests/fuzz/fuzz.mk

QEMU_TEST := python3 $(ROOT)/tools/qemu-test.py

help:
	@echo "Lumen OS build targets:"
	@echo "  deps          fetch pinned dependencies and build Limine (tools/fetch-deps.sh)"
	@echo "  doctor        check host tools"
	@echo "  host          build the desktop preview for the dev machine (SDL)"
	@echo "  run-host      run it"
	@echo "  core-iso      build build/lumen-core.iso"
	@echo "  run-core      boot Lumen Core in QEMU (UEFI); run-core-bios for SeaBIOS"
	@echo "  check         every test available at this stage; check-quick for a fast subset"
	@echo "  clean         remove build/"

all: host core-iso $(LBUSD_BIN) $(LBUSCTL_BIN) compositor lumenfs-tools

deps:
	@$(ROOT)/tools/fetch-deps.sh

doctor:
	@$(ROOT)/tools/doctor.sh

core-iso: $(CORE_ISO)

run-core: $(CORE_ISO)
	$(QEMU_TEST) run --iso $(CORE_ISO) --firmware uefi

run-core-bios: $(CORE_ISO)
	$(QEMU_TEST) run --iso $(CORE_ISO) --firmware bios

check-unit: $(UNIT_BINS)
	@set -e; for t in $(UNIT_BINS); do $$t; done

check-host: $(HOST_BIN)
	@$(QEMU_TEST) host-screenshot --bin $(HOST_BIN) --out $(BUILD)/tests/host-preview.png

check-core: $(CORE_ISO)
	@$(QEMU_TEST) suite --iso $(CORE_ISO) --suite $(ROOT)/tests/boot/core-phase0.json --out $(BUILD)/tests

check-quick: check-unit check-integration $(CORE_ISO)
	@$(QEMU_TEST) suite --iso $(CORE_ISO) --suite $(ROOT)/tests/boot/core-phase0.json --out $(BUILD)/tests --quick

check: check-unit check-integration check-fuzz check-host check-core
	@echo "make check: all passed"

clean:
	rm -rf $(BUILD)

distclean: clean
	rm -rf $(DEPS)
