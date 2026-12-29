# SPDX-License-Identifier: MIT
# lumen-compositor: built once per PAL backend.
#   lumen-compositor           host-sdl (interactive window on the dev machine)
#   lumen-compositor-headless  headless (tests and CI); a sanitizer build is used by the tests

COMP_SRCS := $(wildcard $(ROOT)/shared/services/compositor/*.c)
COMP_DEPS := $(COMP_SRCS) $(ROOT)/shared/services/compositor/comp.h $(ROOT)/shared/include/lumen/pal.h $(wildcard $(ROOT)/shared/include/lumen/*.h)
COMP_INC := $(SHARED_INC) $(LVGL_INC)
COMP_LIBS := $(LIBTHEME_LIB) $(liblwp_LIB) $(libkeymap_LIB) $(libconf_LIB) $(libpngw_LIB) $(LVGL_APP_LIB) -lpthread -lm
COMP_SAN_LIBS := $(LIBTHEME_SAN_LIB) $(liblwp_SAN_LIB) $(libkeymap_SAN_LIB) $(libconf_SAN_LIB) $(libpngw_SAN_LIB) $(LVGL_APP_LIB) -lpthread -lm

COMP_BIN := $(BUILD)/host/bin/lumen-compositor
COMP_HEADLESS_BIN := $(BUILD)/host/bin/lumen-compositor-headless
COMP_HEADLESS_SAN_BIN := $(BUILD)/host-san/bin/lumen-compositor-headless

$(COMP_BIN): $(COMP_DEPS) $(ROOT)/shared/pal/host-sdl/pal_sdl.c $(LIBTHEME_LIB) $(liblwp_LIB) $(libkeymap_LIB) $(libconf_LIB) $(libpngw_LIB) $(LVGL_APP_LIB)
	@mkdir -p $(dir $@)
	@echo "  CCLD    lumen-compositor (host-sdl)"
	@$(CC) $(HOST_CFLAGS) $(COMP_INC) $(shell sdl2-config --cflags) $(COMP_SRCS) $(ROOT)/shared/pal/host-sdl/pal_sdl.c \
	    $(COMP_LIBS) $(shell sdl2-config --libs) -o $@

$(COMP_HEADLESS_BIN): $(COMP_DEPS) $(ROOT)/shared/pal/headless/pal_headless.c $(LIBTHEME_LIB) $(liblwp_LIB) $(libkeymap_LIB) $(libconf_LIB) $(libpngw_LIB) $(LVGL_APP_LIB)
	@mkdir -p $(dir $@)
	@echo "  CCLD    lumen-compositor-headless"
	@$(CC) $(HOST_CFLAGS) $(COMP_INC) $(COMP_SRCS) $(ROOT)/shared/pal/headless/pal_headless.c $(COMP_LIBS) -o $@

$(COMP_HEADLESS_SAN_BIN): $(COMP_DEPS) $(ROOT)/shared/pal/headless/pal_headless.c $(LIBTHEME_SAN_LIB) $(liblwp_SAN_LIB) $(libkeymap_SAN_LIB) $(libconf_SAN_LIB) $(libpngw_SAN_LIB) $(LVGL_APP_LIB)
	@mkdir -p $(dir $@)
	@echo "  CCLD    lumen-compositor-headless (sanitizers)"
	@$(CC) $(HOST_CFLAGS) $(HOST_SAN) $(COMP_INC) $(COMP_SRCS) $(ROOT)/shared/pal/headless/pal_headless.c $(COMP_SAN_LIBS) -o $@

compositor: $(COMP_BIN) $(COMP_HEADLESS_BIN)
