
CXX = g++
CLANGXX=clang++
CXX_FLAG = -pthread -std=c++17 -mcx16 -Wno-invalid-offsetof -latomic -lcrypto -lz -I../
OPT_FLAG = -O2

tag=_test

palantirSplitSRC = ./palantir_split.cpp

main:
	$(CXX) $(palantirSplitSRC) -o ./palantir${tag} $(CXX_FLAG) $(OPT_FLAG) $(MALLOC_FLAG)

palantir_split:
	$(CXX) $(palantirSplitSRC) -o ./palantir_split${tag} $(CXX_FLAG) $(OPT_FLAG) $(MALLOC_FLAG)

clean:
	rm -rf palantir_split${tag}


	
