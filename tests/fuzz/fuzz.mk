# SPDX-License-Identifier: MIT
# libFuzzer targets (clang -fsanitize=fuzzer). `make check-fuzz` runs each for FUZZ_SECONDS
# (short in `make check`; the nightly CI job runs them longer). Corpora live in build/fuzz/<target>/.

FUZZ_SECONDS ?= 10
FUZZ_TARGETS := fuzz_lbus_msg fuzz_lbus_text fuzz_conf fuzz_lwp fuzz_accounts fuzz_phc fuzz_lumenfs
FUZZ_BINS := $(patsubst %,$(BUILD)/fuzz/%,$(FUZZ_TARGETS))
FUZZ_FLAGS := -std=c17 -O1 -g -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=undefined -D_GNU_SOURCE

$(BUILD)/fuzz/fuzz_lbus_%: $(ROOT)/tests/fuzz/fuzz_lbus_%.c $(liblbus_SRCS)
	@mkdir -p $(dir $@)
	@echo "  FUZZ    $(notdir $@)"
	@$(CC) $(FUZZ_FLAGS) $(SHARED_INC) $^ -lm -o $@

$(BUILD)/fuzz/fuzz_conf: $(ROOT)/tests/fuzz/fuzz_conf.c $(libconf_SRCS)
	@mkdir -p $(dir $@)
	@echo "  FUZZ    $(notdir $@)"
	@$(CC) $(FUZZ_FLAGS) $(SHARED_INC) $^ -o $@

$(BUILD)/fuzz/fuzz_lwp: $(ROOT)/tests/fuzz/fuzz_lwp.c $(liblwp_SRCS)
	@mkdir -p $(dir $@)
	@echo "  FUZZ    $(notdir $@)"
	@$(CC) $(FUZZ_FLAGS) $(SHARED_INC) $^ -o $@

$(BUILD)/fuzz/fuzz_accounts $(BUILD)/fuzz/fuzz_phc: $(BUILD)/fuzz/%: $(ROOT)/tests/fuzz/%.c $(libauth_SRCS) $(MONOCYPHER_SRC)
	@mkdir -p $(dir $@)
	@echo "  FUZZ    $(notdir $@)"
	@$(CC) $(FUZZ_FLAGS) $(SHARED_INC) $^ -o $@

$(BUILD)/fuzz/fuzz_lumenfs: $(ROOT)/tests/fuzz/fuzz_lumenfs.c $(liblumenfs_SRCS)
	@mkdir -p $(dir $@)
	@echo "  FUZZ    $(notdir $@)"
	@$(CC) $(FUZZ_FLAGS) $(SHARED_INC) $^ -o $@

check-fuzz: $(FUZZ_BINS)
	@set -e; for f in $(FUZZ_BINS); do \
	    mkdir -p $(BUILD)/fuzz/corpus/$$(basename $$f); \
	    $$f -max_total_time=$(FUZZ_SECONDS) -max_len=4096 -timeout=5 -rss_limit_mb=1024 \
	        -artifact_prefix=$(BUILD)/fuzz/ $(BUILD)/fuzz/corpus/$$(basename $$f) >$(BUILD)/fuzz/$$(basename $$f).log 2>&1 \
	        || { echo "[TEST] fuzz.$$(basename $$f) FAIL (see $(BUILD)/fuzz/$$(basename $$f).log)"; tail -30 $(BUILD)/fuzz/$$(basename $$f).log; exit 1; }; \
	    echo "[TEST] fuzz.$$(basename $$f) PASS ($$(grep -o 'Done [0-9]* runs' $(BUILD)/fuzz/$$(basename $$f).log | head -1))"; \
	done
