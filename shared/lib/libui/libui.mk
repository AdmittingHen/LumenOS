# SPDX-License-Identifier: MIT
# libui (LVGL apps in LWP windows): needs LVGL headers, so it has its own rules instead of mk/hostlib.mk.
# Link order for apps: $(LIBUI_LIB) $(liblwp_LIB) $(LVGL_APP_LIB) -lpthread -lm

LIBUI_SRCS    := $(wildcard $(ROOT)/shared/lib/libui/*.c)
LIBUI_LIB     := $(BUILD)/host/lib/libui.a
LIBUI_SAN_LIB := $(BUILD)/host-san/lib/libui.a
LIBUI_CFLAGS  := $(HOST_CFLAGS) $(SHARED_INC) $(LVGL_INC)
UI_APP_LIBS     := $(LIBUI_LIB) $(LIBTHEME_LIB) $(libconf_LIB) $(liblwp_LIB) $(LVGL_APP_LIB) -lpthread -lm
UI_APP_SAN_LIBS := $(LIBUI_SAN_LIB) $(LIBTHEME_SAN_LIB) $(libconf_SAN_LIB) $(liblwp_SAN_LIB) $(LVGL_APP_LIB) -lpthread -lm

$(BUILD)/host/obj/libui/%.o: $(ROOT)/shared/lib/libui/%.c
	@mkdir -p $(dir $@)
	@echo "  CC      shared/lib/libui/$*.c"
	@$(CC) $(LIBUI_CFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/host-san/obj/libui/%.o: $(ROOT)/shared/lib/libui/%.c
	@mkdir -p $(dir $@)
	@$(CC) $(LIBUI_CFLAGS) $(HOST_SAN) -MMD -MP -c $< -o $@

$(LIBUI_LIB): $(patsubst $(ROOT)/shared/lib/libui/%.c,$(BUILD)/host/obj/libui/%.o,$(LIBUI_SRCS))
	@mkdir -p $(dir $@)
	@rm -f $@ && $(AR) rcs $@ $^

$(LIBUI_SAN_LIB): $(patsubst $(ROOT)/shared/lib/libui/%.c,$(BUILD)/host-san/obj/libui/%.o,$(LIBUI_SRCS))
	@mkdir -p $(dir $@)
	@rm -f $@ && $(AR) rcs $@ $^

-include $(patsubst $(ROOT)/shared/lib/libui/%.c,$(BUILD)/host/obj/libui/%.d,$(LIBUI_SRCS))
