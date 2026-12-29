# SPDX-License-Identifier: MIT
LBUSCTL_BIN := $(BUILD)/host/bin/lbusctl
$(LBUSCTL_BIN): $(ROOT)/shared/cli/lbusctl/lbusctl.c $(liblbus_LIB)
	@mkdir -p $(dir $@)
	@echo "  CCLD    lbusctl"
	@$(CC) $(HOST_CFLAGS) $(SHARED_INC) $< $(liblbus_LIB) -o $@
