#include <tuple>
#include <limits>
#include <map>
#include <vector>
#include <algorithm>
#include <functional>
#include <random>
#include <sys/time.h>
#include <array>
#include "util/xxhash.h"

#include "util/gear_ranbd.h"
#ifndef BLOCK_SIZE
	#define BLOCK_SIZE (8 * 1024)
#endif

// #define ROLLING_HASH
// Palantir
using namespace std;

class Palantir {
	private:
	std::mt19937 gen1, gen2;
	std::uniform_int_distribution<uint32_t> full_uint32_t;

	int W;
	int SF_NUM, FEATURE_NUM;
	uint32_t mask = 0x2ac6;	// 0x2a6(32): 0010 1010 0110;  0x2ac6(128):0010 1010 0110 1100; 0x2a6c5(512):0010 1010 0110 1100 0101

	uint32_t* TRANSPOSE_M;
	uint32_t* TRANSPOSE_A;

	const uint32_t A = 37, MOD = 1000000007;
	uint64_t Apower = 1;
	uint64_t Twopower = 1ULL << 32;

	uint32_t* feature;
	uint64_t* Tier1_SF;
	uint64_t* Tier2_SF;
	uint64_t* Tier3_SF;

	std::map<uint64_t, std::vector<int>>* Tier1_sfTable;
	std::map<uint64_t, std::vector<int>>* Tier2_sfTable;
	std::map<uint64_t, std::vector<int>>* Tier3_sfTable;

	void calFeatures(unsigned char* ptr, int blcok_size);
    uint32_t GearHash(const unsigned char* data, uint32_t len, uint32_t &hash);
	void calSuperFeatures();

	public:
    uint64_t produce_time = 0, index_time = 0, insert_time = 0, calSF_time = 0;
	uint64_t memoryOverhead = 0;
	Palantir(int _W, int _SF_NUM, int _FEATURE_NUM) {
		gen1 = std::mt19937(922);
		gen2 = std::mt19937(314159);
		full_uint32_t = std::uniform_int_distribution<uint32_t>(std::numeric_limits<uint32_t>::min(), std::numeric_limits<uint32_t>::max());

		W = _W;
		SF_NUM = _SF_NUM;
		FEATURE_NUM = _FEATURE_NUM;

		feature = new uint32_t[FEATURE_NUM];
		Tier1_SF = new uint64_t[3];	// Tier(4,3,12)
		Tier2_SF = new uint64_t[4];	// Tier(3,4,12)
		Tier3_SF = new uint64_t[6];	// Tier(2,6,12)

		Tier1_sfTable = new std::map<uint64_t, std::vector<int>>[3];	// Tier(4,3,12)
		Tier2_sfTable = new std::map<uint64_t, std::vector<int>>[4];	// Tier(3,4,12)
		Tier3_sfTable = new std::map<uint64_t, std::vector<int>>[6];	// Tier(2,6,12)
		TRANSPOSE_M = new uint32_t[FEATURE_NUM];
		TRANSPOSE_A = new uint32_t[FEATURE_NUM];

		for (int i = 0; i < FEATURE_NUM; ++i) {
			TRANSPOSE_M[i] = ((full_uint32_t(gen1) >> 1) << 1) + 1;
			TRANSPOSE_A[i] = full_uint32_t(gen1);
		}
		for (int i = 0; i < W - 1; ++i) {
			Apower *= A;
			Apower %= MOD;
		}
	}
	~Palantir() {
		delete[] TRANSPOSE_M;
		delete[] TRANSPOSE_A;
		delete[] feature;
		delete[] Tier1_SF;
		delete[] Tier2_SF;
		delete[] Tier3_SF;
		delete[] Tier1_sfTable;
		delete[] Tier2_sfTable;
		delete[] Tier3_sfTable;
	}
	int request(unsigned char* ptr, int blcok_size, int &ret_tag);
	void insert(int label);
	void calMemory();
	uint64_t getFeatureTime(){ return produce_time + calSF_time;};
	uint64_t getIndexingTime(){ return index_time + insert_time;};
	uint64_t getMemoryOverhead()	{return memoryOverhead;}
};

