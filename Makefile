CC ?= cc
CXX ?= c++

OPT_FLAGS ?= -O2
COMMON_DEFINES := -D_FILE_OFFSET_BITS=64
WARN_CXXFLAGS := -Wall -Wextra -Wpedantic

CFLAGS_CORE := $(OPT_FLAGS) $(COMMON_DEFINES) -std=c11 -I.
CFLAGS_VENDOR := $(OPT_FLAGS) $(COMMON_DEFINES) -I.
CXXFLAGS := $(OPT_FLAGS) $(COMMON_DEFINES) -std=c++17 -pthread $(WARN_CXXFLAGS) -I.
LDFLAGS := -pthread

BUILD_DIR := build
SAN_DIR := build/san
UBSAN_DIR := build/ubsan
SAN_FLAGS ?= -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer
UBSAN_FLAGS := -O1 -g -fsanitize=undefined -fno-sanitize-recover=all -fno-omit-frame-pointer

VENDOR_OBJS := $(BUILD_DIR)/lz4.o $(BUILD_DIR)/xdelta3.o $(BUILD_DIR)/fastcdc_core.o
SAN_VENDOR_OBJS := $(SAN_DIR)/lz4.o $(SAN_DIR)/xdelta3.o $(SAN_DIR)/fastcdc_core.o
UBSAN_VENDOR_OBJS := $(UBSAN_DIR)/lz4.o $(UBSAN_DIR)/xdelta3.o $(UBSAN_DIR)/fastcdc_core.o

.PHONY: all bepro bestfit fastcdc test sanitize ubsan clean

all: bepro bestfit fastcdc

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

$(BUILD_DIR)/xdelta3.o: util/xdelta3/xdelta3.c util/xdelta3/xdelta3.h | $(BUILD_DIR)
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

test: $(BUILD_DIR)/test_bepro $(BUILD_DIR)/bepro $(BUILD_DIR)/bestfit $(BUILD_DIR)/fastcdc64
	./$(BUILD_DIR)/test_bepro $(BUILD_DIR)

$(SAN_DIR)/lz4.o: util/lz4.c util/lz4.h | $(SAN_DIR)
	$(CC) $(SAN_FLAGS) $(COMMON_DEFINES) -I. -c $< -o $@

$(SAN_DIR)/xdelta3.o: util/xdelta3/xdelta3.c util/xdelta3/xdelta3.h | $(SAN_DIR)
	$(CC) $(SAN_FLAGS) $(COMMON_DEFINES) -I. -c $< -o $@

$(SAN_DIR)/fastcdc_core.o: fastcdc-c/fastcdc_core.c fastcdc-c/fastcdc.h | $(SAN_DIR)
	$(CC) $(SAN_FLAGS) $(COMMON_DEFINES) -std=c11 -Wall -Wextra -I. -c $< -o $@

$(SAN_DIR)/bepro: bePro/main.cpp bePro/bepro_index.h bePro/pipeline.h util/tools.h util/gear_ranbd.h $(SAN_VENDOR_OBJS) | $(SAN_DIR)
	$(CXX) $(SAN_FLAGS) $(COMMON_DEFINES) -std=c++17 -pthread $(WARN_CXXFLAGS) -I. $< $(SAN_VENDOR_OBJS) -o $@ $(LDFLAGS)

$(SAN_DIR)/bestfit: bePro/best_fit.cpp bePro/best_fit.h bePro/pipeline.h util/tools.h $(SAN_VENDOR_OBJS) | $(SAN_DIR)
	$(CXX) $(SAN_FLAGS) $(COMMON_DEFINES) -std=c++17 -pthread $(WARN_CXXFLAGS) -I. $< $(SAN_VENDOR_OBJS) -o $@ $(LDFLAGS)

$(SAN_DIR)/fastcdc64: fastcdc-c/fastcdc.c $(SAN_DIR)/fastcdc_core.o fastcdc-c/fastcdc.h | $(SAN_DIR)
	$(CC) $(SAN_FLAGS) $(COMMON_DEFINES) -std=c11 -Wall -Wextra -I. $< $(SAN_DIR)/fastcdc_core.o -o $@

$(SAN_DIR)/test_bepro: tests/test_bepro.cpp bePro/bepro_index.h bePro/pipeline.h bePro/best_fit.h util/tools.h $(SAN_VENDOR_OBJS) | $(SAN_DIR)
	$(CXX) $(SAN_FLAGS) $(COMMON_DEFINES) -std=c++17 -pthread $(WARN_CXXFLAGS) -I. $< $(SAN_VENDOR_OBJS) -o $@ $(LDFLAGS)

sanitize: $(SAN_DIR)/test_bepro $(SAN_DIR)/bepro $(SAN_DIR)/bestfit $(SAN_DIR)/fastcdc64
	./$(SAN_DIR)/test_bepro $(SAN_DIR)

$(UBSAN_DIR)/lz4.o: util/lz4.c util/lz4.h | $(UBSAN_DIR)
	$(CC) -O1 -g $(COMMON_DEFINES) -I. -c $< -o $@

$(UBSAN_DIR)/xdelta3.o: util/xdelta3/xdelta3.c util/xdelta3/xdelta3.h | $(UBSAN_DIR)
	$(CC) -O1 -g $(COMMON_DEFINES) -I. -c $< -o $@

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

ubsan: $(UBSAN_DIR)/test_bepro $(UBSAN_DIR)/bepro $(UBSAN_DIR)/bestfit $(UBSAN_DIR)/fastcdc64
	./$(UBSAN_DIR)/test_bepro $(UBSAN_DIR)

clean:
	rm -rf $(BUILD_DIR)
	$(MAKE) -C bePro clean
	$(MAKE) -C fastcdc-c clean
