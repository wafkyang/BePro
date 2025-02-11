
CXX = g++
CLANGXX=clang++
CXX_FLAG = -pthread -std=c++17 -mcx16 -Wno-invalid-offsetof -latomic -lcrypto -lz -lzd -ledelta -I../
OPT_FLAG = -O2

tag=_test

OdessSplitSRC = ./odess_split.cpp

main:
	$(CXX) $(OdessSplitSRC) -o ./odess${tag} $(CXX_FLAG) $(OPT_FLAG) $(MALLOC_FLAG)

odess_split:
	$(CXX) $(OdessSplitSRC) -o ./odess_split${tag} $(CXX_FLAG) $(OPT_FLAG) $(MALLOC_FLAG)

clean:
	rm -rf v${tag}


	
