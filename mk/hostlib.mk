# SPDX-License-Identifier: MIT
# Host builds of the shared libraries in shared/lib/<name>/: a normal variant for host programs and a
# sanitizer variant (ASan + UBSan) for tests. Add a library by listing it in HOST_LIBS.

HOST_LIBS     := liblbus libconf libpngw liblwp libkeymap
SHARED_INC    := -I$(ROOT)/shared/include

$(BUILD)/host/obj/%.o: $(ROOT)/shared/lib/%.c
	@mkdir -p $(dir $@)
	@echo "  CC      shared/lib/$*.c"
	@$(CC) $(HOST_CFLAGS) $(SHARED_INC) -MMD -MP -c $< -o $@

$(BUILD)/host-san/obj/%.o: $(ROOT)/shared/lib/%.c
	@mkdir -p $(dir $@)
	@$(CC) $(HOST_CFLAGS) $(HOST_SAN) $(SHARED_INC) -MMD -MP -c $< -o $@

define host_lib_rules
$(1)_SRCS := $$(wildcard $(ROOT)/shared/lib/$(1)/*.c)
$(1)_LIB := $(BUILD)/host/lib/$(1).a
$(1)_SAN_LIB := $(BUILD)/host-san/lib/$(1).a
$$($(1)_LIB): $$(patsubst $(ROOT)/shared/lib/%.c,$(BUILD)/host/obj/%.o,$$($(1)_SRCS))
	@mkdir -p $$(dir $$@)
	@rm -f $$@ && $(AR) rcs $$@ $$^
$$($(1)_SAN_LIB): $$(patsubst $(ROOT)/shared/lib/%.c,$(BUILD)/host-san/obj/%.o,$$($(1)_SRCS))
	@mkdir -p $$(dir $$@)
	@rm -f $$@ && $(AR) rcs $$@ $$^
-include $$(patsubst $(ROOT)/shared/lib/%.c,$(BUILD)/host/obj/%.d,$$($(1)_SRCS))
-include $$(patsubst $(ROOT)/shared/lib/%.c,$(BUILD)/host-san/obj/%.d,$$($(1)_SRCS))
endef
$(foreach l,$(HOST_LIBS),$(eval $(call host_lib_rules,$(l))))