// Gear rolling hash
uint32_t Palantir::GearHash(const unsigned char* data, uint32_t len, uint32_t &hash) {
    // uint32_t hash_l = 0;
    for (uint32_t i = 0; i < len; ++i) {
        // hash_l = hash_l * 33 + data[i]; 
        hash = (hash << 1) + G[data[i]];    // Ddelta
        // hash_l += G[data[i]];
        // hash_l <<= 1;
    }
    return hash;
}

// Palantir feature generation
void Palantir::calFeatures(unsigned char* ptr, int block_size){
    for (int i = 0; i < FEATURE_NUM; ++i) {
		feature[i] = UINT32_MAX;
	}
    // Characterizing
    vector<uint32_t> rolling_hashes;

    // for (uint32_t i = 0; i <= block_size - W; ++i) {
	// uint32_t hash = 0;
    //     uint32_t rolling_hash = GearHash(ptr + i, W, hash);
	// 	// Sampling
	// 	if ((rolling_hash & mask) == 0){
	//         rolling_hashes.push_back(rolling_hash);
	// 	}
    // }

	uint32_t hash = 0;
	for (uint32_t i = 0; i < block_size; ++i) {
		hash = (hash >> 1) + G[ptr[i]]; 
		// Sampling
		if ((hash & mask) == 0){
	        rolling_hashes.push_back(hash);
		}
    }

    // Selecting
    int hashes_size = rolling_hashes.size();
    for (uint32_t i = 0; i < FEATURE_NUM; ++i) {
		for (uint32_t j = 0; j < hashes_size; j++) {

			uint32_t temp = ((uint64_t) TRANSPOSE_M[i] * (uint64_t) rolling_hashes[j] + (uint64_t) TRANSPOSE_A[i]) % Twopower;
			if (feature[i] >= temp) {
				feature[i] = temp;
			}
		}
    }
}

void Palantir::calSuperFeatures(){
	for (int i = 0; i < 3; ++i) Tier1_SF[i] = 0;
	for (int i = 0; i < 4; ++i) Tier2_SF[i] = 0;
	for (int i = 0; i < 6; ++i) Tier3_SF[i] = 0;

	for (int i = 0; i < 3; ++i) {	// Tier(4,3,12)
		uint64_t temp[4];
		for (int j = 0; j < 4; ++j) {
			temp[j] = feature[j * 3 + i];
		}
		Tier1_SF[i] = XXH64(temp, sizeof(uint64_t) * 4, 0);
	}
	for (int i = 0; i < 4; ++i) {	// Tier(3,4,12)
		uint64_t temp[3];
		for (int j = 0; j < 3; ++j) {
			temp[j] = feature[j * 4 + i];
		}
		Tier2_SF[i] = XXH64(temp, sizeof(uint64_t) * 3, 0);
	}
	for (int i = 0; i < 6; ++i) {	// Tier(2,6,12)
		uint64_t temp[2];
		for (int j = 0; j < 2; ++j) {
			temp[j] = feature[j * 6 + i];
		}
		Tier3_SF[i] = XXH64(temp, sizeof(uint64_t) * 2, 0);
	}
}

