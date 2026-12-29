# SPDX-License-Identifier: MIT
# Host (dev machine) build of the Lumen desktop on SDL2.

HOST_DIR  := $(ROOT)/shared/pal/host-sdl
HOST_BIN  := $(BUILD)/host/lumen-host
HOST_SRCS := $(HOST_DIR)/lumen_host.c $(ROOT)/shared/lib/libpngw/pngw.c
HOST_INC  := -I$(ROOT)/shared/include -I$(ROOT)/deps -I$(LVGL_DIR) -DLV_CONF_INCLUDE_SIMPLE -DLUMEN_PAL_HOST_SDL \
             $(shell sdl2-config --cflags 2>/dev/null)

$(HOST_BIN): $(HOST_SRCS) $(LVGL_HOST_LIB)
	@mkdir -p $(dir $@)
	@echo "  CCLD    $(notdir $@)"
	@$(CC) $(HOST_CFLAGS) $(HOST_INC) $(HOST_SRCS) $(LVGL_HOST_LIB) $(shell sdl2-config --libs) -lpthread -lm -o $@

host: $(HOST_BIN)

run-host: $(HOST_BIN)
	$(HOST_BIN)
