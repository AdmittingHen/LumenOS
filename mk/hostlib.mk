# SPDX-License-Identifier: MIT
# Host builds of the shared libraries in shared/lib/<name>/: a normal variant for host programs and a
# sanitizer variant (ASan + UBSan) for tests. Add a library by listing it in HOST_LIBS.

HOST_LIBS     := liblbus libconf libpngw liblwp libkeymap libauth liblumenfs
SHARED_INC    := -I$(ROOT)/shared/include -I$(DEPS)/monocypher/src

# Monocypher (BSD-2-Clause OR CC0): third-party, built with its own flags, not our warning set.
MONOCYPHER_SRC     := $(DEPS)/monocypher/src/monocypher.c
MONOCYPHER_LIB     := $(BUILD)/host/lib/libmonocypher.a
MONOCYPHER_SAN_LIB := $(BUILD)/host-san/lib/libmonocypher.a
MONOCYPHER_FLAGS   := -std=c99 -O2 -g -fPIC -w
$(MONOCYPHER_LIB): $(MONOCYPHER_SRC)
	@mkdir -p $(dir $@) $(BUILD)/host/obj/monocypher
	@echo "  CC      monocypher"
	@$(CC) $(MONOCYPHER_FLAGS) -c $< -o $(BUILD)/host/obj/monocypher/monocypher.o
	@rm -f $@ && $(AR) rcs $@ $(BUILD)/host/obj/monocypher/monocypher.o
$(MONOCYPHER_SAN_LIB): $(MONOCYPHER_SRC)
	@mkdir -p $(dir $@) $(BUILD)/host-san/obj/monocypher
	@$(CC) $(MONOCYPHER_FLAGS) $(HOST_SAN) -c $< -o $(BUILD)/host-san/obj/monocypher/monocypher.o
	@rm -f $@ && $(AR) rcs $@ $(BUILD)/host-san/obj/monocypher/monocypher.o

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
