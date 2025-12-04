#include <tuple>
#include <limits>
#include <map>
#include <unordered_map>
#include <vector>
#include <numeric>
// #include <execution>
#include <array>
#include <algorithm>
#include <functional>
#include <random>
#include <thread>
#include <atomic>
#include "util/gear_ranbd.h"
#include "util/xxhash.h"
#include <sys/time.h>
// #include "../util/cache_map.h"
#ifndef BLOCK_SIZE
	#define BLOCK_SIZE 8192
#endif
#define USE_SEARCH_SIZE 1
#define ADAPTIVE_SEARCH
// #define EARSE_TABLE

// SimDeltaNoIM
using namespace std;

class SimDeltaNoIM {
	private:
	std::mt19937 gen1, gen2;
	std::uniform_int_distribution<uint32_t> full_uint32_t;

	int W;
	int FEATURE_NUM;
	int rebuild_monitor1 = 100;
	int rebuild_monitor2 = 0;

	size_t* search_num_per_Table;

	uint32_t* TRANSPOSE_M;
	uint32_t* TRANSPOSE_A;

	const uint32_t A = 37, MOD = 1000000007;
	uint64_t Apower = 1;
	uint64_t Twopower = 1ULL << 32;
	uint32_t mask = 0x2ac6;	// 0x2a6(32): 0010 1010 0110;  0x2ac6(128):0010 1010 0110 1100; 0x2a6c5(512):0010 1010 0110 1100 0101

	uint32_t* feature;
    std::unordered_map<uint32_t, std::vector<int>>* featureTable;
	uint64_t produce_time = 0, index_time = 0, insert_time = 0;
	uint64_t memoryOverhead = 0;
    // std::unordered_map<uint32_t, LFUcacheList>* featureTableCache;

	void updateSearchSize(int size);
	
	public:
	uint64_t getFeatureTime()	{return produce_time;}
	uint64_t getIndexingTime()	{return (index_time + insert_time);}
	uint64_t getMemoryOverhead()	{return memoryOverhead;}
	uint64_t currentBlockId = 0;
	uint64_t eraseCnt = 0;      // Count of erase operations
	uint64_t insertCnt = 0;      // Count of insert operations
	SimDeltaNoIM(int _W, int _FEATURE_NUM, int _MONITOR) {
		gen1 = std::mt19937(922);
		gen2 = std::mt19937(314159);
		// reference.store(-1);
		full_uint32_t = std::uniform_int_distribution<uint32_t>(std::numeric_limits<uint32_t>::min(), std::numeric_limits<uint32_t>::max());
		insertCnt = 0;
		W = _W;
		FEATURE_NUM = _FEATURE_NUM;
		monitor = _MONITOR;

		TRANSPOSE_M = new uint32_t[FEATURE_NUM];
		TRANSPOSE_A = new uint32_t[FEATURE_NUM];

		feature = new uint32_t[FEATURE_NUM];
        featureTable = new std::unordered_map<uint32_t, std::vector<int>>[FEATURE_NUM];
		std::cout << "using search size, the init search size is: " << USE_SEARCH_SIZE << std::endl;
		search_num_per_Table = new size_t[FEATURE_NUM];
		updateSearchSize(USE_SEARCH_SIZE);
        // featureTableCache = new std::unordered_map<uint32_t, LFUCacheList<int, void>>[FEATURE_NUM];

		for (int i = 0; i < FEATURE_NUM; ++i) {
			TRANSPOSE_M[i] = ((full_uint32_t(gen1) >> 1) << 1) + 1;
			TRANSPOSE_A[i] = full_uint32_t(gen1);
		}
		for (int i = 0; i < W - 1; ++i) {
			Apower *= A;
			Apower %= MOD;
		}

	}
	~SimDeltaNoIM() {
		for (int i = 0; i < FEATURE_NUM; i++){
			cout << "SimDeltaNoIM search size of the " << i << "th table is: " << search_num_per_Table[i] << endl;
		}

		delete[] search_num_per_Table;
		std::cout << "SimDeltaNoIM erase count: " << eraseCnt << std::endl;

		delete[] TRANSPOSE_M;
		delete[] TRANSPOSE_A;
		delete[] feature;
        delete[] featureTable;

	}
	int request(unsigned char* ptr, int &tag, int block_size);
	int request_new(unsigned char* ptr, int &tag, int block_size);
	void calFeatures(unsigned char* ptr, int block_size);
	void calGearFeatures(unsigned char* ptr, int block_size);
	uint32_t GearHash(const unsigned char* data, uint32_t len, uint32_t &hash);
	void insert(int label);
	void calMemory();
	void calSigleTableSim(int i, bool& stop, std::unordered_map<int, std::atomic<int>>& mp);
	int calBlockSimilarity(uint32_t* firstBlockFeature, uint32_t* secondBlockFeature);

	std::unordered_map<uint32_t, std::vector<int>>* getFeatureTable(){
		return featureTable;
	}
	int monitor;

	// private:
	// std::atomic<int> reference;
};

int SimDeltaNoIM::calBlockSimilarity(uint32_t* firstBlockFeature, uint32_t* secondBlockFeature){
	int similarity = 0;
	for(int i = 0; i < FEATURE_NUM; i++){
		if (firstBlockFeature[i] == secondBlockFeature[i]){
			similarity++;
		}
	}
	return similarity;
}

// Gear rolling hash
uint32_t SimDeltaNoIM::GearHash(const unsigned char* data, uint32_t len, uint32_t &hash) {
    // uint32_t hash_l = hash;
    for (uint32_t i = 0; i < len; ++i) {
        hash = (hash << 1) + G[data[i]];    // Ddelta
    }
    return hash;
}

