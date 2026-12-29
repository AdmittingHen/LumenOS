# SPDX-License-Identifier: MIT
# Host integration tests: real daemons and processes, sanitizer builds.

INTEG_DIR := $(BUILD)/tests/integration
LBUS_TEST_SERVICE := $(INTEG_DIR)/lbus_test_service
LBUS_BUS_TEST := $(INTEG_DIR)/test_lbus_bus

$(LBUS_TEST_SERVICE): $(ROOT)/tests/integration/lbus_test_service.c $(liblbus_SAN_LIB)
	@mkdir -p $(dir $@)
	@$(CC) $(HOST_CFLAGS) $(HOST_SAN) $(SHARED_INC) $< $(liblbus_SAN_LIB) -o $@

$(LBUS_BUS_TEST): $(ROOT)/tests/integration/test_lbus_bus.c $(liblbus_SAN_LIB)
	@mkdir -p $(dir $@)
	@echo "  CC      tests/integration/test_lbus_bus"
	@$(CC) $(HOST_CFLAGS) $(HOST_SAN) $(SHARED_INC) -I$(ROOT)/tests $< $(liblbus_SAN_LIB) -lpthread -o $@

INTEG_DEPS := $(LBUS_BUS_TEST) $(LBUS_TEST_SERVICE) $(LBUSD_SAN_BIN)

check-integration: $(INTEG_DEPS)
	@$(LBUS_BUS_TEST) $(LBUSD_SAN_BIN) $(LBUS_TEST_SERVICE)
