# SPDX-License-Identifier: MIT
# `make stylesheet` renders the design system style sheet (docs/design-system.md) to build/design/stylesheet.png.
STYLESHEET_BIN := $(BUILD)/host/bin/stylesheet
STYLESHEET_PNG := $(BUILD)/design/stylesheet.png

$(STYLESHEET_BIN): $(ROOT)/tools/stylesheet/stylesheet.c $(ROOT)/shared/include/lumen/design.h $(libpngw_LIB) $(LVGL_APP_LIB)
	@mkdir -p $(dir $@)
	@echo "  CCLD    stylesheet"
	@$(CC) $(HOST_CFLAGS) $(SHARED_INC) $(LVGL_INC) $< $(libpngw_LIB) $(LVGL_APP_LIB) -lpthread -lm -o $@

stylesheet: $(STYLESHEET_BIN)
	@mkdir -p $(dir $(STYLESHEET_PNG))
	@$(STYLESHEET_BIN) $(DEPS)/fonts $(STYLESHEET_PNG)
