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

# LumenFS (S7): the POSIX semantics suite through lumenfs-fuse.
POSIX_SUITE := $(BUILD)/host/bin/posix_suite
$(POSIX_SUITE): $(ROOT)/tests/posix/posix_suite.c
	@mkdir -p $(dir $@)
	@echo "  CCLD    posix_suite"
	@$(CC) -std=gnu17 -O1 -g $(WARN) $(HOST_SAN) $< -lpthread -o $@
check-integration: check-lumenfs-fuse
check-lumenfs-fuse: $(LUMENFS_TOOL_BINS) $(LUMENFS_FUSE_BIN) $(POSIX_SUITE)
	@$(ROOT)/tests/integration/test_lumenfs_fuse.sh $(BUILD)/host/bin

# The annotated example in docs/lumenfs-format.md §12 must match what the tools produce.
LUMENFS_EXAMPLE := $(ROOT)/docs/lumenfs-example.txt
lumenfs-example: $(LUMENFS_TOOL_BINS)
	@rm -f $(BUILD)/lumenfs-example.img
	@$(BUILD)/host/bin/mkfs.lumenfs -q -L demo -U 00112233-4455-6677-8899-aabbccddeeff -S 0 $(BUILD)/lumenfs-example.img 16M
	@$(BUILD)/host/bin/lumenfs-debug --annotate $(BUILD)/lumenfs-example.img > $(LUMENFS_EXAMPLE)
	@echo "  GEN     docs/lumenfs-example.txt"
check-integration: check-lumenfs-doc
check-lumenfs-doc: $(LUMENFS_TOOL_BINS)
	@rm -f $(BUILD)/lumenfs-example.img
	@$(BUILD)/host/bin/mkfs.lumenfs -q -L demo -U 00112233-4455-6677-8899-aabbccddeeff -S 0 $(BUILD)/lumenfs-example.img 16M
	@$(BUILD)/host/bin/lumenfs-debug --annotate $(BUILD)/lumenfs-example.img | diff -u $(LUMENFS_EXAMPLE) - >/dev/null \
	    && echo "[TEST] integration.lumenfs_doc PASS" \
	    || { echo "[TEST] integration.lumenfs_doc FAIL (run make lumenfs-example)"; exit 1; }
