# SPDX-License-Identifier: MIT
# Host unit tests: tests/unit/test_*.c, each a standalone program built with sanitizers.
# Kernel library code that is OS-independent is compiled in directly (e.g. printk formatting).

UNIT_SRCS := $(wildcard $(ROOT)/tests/unit/test_*.c)
UNIT_BINS := $(patsubst $(ROOT)/tests/unit/%.c,$(BUILD)/tests/unit/%,$(UNIT_SRCS))

$(BUILD)/tests/unit/test_printk: $(ROOT)/tests/unit/test_printk.c $(ROOT)/core/kernel/lib/printk.c
	@mkdir -p $(dir $@)
	@echo "  CC      tests/unit/test_printk"
	@$(CC) $(HOST_CFLAGS) $(HOST_SAN) -DLUMEN_HOSTED_TEST -I$(ROOT)/core/kernel/include $^ -o $@
