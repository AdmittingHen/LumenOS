# SPDX-License-Identifier: MIT
# lbusd (Lumen Bus daemon), host build. A sanitizer build is used by the integration tests.

LBUSD_SRCS := $(wildcard $(ROOT)/shared/services/lbusd/*.c)
LBUSD_BIN := $(BUILD)/host/bin/lbusd
LBUSD_SAN_BIN := $(BUILD)/host-san/bin/lbusd

$(LBUSD_BIN): $(LBUSD_SRCS) $(ROOT)/shared/services/lbusd/lbusd.h $(liblbus_LIB) $(libconf_LIB)
	@mkdir -p $(dir $@)
	@echo "  CCLD    lbusd"
	@$(CC) $(HOST_CFLAGS) -D_GNU_SOURCE $(SHARED_INC) $(LBUSD_SRCS) $(liblbus_LIB) $(libconf_LIB) -o $@

$(LBUSD_SAN_BIN): $(LBUSD_SRCS) $(ROOT)/shared/services/lbusd/lbusd.h $(liblbus_SAN_LIB) $(libconf_SAN_LIB)
	@mkdir -p $(dir $@)
	@$(CC) $(HOST_CFLAGS) $(HOST_SAN) -D_GNU_SOURCE $(SHARED_INC) $(LBUSD_SRCS) $(liblbus_SAN_LIB) $(libconf_SAN_LIB) -o $@
