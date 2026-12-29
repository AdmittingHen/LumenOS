# SPDX-License-Identifier: MIT
# Hybrid BIOS + UEFI ISO images through Limine (PLAN.md §0, §9.2 A1).

LIMINE_DIR := $(DEPS)/limine
LIMINE_BIN := $(LIMINE_DIR)/bin
CORE_ISO   := $(BUILD)/lumen-core.iso
CORE_ISO_ROOT := $(BUILD)/core/iso-root

$(CORE_ISO): $(KERNEL_ELF) $(ROOT)/core/iso/limine.conf
	@echo "  ISO     $(notdir $@)"
	@rm -rf $(CORE_ISO_ROOT) && mkdir -p $(CORE_ISO_ROOT)/boot/limine $(CORE_ISO_ROOT)/EFI/BOOT
	@cp $(KERNEL_ELF) $(CORE_ISO_ROOT)/boot/lumen-kernel
	@cp $(ROOT)/core/iso/limine.conf $(CORE_ISO_ROOT)/boot/limine/limine.conf
	@cp $(LIMINE_BIN)/limine-bios.sys $(LIMINE_BIN)/limine-bios-cd.bin $(LIMINE_BIN)/limine-uefi-cd.bin \
	    $(CORE_ISO_ROOT)/boot/limine/
	@cp $(LIMINE_BIN)/BOOTX64.EFI $(CORE_ISO_ROOT)/EFI/BOOT/
	@xorriso -as mkisofs -R -r -J -b boot/limine/limine-bios-cd.bin \
	    -no-emul-boot -boot-load-size 4 -boot-info-table -hfsplus \
	    -apm-block-size 2048 --efi-boot boot/limine/limine-uefi-cd.bin \
	    -efi-boot-part --efi-boot-image --protective-msdos-label \
	    $(CORE_ISO_ROOT) -o $@ 2>/dev/null
	@$(LIMINE_BIN)/limine bios-install $@ 2>/dev/null