// Odess feature generation
void SimDeltaNoIM::calGearFeatures(unsigned char* ptr, int block_size){
    for (int i = 0; i < FEATURE_NUM; ++i) {
		feature[i] = UINT32_MAX;
	}
    // Characterizing
    vector<uint32_t> rolling_hashes;
    // for (uint32_t i = 0; i <= block_size - W; ++i) {
	// 	uint32_t hash = 0;
	// 	uint32_t rolling_hash = GearHash(ptr + i, W, hash);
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
	// return feature;
}

void SimDeltaNoIM::calFeatures(unsigned char* ptr, int block_size){
	for (int i = 0; i < FEATURE_NUM; ++i) feature[i] = 0;
	
	int64_t fp = 0;
	for (int m = 0; m < W; m++) {
		fp *= (uint64_t) A;
		fp += (uint64_t) (unsigned char) ptr[m];
		fp %= (uint64_t) MOD;
	}

	for (int m = 0; m < block_size - W + 1; m++) {

		for (int i = 0; i < FEATURE_NUM; i++) {
			uint32_t temp = ((uint64_t) TRANSPOSE_M[i] * (uint64_t) fp + (uint64_t) TRANSPOSE_A[i]) % Twopower;
			if (feature[i] <= temp) {
				feature[i] = temp;
			}
		}

		fp -= ((uint64_t) ptr[m] * (uint64_t) Apower) % (uint64_t) MOD;
		while (fp < 0) fp += MOD;

		if (m != block_size - W) {
			fp *= (uint64_t) A;
			fp += (uint64_t) (unsigned char) ptr[m + W];
			fp %= (uint64_t) MOD;
		}
	}
	// return feature;
}

int SimDeltaNoIM::request(unsigned char* ptr, int &tag, int block_size) {
	struct timeval start_time, end_time;
	gettimeofday(&start_time, NULL);

	calGearFeatures(ptr, block_size);

	gettimeofday(&end_time, NULL);
	produce_time += (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);

	// std::unordered_map<int, std::atomic<int>> mp;    
	std::unordered_map<int, int> mp;    
	gettimeofday(&start_time, NULL);
    for (int i = 0; i < FEATURE_NUM; i++) {
		if (!(featureTable[i].count(feature[i]))){
			continue;
		}
		std::vector<int>& table = featureTable[i][feature[i]];
		size_t table_size = table.size();
		size_t search_size = table_size;
		search_size = std::min(table_size, search_num_per_Table[i]);
	
		if(search_size == search_num_per_Table[i]){		// Table is large enough
			search_num_per_Table[i]++;
										
			if(search_size > monitor){
				search_num_per_Table[i] = search_size / 2;
			}
		}

        for (int j = 0; j < search_size; j++) {
			int id_value = table[table_size - j - 1];
        	mp[id_value]++;
			if (mp[id_value] == FEATURE_NUM) {
				gettimeofday(&end_time, NULL);
				index_time += (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);

				tag = FEATURE_NUM;
				return id_value;
			}
        }
    }

    int reference = -1;
    int max_same_feature = 0;
	// for (auto it = mp.begin(); it != mp.end(); ++it){
	// 	if (max_same_feature < it->second) {
    //         max_same_feature = it->second;
    //         reference = it->first;
    //     }
	// }
	if (!(mp.empty())){
		auto maxElement = std::max_element(
			mp.begin(),
			mp.end(),
			[](const auto& p1, const auto& p2) {
				return p1.second < p2.second;
			}
		);
		reference = maxElement->first;
		max_same_feature = maxElement->second;
	}

	gettimeofday(&end_time, NULL);
	index_time += (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);
	tag = max_same_feature;
	return reference;
}


#ifdef USE_SEARCH_SIZE
void SimDeltaNoIM::updateSearchSize(int size){
	for (int i = 0; i < FEATURE_NUM; i++){
		search_num_per_Table[i] = size;
	}
}
#endif

// insert "prev calculated" sf: label
void SimDeltaNoIM::insert(int label) {
	struct timeval start_time, end_time;
	gettimeofday(&start_time, NULL);
    for (int i = 0; i < FEATURE_NUM; i++) {
        featureTable[i][feature[i]].push_back(label);
    }
	insertCnt++;

	gettimeofday(&end_time, NULL);
	long long temp = (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);
	insert_time += temp;
}

void SimDeltaNoIM::calMemory() {
	for (int i = 0; i < FEATURE_NUM; i++) {
		for (auto it = featureTable[i].begin(); it != featureTable[i].end(); it++) {
			memoryOverhead += sizeof(uint32_t) + sizeof(int) * it->second.size();
		}
	}
	int memory_MB = memoryOverhead / (1024 * 1024);
	int memory_KB = (memoryOverhead % (1024 * 1024)) / 1024;
	int memory_B = memoryOverhead % 1024;
	cout << "Memory Overhead : " << memory_MB << "MB " << memory_KB << "KB "<< memory_B << "B" << endl;

	cout << "Calculate FingerPrint Time : " << produce_time / 1000000  << "s " 
											<< produce_time % 1000000 / 1000 << "ms " 
											<< produce_time % 1000 << "us" << endl;
	cout << "Search Reference Block Time : " << index_time / 1000000  << "s " 
											<< index_time % 1000000 / 1000 << "ms " 
											<< index_time % 1000 << "us" << endl;
	cout << "Insert Time : " 				<< insert_time / 1000000  << "s " 
											<< insert_time % 1000000 / 1000 << "ms " 
											<< insert_time % 1000 << "us" << endl;
	// cout << "Calculate FingerPrint Time : " << produce_time / 1000000  << " us" << endl; 
	// cout << "Search Reference Block Time : " << index_time << " us" << endl;
	// cout << "Insert Time : " << insert_time << " us" << endl;
}


