# SPDX-License-Identifier: MIT
# Lumen Core kernel build.

KERNEL_DIR   := $(ROOT)/core/kernel
KERNEL_SRCS  := $(shell find $(KERNEL_DIR) -name '*.c')
KERNEL_OBJS  := $(patsubst $(KERNEL_DIR)/%.c,$(BUILD)/core/kernel/%.o,$(KERNEL_SRCS))
KERNEL_ELF   := $(BUILD)/core/lumen-kernel
KERNEL_INC   := -I$(KERNEL_DIR)/include -I$(KERNEL_DIR) -I$(DEPS)/limine/limine-protocol/include

$(BUILD)/core/kernel/%.o: $(KERNEL_DIR)/%.c
	@mkdir -p $(dir $@)
	@echo "  CC      core/kernel/$*.c"
	@$(CC) $(KERNEL_CFLAGS) $(KERNEL_INC) -MMD -MP -c $< -o $@

$(KERNEL_ELF): $(KERNEL_OBJS) $(KERNEL_DIR)/linker.ld
	@echo "  LD      $(notdir $@)"
	@$(LD) $(KERNEL_LDFLAGS) -T $(KERNEL_DIR)/linker.ld $(KERNEL_OBJS) -o $@

-include $(KERNEL_OBJS:.o=.d)
