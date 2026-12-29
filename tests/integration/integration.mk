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

# LWP end-to-end: a test compositor drives a real libui/LVGL app.
LWP_DEMO_APP := $(INTEG_DIR)/lwp_demo_app
LWP_SESSION_TEST := $(INTEG_DIR)/test_lwp_session

$(LWP_DEMO_APP): $(ROOT)/tests/integration/lwp_demo_app.c $(LIBUI_SAN_LIB) $(LIBTHEME_SAN_LIB) $(libconf_SAN_LIB) $(liblwp_SAN_LIB) $(LVGL_APP_LIB)
	@mkdir -p $(dir $@)
	@echo "  CCLD    tests/integration/lwp_demo_app"
	@$(CC) $(HOST_CFLAGS) $(HOST_SAN) $(SHARED_INC) $(LVGL_INC) $< $(UI_APP_SAN_LIBS) -o $@

$(LWP_SESSION_TEST): $(ROOT)/tests/integration/test_lwp_session.c $(liblwp_SAN_LIB) $(libpngw_SAN_LIB)
	@mkdir -p $(dir $@)
	@echo "  CC      tests/integration/test_lwp_session"
	@$(CC) $(HOST_CFLAGS) $(HOST_SAN) $(SHARED_INC) -I$(ROOT)/tests $< $(liblwp_SAN_LIB) $(libpngw_SAN_LIB) -o $@

INTEG_DEPS += $(LWP_DEMO_APP) $(LWP_SESSION_TEST)

check-integration: check-lwp-session
check-lwp-session: $(LWP_DEMO_APP) $(LWP_SESSION_TEST)
	@mkdir -p $(BUILD)/tests/screens
	@$(LWP_SESSION_TEST) $(LWP_DEMO_APP) $(BUILD)/tests/screens

# Compositor (S2): the real compositor (headless PAL, sanitizers) drives the real LVGL demo app.
check-integration: check-compositor
check-compositor: $(COMP_HEADLESS_SAN_BIN) $(LWP_DEMO_APP)
	@mkdir -p $(BUILD)/tests/screens
	@python3 $(ROOT)/tests/integration/test_compositor.py $(COMP_HEADLESS_SAN_BIN) $(LWP_DEMO_APP) $(BUILD)/tests/screens
