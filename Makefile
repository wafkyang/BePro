CC ?= cc
CXX ?= c++

OPT_FLAGS ?= -O2
COMMON_DEFINES := -D_FILE_OFFSET_BITS=64
WARN_CXXFLAGS := -Wall -Wextra -Wpedantic

CFLAGS_CORE := $(OPT_FLAGS) $(COMMON_DEFINES) -std=c11 -I.
CFLAGS_VENDOR := $(CFLAGS_CORE) -Wall -Wextra
CXXFLAGS := $(OPT_FLAGS) $(COMMON_DEFINES) -std=c++17 -pthread $(WARN_CXXFLAGS) -I.
LDFLAGS := -pthread
ifeq ($(shell $(CXX) --version 2>/dev/null | grep -qiE 'g\+\+|gcc' && $(CXX) -dumpversion 2>/dev/null | awk -F. '{print ($$1 == 8) ? 1 : 0}'),1)
LDFLAGS += -lstdc++fs
endif

BUILD_DIR := build
SAN_DIR := build/san
UBSAN_DIR := build/ubsan
SAN_FLAGS ?= -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
UBSAN_FLAGS := -O1 -g -fsanitize=undefined -fno-sanitize-recover=all -fno-omit-frame-pointer

VENDOR_OBJS := $(BUILD_DIR)/lz4.o $(BUILD_DIR)/xdelta3.o $(BUILD_DIR)/fastcdc_core.o
SAN_VENDOR_OBJS := $(SAN_DIR)/lz4.o $(SAN_DIR)/xdelta3.o $(SAN_DIR)/fastcdc_core.o
UBSAN_VENDOR_OBJS := $(UBSAN_DIR)/lz4.o $(UBSAN_DIR)/xdelta3.o $(UBSAN_DIR)/fastcdc_core.o

.PHONY: all bepro bestfit fastcdc test sanitize ubsan clean

all: bepro bestfit fastcdc journal bench_suite

bepro: $(BUILD_DIR)/bepro
bestfit: $(BUILD_DIR)/bestfit
fastcdc: $(BUILD_DIR)/fastcdc64

$(BUILD_DIR):
	@mkdir -p $(BUILD_DIR)

$(SAN_DIR):
	@mkdir -p $(SAN_DIR)

$(UBSAN_DIR):
	@mkdir -p $(UBSAN_DIR)

$(BUILD_DIR)/lz4.o: util/lz4.c util/lz4.h | $(BUILD_DIR)
	$(CC) $(CFLAGS_VENDOR) -c $< -o $@

