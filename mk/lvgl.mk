# SPDX-License-Identifier: MIT
# LVGL (deps/src/lvgl, pinned in deps/VERSIONS) as static libraries for the host profile:
#   liblvgl-sdl.a — with LVGL's SDL driver, for the host preview window (LUMEN_PAL_HOST_SDL)
#   liblvgl.a     — no platform drivers, for apps (libui) and the compositor
# Other profiles get their own variants when those toolchains land (B1, A7).

LVGL_DIR      := $(DEPS)/lvgl
LVGL_SRCS     := $(shell find $(LVGL_DIR)/src -name '*.c' 2>/dev/null)
LVGL_BASE_CFLAGS := -std=gnu11 -O2 -g -march=x86-64-v2 -DLV_CONF_INCLUDE_SIMPLE -I$(ROOT)/deps -I$(LVGL_DIR) -w
LVGL_INC      := -I$(ROOT)/deps -I$(LVGL_DIR) -DLV_CONF_INCLUDE_SIMPLE

LVGL_HOST_OBJ := $(patsubst $(LVGL_DIR)/%.c,$(BUILD)/host/lvgl-sdl/%.o,$(LVGL_SRCS))
LVGL_HOST_LIB := $(BUILD)/host/liblvgl-sdl.a
LVGL_APP_OBJ  := $(patsubst $(LVGL_DIR)/%.c,$(BUILD)/host/lvgl-app/%.o,$(LVGL_SRCS))
LVGL_APP_LIB  := $(BUILD)/host/liblvgl.a

$(BUILD)/host/lvgl-sdl/%.o: $(LVGL_DIR)/%.c $(ROOT)/deps/lv_conf.h
	@mkdir -p $(dir $@)
	@$(CC) $(LVGL_BASE_CFLAGS) -DLUMEN_PAL_HOST_SDL $(shell sdl2-config --cflags 2>/dev/null) -c $< -o $@

$(BUILD)/host/lvgl-app/%.o: $(LVGL_DIR)/%.c $(ROOT)/deps/lv_conf.h
	@mkdir -p $(dir $@)
	@$(CC) $(LVGL_BASE_CFLAGS) -c $< -o $@

$(LVGL_HOST_LIB): $(LVGL_HOST_OBJ)
	@echo "  AR      $(notdir $@) ($(words $(LVGL_HOST_OBJ)) objects)"
	@rm -f $@ && $(AR) rcs $@ $^

$(LVGL_APP_LIB): $(LVGL_APP_OBJ)
	@echo "  AR      $(notdir $@) ($(words $(LVGL_APP_OBJ)) objects)"
	@rm -f $@ && $(AR) rcs $@ $^