int Palantir::request(unsigned char* ptr, int block_size, int &ret_tag) {
	struct timeval start_time, end_time;
	gettimeofday(&start_time, NULL);

	calFeatures(ptr, block_size);

	gettimeofday(&end_time, NULL);
	produce_time += (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);	
	gettimeofday(&start_time, NULL);

	calSuperFeatures();

	gettimeofday(&end_time, NULL);
	calSF_time += (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);
	gettimeofday(&start_time, NULL);

	// uint32_t r = full_uint32_t(gen2) % SF_NUM;
	// std::vector<std::vector<int>> results;
	for (int i = 0; i < 3; ++i) {	// Tier(4,3,12)
		// int index = (r + i) % SF_NUM;
		int index = i;
		if (Tier1_sfTable[index].count(Tier1_SF[index])) {
			ret_tag = 1;
			gettimeofday(&end_time, NULL);
			index_time += (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);
			return Tier1_sfTable[index][Tier1_SF[index]].back();
		}
	}
	
	for (int i = 0; i < 4; ++i) {	// Tier(3,4,12)
		// int index = (r + i) % SF_NUM;
		int index = i;
		if (Tier2_sfTable[index].count(Tier2_SF[index])) {
			ret_tag = 2;
			gettimeofday(&end_time, NULL);
			index_time += (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);
			return Tier2_sfTable[index][Tier2_SF[index]].back();
		}
	}
	for (int i = 0; i < 6; ++i) {	// Tier(2,6,12)
		// int index = (r + i) % SF_NUM;
		int index = i;
		if (Tier3_sfTable[index].count(Tier3_SF[index])) {
			ret_tag = 3;
			gettimeofday(&end_time, NULL);
			index_time += (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);
			return Tier3_sfTable[index][Tier3_SF[index]].back();
		}
	}
	gettimeofday(&end_time, NULL);
	index_time += (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);
	return -1;
}

// insert "prev calculated" sf: label
void Palantir::insert(int label) {
	struct timeval start_time, end_time;
	gettimeofday(&start_time, NULL);
	for (int i = 0; i < 3; ++i) {	// Tier(4,3,12)
		Tier1_sfTable[i][Tier1_SF[i]].push_back(label);
	}
	for (int i = 0; i < 4; ++i) {	// Tier(3,4,12)
		Tier2_sfTable[i][Tier2_SF[i]].push_back(label);
	}
	for (int i = 0; i < 6; ++i) {	// Tier(2,6,12)
		Tier3_sfTable[i][Tier3_SF[i]].push_back(label);
	}
	gettimeofday(&end_time, NULL);
	long long temp = (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);
	insert_time += temp;
}

void Palantir::calMemory() {
	for (int i = 0; i < 3; i++) {	// Tier(4,3,12)
		for (auto it = Tier1_sfTable[i].begin(); it != Tier1_sfTable[i].end(); it++) {
			memoryOverhead += sizeof(uint64_t) + sizeof(int) * it->second.size();
		}
	}
	for (int i = 0; i < 4; i++) {	// Tier(3,4,12)
		for (auto it = Tier2_sfTable[i].begin(); it != Tier2_sfTable[i].end(); it++) {
			memoryOverhead += sizeof(uint64_t) + sizeof(int) * it->second.size();
		}
	}
	for (int i = 0; i < 6; i++) {	// Tier(2,6,12)
		for (auto it = Tier3_sfTable[i].begin(); it != Tier3_sfTable[i].end(); it++) {
			memoryOverhead += sizeof(uint64_t) + sizeof(int) * it->second.size();
		}
	}
	int memory_MB = memoryOverhead / (1024 * 1024);
	int memory_KB = (memoryOverhead % (1024 * 1024)) / 1024;
	int memory_B = memoryOverhead % 1024;
	cout << "Memory Overhead : " << memory_MB << "MB " << memory_KB << "KB "<< memory_B << "B" << endl;
	// cout << "Calculate FingerPrint Time : " << produce_time  << " us"<< endl;
	// cout << "Search Reference Block Time : " << index_time << " us" << endl;
	// cout << "Insert Time : " << insert_time << " us" << endl;

	cout << "Calculate FingerPrint Time : " << produce_time / 1000000  << "s " 
											<< produce_time % 1000000 / 1000 << "ms " 
											<< produce_time % 1000 << "us" << endl;
	cout << "Calculate SuperFeature Time : " << calSF_time / 1000000  << "s " 
											<< calSF_time % 1000000 / 1000 << "ms " 
											<< calSF_time % 1000 << "us" << endl;
	cout << "Search Reference Block Time : " << index_time / 1000000  << "s " 
											<< index_time % 1000000 / 1000 << "ms " 
											<< index_time % 1000 << "us" << endl;
	cout << "Insert Time : " 				<< insert_time / 1000000  << "s " 
											<< insert_time % 1000000 / 1000 << "ms " 
											<< insert_time % 1000 << "us" << endl;
}

