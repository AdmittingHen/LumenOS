# SPDX-License-Identifier: MIT
# Builds LVGL (deps/src/lvgl, pinned in deps/VERSIONS) as a static library for the host profile.
# Other profiles get their own rule when those toolchains land (B1, A7).

LVGL_DIR      := $(DEPS)/lvgl
LVGL_SRCS     := $(shell find $(LVGL_DIR)/src -name '*.c' 2>/dev/null)
LVGL_HOST_OBJ := $(patsubst $(LVGL_DIR)/%.c,$(BUILD)/host/lvgl/%.o,$(LVGL_SRCS))
LVGL_HOST_LIB := $(BUILD)/host/liblvgl.a
LVGL_CFLAGS   := -std=gnu11 -O2 -g -march=x86-64-v2 -DLV_CONF_INCLUDE_SIMPLE -DLUMEN_PAL_HOST_SDL \
                 -I$(ROOT)/deps -I$(LVGL_DIR) $(shell sdl2-config --cflags 2>/dev/null) -w

$(BUILD)/host/lvgl/%.o: $(LVGL_DIR)/%.c $(ROOT)/deps/lv_conf.h
	@mkdir -p $(dir $@)
	@$(CC) $(LVGL_CFLAGS) -c $< -o $@

$(LVGL_HOST_LIB): $(LVGL_HOST_OBJ)
	@echo "  AR      $(notdir $@) ($(words $(LVGL_HOST_OBJ)) objects)"
	@rm -f $@ && $(AR) rcs $@ $^
