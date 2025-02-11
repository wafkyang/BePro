
CXX = g++
CLANGCXX=clang++
CXX_FLAG = -pthread -std=c++17 -mcx16 -Wno-invalid-offsetof -latomic -lcrypto -lz -I../
#  -D_FILE_OFFSET_BITS=64
OPT_FLAG = -O2

MLSH_SPLIT = ./multiLsh_split.cpp
MLSHNOBF = ./multiLshNoBF.cpp
MLSHNOILB = ./multiLshNoILB.cpp
MLSHNOIM=./multiLshNoIM.cpp

BEST_FIT = ./best-fit.cpp

tag = _test

main:
	$(CXX) $(MLSH_SPLIT) -o ./mlsh_split$(tag) $(CXX_FLAG) $(OPT_FLAG) $(MALLOC_FLAG)
	$(CXX) $(MLSHNOBF) -o ./mlshNoBF$(tag) $(CXX_FLAG) $(OPT_FLAG) $(MALLOC_FLAG)
	$(CXX) $(MLSHNOILB) -o ./mlshNoILB$(tag) $(CXX_FLAG) $(OPT_FLAG) $(MALLOC_FLAG)
	$(CXX) $(MLSHNOIM) -o ./mlshNoIM$(tag) $(CXX_FLAG) $(OPT_FLAG) $(MALLOC_FLAG)
	$(CXX) $(BEST_FIT) -o ./bestfit$(tag) $(CXX_FLAG) $(OPT_FLAG) $(MALLOC_FLAG)

mlsh_split:
	$(CXX) $(MLSH_SPLIT) -o ./mlsh_split$(tag) $(CXX_FLAG) $(OPT_FLAG) $(MALLOC_FLAG)

mlshNoBF:
	$(CXX) $(MLSHNOBF) -o ./mlshNoBF$(tag) $(CXX_FLAG) $(OPT_FLAG) $(MALLOC_FLAG)

mlshNoILB:
	$(CXX) $(MLSHNOILB) -o ./mlshNoILB$(tag) $(CXX_FLAG) $(OPT_FLAG) $(MALLOC_FLAG)

mlshNoIM:
	$(CXX) $(MLSHNOIM) -o ./mlshNoIM$(tag) $(CXX_FLAG) $(OPT_FLAG) $(MALLOC_FLAG)

bestfit:
	$(CXX) $(BEST_FIT) -o ./bestfit$(tag) $(CXX_FLAG) $(OPT_FLAG) $(MALLOC_FLAG)


clean:
	rm -rf mlsh_split$(tag)
	rm -rf mlshNoBF$(tag)
	rm -rf mlshNoILB$(tag)
	rm -rf mlshNoIM$(tag)
	rm -rf bestfit$(tag)

	