$(BUILD_DIR)/xdelta3.o: util/xdelta3/xdelta3.c $(wildcard util/xdelta3/*.h) | $(BUILD_DIR)
	$(CC) $(CFLAGS_VENDOR) -c $< -o $@

$(BUILD_DIR)/fastcdc_core.o: fastcdc-c/fastcdc_core.c fastcdc-c/fastcdc.h | $(BUILD_DIR)
	$(CC) $(CFLAGS_CORE) -Wall -Wextra -c $< -o $@

$(BUILD_DIR)/bepro: bePro/main.cpp bePro/bepro_index.h bePro/pipeline.h util/tools.h util/gear_ranbd.h $(VENDOR_OBJS) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $< $(VENDOR_OBJS) -o $@ $(LDFLAGS)

$(BUILD_DIR)/bestfit: bePro/best_fit.cpp bePro/best_fit.h bePro/pipeline.h util/tools.h $(VENDOR_OBJS) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $< $(VENDOR_OBJS) -o $@ $(LDFLAGS)

$(BUILD_DIR)/fastcdc64: fastcdc-c/fastcdc.c $(BUILD_DIR)/fastcdc_core.o fastcdc-c/fastcdc.h | $(BUILD_DIR)
	$(CC) $(CFLAGS_CORE) -Wall -Wextra $< $(BUILD_DIR)/fastcdc_core.o -o $@

$(BUILD_DIR)/test_bepro: tests/test_bepro.cpp bePro/bepro_index.h bePro/pipeline.h bePro/best_fit.h util/tools.h $(VENDOR_OBJS) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $< $(VENDOR_OBJS) -o $@ $(LDFLAGS)

test: $(BUILD_DIR)/bepro_journal $(BUILD_DIR)/test_journal $(BUILD_DIR)/test_bepro $(BUILD_DIR)/bepro $(BUILD_DIR)/bestfit $(BUILD_DIR)/fastcdc64
	./$(BUILD_DIR)/test_bepro $(BUILD_DIR)
	./$(BUILD_DIR)/test_journal $(BUILD_DIR)
	./tests/test_journal_cli.sh $(BUILD_DIR)

# Avoid recursive malloc in Apple's ASan startup on the affected toolchain.
ifeq ($(shell uname -s -m),Darwin arm64)
ifeq ($(shell uname -r | cut -d. -f1),27)
ifneq ($(findstring Apple clang version 17.,$(shell $(CC) --version)),)
SAN_BOOT := $(SAN_DIR)/asan_darwin.dylib
SAN_LINK := -Wl,-needed_library,$(SAN_BOOT)
$(SAN_BOOT): tests/asan_darwin.c | $(SAN_DIR)
	$(CC) -dynamiclib -std=c11 -fblocks -Wall -Wextra -Wpedantic -Wl,-install_name,@loader_path/asan_darwin.dylib $< -o $@
endif
endif
endif

$(SAN_DIR)/lz4.o: util/lz4.c util/lz4.h | $(SAN_DIR)
	$(CC) $(SAN_FLAGS) $(COMMON_DEFINES) -std=c11 -Wall -Wextra -I. -c $< -o $@

$(SAN_DIR)/xdelta3.o: util/xdelta3/xdelta3.c $(wildcard util/xdelta3/*.h) | $(SAN_DIR)
	$(CC) $(SAN_FLAGS) $(COMMON_DEFINES) -std=c11 -Wall -Wextra -I. -c $< -o $@

$(SAN_DIR)/fastcdc_core.o: fastcdc-c/fastcdc_core.c fastcdc-c/fastcdc.h | $(SAN_DIR)
	$(CC) $(SAN_FLAGS) $(COMMON_DEFINES) -std=c11 -Wall -Wextra -I. -c $< -o $@

$(SAN_DIR)/bepro: bePro/main.cpp bePro/bepro_index.h bePro/pipeline.h util/tools.h util/gear_ranbd.h $(SAN_VENDOR_OBJS) | $(SAN_DIR)
	$(CXX) $(SAN_FLAGS) $(COMMON_DEFINES) -std=c++17 -pthread $(WARN_CXXFLAGS) -I. $< $(SAN_VENDOR_OBJS) -o $@ $(LDFLAGS) $(SAN_LINK)

$(SAN_DIR)/bestfit: bePro/best_fit.cpp bePro/best_fit.h bePro/pipeline.h util/tools.h $(SAN_VENDOR_OBJS) | $(SAN_DIR)
	$(CXX) $(SAN_FLAGS) $(COMMON_DEFINES) -std=c++17 -pthread $(WARN_CXXFLAGS) -I. $< $(SAN_VENDOR_OBJS) -o $@ $(LDFLAGS) $(SAN_LINK)

$(SAN_DIR)/fastcdc64: fastcdc-c/fastcdc.c $(SAN_DIR)/fastcdc_core.o fastcdc-c/fastcdc.h | $(SAN_DIR)
	$(CC) $(SAN_FLAGS) $(COMMON_DEFINES) -std=c11 -Wall -Wextra -I. $< $(SAN_DIR)/fastcdc_core.o -o $@ $(SAN_LINK)

$(SAN_DIR)/test_bepro: tests/test_bepro.cpp bePro/bepro_index.h bePro/pipeline.h bePro/best_fit.h util/tools.h $(SAN_VENDOR_OBJS) | $(SAN_DIR)
	$(CXX) $(SAN_FLAGS) $(COMMON_DEFINES) -std=c++17 -pthread $(WARN_CXXFLAGS) -I. $< $(SAN_VENDOR_OBJS) -o $@ $(LDFLAGS) $(SAN_LINK)

sanitize: $(SAN_DIR)/bepro_journal $(SAN_DIR)/test_journal $(SAN_DIR)/test_bepro $(SAN_DIR)/bepro $(SAN_DIR)/bestfit $(SAN_DIR)/fastcdc64
	./$(SAN_DIR)/test_bepro $(SAN_DIR)
	./$(SAN_DIR)/test_journal $(SAN_DIR)
	./tests/test_journal_cli.sh $(SAN_DIR)

$(UBSAN_DIR)/lz4.o: util/lz4.c util/lz4.h | $(UBSAN_DIR)
	$(CC) $(UBSAN_FLAGS) $(COMMON_DEFINES) -std=c11 -Wall -Wextra -I. -c $< -o $@

$(UBSAN_DIR)/xdelta3.o: util/xdelta3/xdelta3.c $(wildcard util/xdelta3/*.h) | $(UBSAN_DIR)
	$(CC) $(UBSAN_FLAGS) $(COMMON_DEFINES) -std=c11 -Wall -Wextra -I. -c $< -o $@

$(UBSAN_DIR)/fastcdc_core.o: fastcdc-c/fastcdc_core.c fastcdc-c/fastcdc.h | $(UBSAN_DIR)
	$(CC) $(UBSAN_FLAGS) $(COMMON_DEFINES) -std=c11 -Wall -Wextra -I. -c $< -o $@

$(UBSAN_DIR)/bepro: bePro/main.cpp bePro/bepro_index.h bePro/pipeline.h util/tools.h util/gear_ranbd.h $(UBSAN_VENDOR_OBJS) | $(UBSAN_DIR)
	$(CXX) $(UBSAN_FLAGS) $(COMMON_DEFINES) -std=c++17 -pthread $(WARN_CXXFLAGS) -I. $< $(UBSAN_VENDOR_OBJS) -o $@ $(LDFLAGS)

$(UBSAN_DIR)/bestfit: bePro/best_fit.cpp bePro/best_fit.h bePro/pipeline.h util/tools.h $(UBSAN_VENDOR_OBJS) | $(UBSAN_DIR)
	$(CXX) $(UBSAN_FLAGS) $(COMMON_DEFINES) -std=c++17 -pthread $(WARN_CXXFLAGS) -I. $< $(UBSAN_VENDOR_OBJS) -o $@ $(LDFLAGS)

$(UBSAN_DIR)/fastcdc64: fastcdc-c/fastcdc.c $(UBSAN_DIR)/fastcdc_core.o fastcdc-c/fastcdc.h | $(UBSAN_DIR)
	$(CC) $(UBSAN_FLAGS) $(COMMON_DEFINES) -std=c11 -Wall -Wextra -I. $< $(UBSAN_DIR)/fastcdc_core.o -o $@

$(UBSAN_DIR)/test_bepro: tests/test_bepro.cpp bePro/bepro_index.h bePro/pipeline.h bePro/best_fit.h util/tools.h $(UBSAN_VENDOR_OBJS) | $(UBSAN_DIR)
	$(CXX) $(UBSAN_FLAGS) $(COMMON_DEFINES) -std=c++17 -pthread $(WARN_CXXFLAGS) -I. $< $(UBSAN_VENDOR_OBJS) -o $@ $(LDFLAGS)

ubsan: $(UBSAN_DIR)/bepro_journal $(UBSAN_DIR)/test_journal $(UBSAN_DIR)/test_bepro $(UBSAN_DIR)/bepro $(UBSAN_DIR)/bestfit $(UBSAN_DIR)/fastcdc64
	./$(UBSAN_DIR)/test_bepro $(UBSAN_DIR)
	./$(UBSAN_DIR)/test_journal $(UBSAN_DIR)
	./tests/test_journal_cli.sh $(UBSAN_DIR)

clean:
	rm -rf $(BUILD_DIR)
	$(MAKE) -C bePro clean
	$(MAKE) -C fastcdc-c clean

JOURNAL_HEADERS := $(wildcard bePro/journal*.h) bePro/bepro_journal.h bePro/baselines.h \
                   util/gear_ranbd.h util/xxhash.h util/lz4.h util/xdelta3/xdelta3.h fastcdc-c/fastcdc.h
JOURNAL_TESTS := tests/test_journal.cpp tests/journal_index_tests.h tests/journal_baseline_tests.h bePro/bepro_index.h bePro/best_fit.h
.PHONY: journal bench_suite microbench
journal: $(BUILD_DIR)/bepro_journal
bench_suite: $(BUILD_DIR)/bench_suite
microbench: bench_suite $(BUILD_DIR)/journal_workloads
	./scripts/run_journal_microbench.sh

$(BUILD_DIR)/bench_suite: scripts/bench_suite.sh $(BUILD_DIR)/bepro_journal | $(BUILD_DIR)
	cp $< $@
	chmod +x $@

$(BUILD_DIR)/audit_selected: scripts/audit_selected.cpp $(JOURNAL_HEADERS) $(VENDOR_OBJS) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $< $(VENDOR_OBJS) -o $@ $(LDFLAGS)

$(BUILD_DIR)/journal_workloads: scripts/journal_workloads.cpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $< -o $@ $(LDFLAGS)

define journal_rules
$(1)/bepro_journal: bePro/journal_main.cpp $$(JOURNAL_HEADERS) $(2) | $(1)
	$$(CXX) $$(CXXFLAGS) $(3) $$< $(2) -o $$@ $$(LDFLAGS)

$(1)/test_journal: $$(JOURNAL_TESTS) $$(JOURNAL_HEADERS) $(2) | $(1)
	$$(CXX) $$(CXXFLAGS) $(3) $$< $(2) -o $$@ $$(LDFLAGS)
endef
$(eval $(call journal_rules,$(BUILD_DIR),$(VENDOR_OBJS),))
$(eval $(call journal_rules,$(SAN_DIR),$(SAN_VENDOR_OBJS),$(SAN_FLAGS) $(SAN_LINK)))
$(eval $(call journal_rules,$(UBSAN_DIR),$(UBSAN_VENDOR_OBJS),$(UBSAN_FLAGS)))

$(addprefix $(SAN_DIR)/,bepro bestfit fastcdc64 test_bepro bepro_journal test_journal): $(SAN_BOOT)

.PHONY: algorithms check-algorithms
algorithms:
	./scripts/journal_algorithms.sh > docs/journal_v2_algorithms.tex
check-algorithms:
	./scripts/journal_algorithms.sh | cmp - docs/journal_v2_algorithms.tex
test: check-algorithms
