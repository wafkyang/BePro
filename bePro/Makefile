CC ?= cc
CXX ?= c++

OPT_FLAGS ?= -O2
COMMON_DEFINES := -D_FILE_OFFSET_BITS=64
CXXFLAGS := $(OPT_FLAGS) $(COMMON_DEFINES) -std=c++17 -pthread -Wall -Wextra -Wpedantic -I..
CFLAGS_CORE := $(OPT_FLAGS) $(COMMON_DEFINES) -std=c11 -Wall -Wextra -I..
CFLAGS_VENDOR := $(OPT_FLAGS) $(COMMON_DEFINES) -I..
LDFLAGS := -pthread

OBJ_DIR := .obj
VENDOR_OBJS := $(OBJ_DIR)/lz4.o $(OBJ_DIR)/xdelta3.o $(OBJ_DIR)/fastcdc_core.o

.PHONY: all main bepro bestfit clean

all: main
main: bepro bestfit

$(OBJ_DIR):
	@mkdir -p $(OBJ_DIR)

$(OBJ_DIR)/lz4.o: ../util/lz4.c ../util/lz4.h | $(OBJ_DIR)
	$(CC) $(CFLAGS_VENDOR) -c $< -o $@

$(OBJ_DIR)/xdelta3.o: ../util/xdelta3/xdelta3.c ../util/xdelta3/xdelta3.h | $(OBJ_DIR)
	$(CC) $(CFLAGS_VENDOR) -c $< -o $@

$(OBJ_DIR)/fastcdc_core.o: ../fastcdc-c/fastcdc_core.c ../fastcdc-c/fastcdc.h | $(OBJ_DIR)
	$(CC) $(CFLAGS_CORE) -c $< -o $@

bepro: main.cpp bepro_index.h pipeline.h ../util/tools.h ../util/gear_ranbd.h $(VENDOR_OBJS)
	$(CXX) $(CXXFLAGS) $< $(VENDOR_OBJS) -o $@ $(LDFLAGS)

bestfit: best_fit.cpp best_fit.h pipeline.h ../util/tools.h $(VENDOR_OBJS)
	$(CXX) $(CXXFLAGS) $< $(VENDOR_OBJS) -o $@ $(LDFLAGS)

clean:
	rm -rf $(OBJ_DIR) bepro bestfit
