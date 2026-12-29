# SPDX-License-Identifier: MIT
# LumenFS tools for the host (the same sources build for Lumen's userland later).
LUMENFS_TOOLS := mkfs.lumenfs fsck.lumenfs lumenfs-tune lumenfs-debug
LUMENFS_TOOL_BINS := $(patsubst %,$(BUILD)/host/bin/%,$(LUMENFS_TOOLS))
LUMENFS_TOOL_DEPS := $(ROOT)/shared/cli/lumenfs/bdev_file.h $(liblumenfs_LIB)

$(BUILD)/host/bin/mkfs.lumenfs: $(ROOT)/shared/cli/lumenfs/mkfs.c $(LUMENFS_TOOL_DEPS)
$(BUILD)/host/bin/fsck.lumenfs: $(ROOT)/shared/cli/lumenfs/fsck.c $(LUMENFS_TOOL_DEPS)
$(BUILD)/host/bin/lumenfs-tune: $(ROOT)/shared/cli/lumenfs/tune.c $(LUMENFS_TOOL_DEPS)
$(BUILD)/host/bin/lumenfs-debug: $(ROOT)/shared/cli/lumenfs/debug.c $(LUMENFS_TOOL_DEPS)
$(LUMENFS_TOOL_BINS):
	@mkdir -p $(dir $@)
	@echo "  CCLD    $(notdir $@)"
	@$(CC) $(HOST_CFLAGS) $(SHARED_INC) $< $(liblumenfs_LIB) -o $@

# lumenfs-fuse (host only; needs libfuse3)
LUMENFS_FUSE_BIN := $(BUILD)/host/bin/lumenfs-fuse
$(LUMENFS_FUSE_BIN): $(ROOT)/tools/lumenfs-fuse/lumenfs_fuse.c $(LUMENFS_TOOL_DEPS)
	@mkdir -p $(dir $@)
	@echo "  CCLD    lumenfs-fuse"
	@$(CC) $(HOST_CFLAGS) $(SHARED_INC) -I$(ROOT)/shared/cli/lumenfs $(shell pkg-config --cflags fuse3) $< \
	    $(liblumenfs_LIB) $(shell pkg-config --libs fuse3) -o $@

lumenfs-tools: $(LUMENFS_TOOL_BINS)
