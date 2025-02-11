
CXX = g++
CLANGCXX=clang++
CXX_FLAG = -pthread -std=c++17 -mcx16 -Wno-invalid-offsetof -latomic -lcrypto -lz -I../
OPT_FLAG = -O2


TransformSplitSRC = ./transform_split.cpp

tag=_test

main:
	$(CXX) $(TransformSplitSRC) -o ./transform$(tag) $(CXX_FLAG) $(OPT_FLAG) $(MALLOC_FLAG)

transform_split:
	$(CXX) $(TransformSplitSRC) -o ./transform_split$(tag) $(CXX_FLAG) $(OPT_FLAG) $(MALLOC_FLAG)

clean:
	rm -rf transform_split$(tag)
