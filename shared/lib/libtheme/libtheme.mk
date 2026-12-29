# SPDX-License-Identifier: MIT
# libtheme (the Lumen look: appearance, fonts, LVGL theme): needs LVGL headers, so it has its own rules instead of mk/hostlib.mk.
# Link order: $(LIBTHEME_LIB) $(libconf_LIB) $(LVGL_APP_LIB)

LIBTHEME_SRCS    := $(wildcard $(ROOT)/shared/lib/libtheme/*.c)
LIBTHEME_LIB     := $(BUILD)/host/lib/libtheme.a
LIBTHEME_SAN_LIB := $(BUILD)/host-san/lib/libtheme.a
LIBTHEME_CFLAGS  := $(HOST_CFLAGS) $(SHARED_INC) $(LVGL_INC) -DLUMEN_FONT_DIR_DEFAULT=\"$(DEPS)/fonts\"

$(BUILD)/host/obj/libtheme/%.o: $(ROOT)/shared/lib/libtheme/%.c
	@mkdir -p $(dir $@)
	@echo "  CC      shared/lib/libtheme/$*.c"
	@$(CC) $(LIBTHEME_CFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/host-san/obj/libtheme/%.o: $(ROOT)/shared/lib/libtheme/%.c
	@mkdir -p $(dir $@)
	@$(CC) $(LIBTHEME_CFLAGS) $(HOST_SAN) -MMD -MP -c $< -o $@

$(LIBTHEME_LIB): $(patsubst $(ROOT)/shared/lib/libtheme/%.c,$(BUILD)/host/obj/libtheme/%.o,$(LIBTHEME_SRCS))
	@mkdir -p $(dir $@)
	@rm -f $@ && $(AR) rcs $@ $^

$(LIBTHEME_SAN_LIB): $(patsubst $(ROOT)/shared/lib/libtheme/%.c,$(BUILD)/host-san/obj/libtheme/%.o,$(LIBTHEME_SRCS))
	@mkdir -p $(dir $@)
	@rm -f $@ && $(AR) rcs $@ $^

-include $(patsubst $(ROOT)/shared/lib/libtheme/%.c,$(BUILD)/host/obj/libtheme/%.d,$(LIBTHEME_SRCS))
