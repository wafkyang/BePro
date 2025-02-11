
CXX = g++
CLANGXX=clang++
CXX_FLAG = -pthread -std=c++17 -mcx16 -Wno-invalid-offsetof -latomic -lcrypto -lz -I../
OPT_FLAG = -O2

FinesseSplitSRC = ./finesse_split.cpp

tag=_test

main:
	$(CXX) $(FinesseSplitSRC) -o ./finesse$(tag) $(CXX_FLAG) $(OPT_FLAG) $(MALLOC_FLAG)

finesse_split:
	$(CXX) $(FinesseSplitSRC) -o ./finesse_split$(tag) $(CXX_FLAG) $(OPT_FLAG) $(MALLOC_FLAG)

clean:
	rm -rf finesse_split${tag}
