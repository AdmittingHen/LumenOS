# SPDX-License-Identifier: MIT
# Host unit tests: tests/unit/test_*.c, each a standalone program built with sanitizers and linked
# against the sanitizer variant of every shared library. Kernel library code that is OS-independent
# is compiled in directly (test_printk).

UNIT_SRCS := $(wildcard $(ROOT)/tests/unit/test_*.c)
UNIT_BINS := $(patsubst $(ROOT)/tests/unit/%.c,$(BUILD)/tests/unit/%,$(UNIT_SRCS))
UNIT_LIBS := $(foreach l,$(HOST_LIBS),$($(l)_SAN_LIB)) $(MONOCYPHER_SAN_LIB)

$(BUILD)/tests/unit/test_printk: $(ROOT)/tests/unit/test_printk.c $(ROOT)/core/kernel/lib/printk.c
	@mkdir -p $(dir $@)
	@echo "  CC      tests/unit/test_printk"
	@$(CC) $(HOST_CFLAGS) $(HOST_SAN) -DLUMEN_HOSTED_TEST -I$(ROOT)/core/kernel/include $^ -o $@

$(BUILD)/tests/unit/%: $(ROOT)/tests/unit/%.c $(UNIT_LIBS) $(wildcard $(ROOT)/shared/include/lumen/*.h)
	@mkdir -p $(dir $@)
	@echo "  CC      tests/unit/$*"
	@$(CC) $(HOST_CFLAGS) $(HOST_SAN) $(SHARED_INC) -I$(ROOT)/tests $< $(UNIT_LIBS) -lm -o $@

# test_appearance links libtheme; only appearance.o is pulled from the archive, so no LVGL is needed.
$(BUILD)/tests/unit/test_appearance: $(ROOT)/tests/unit/test_appearance.c $(LIBTHEME_SAN_LIB) $(UNIT_LIBS) $(wildcard $(ROOT)/shared/include/lumen/*.h)
	@mkdir -p $(dir $@)
	@echo "  CC      tests/unit/test_appearance"
	@$(CC) $(HOST_CFLAGS) $(HOST_SAN) $(SHARED_INC) -I$(ROOT)/tests $< $(LIBTHEME_SAN_LIB) $(UNIT_LIBS) -lm -o $@
