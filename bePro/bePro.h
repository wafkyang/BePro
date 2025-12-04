#ifndef BEPRO_H
#define BEPRO_H

#include <tuple>
#include <limits>
#include <map>
#include <unordered_map>
#include <vector>
#include <numeric>
#include <array>
#include <algorithm>
#include <functional>
#include <random>
#include <thread>
#include <atomic>
#include <sys/time.h>
#include <iostream>
#include "util/gear_ranbd.h"
#include "util/xxhash.h"

#ifndef BLOCK_SIZE
	#define BLOCK_SIZE 8192
#endif

#define USE_SEARCH_SIZE 1
#define ADAPTIVE_SEARCH
#define ERASE_TABLE
// #define ADAPTIVE_REBUILD

typedef uint32_t Feature_type;

// SimDelta: Similarity-based Delta Compression for Post-Deduplication

class SimDelta {
	private:
	std::mt19937 gen1, gen2;
	std::uniform_int_distribution<uint32_t> full_uint32_t;

	int W;
	int FEATURE_NUM;
	int rebuild_monitor1 = 100;	// Speed up reconstruction
	int rebuild_monitor2 = 0;	// Slow down reconstruction

	#ifdef USE_SEARCH_SIZE
	size_t* search_num_per_Table;
	#endif

	uint32_t* TRANSPOSE_M;
	uint32_t* TRANSPOSE_A;

	const uint32_t A = 37, MOD = 1000000007;
	uint64_t Apower = 1;
	uint64_t Twopower = 1ULL << 32;
	uint32_t mask = 0x2ac6;	// 0x2a6(32): 0010 1010 0110;  0x2ac6(128):0010 1010 0110 1100; 0x2a6c5(512):0010 1010 0110 1100 0101

	Feature_type* feature;
    std::unordered_map<Feature_type, std::vector<int>>* featureTable;
	uint64_t produce_time = 0, index_time = 0, insert_time = 0;
	uint64_t memoryOverhead = 0;
    // std::unordered_map<uint32_t, LFUcacheList>* featureTableCache;
	#ifdef USE_SEARCH_SIZE
	void updateSearchSize(int size);
	#endif
	
	public:
	uint64_t getFeatureTime()	{return produce_time;}
	uint64_t getIndexingTime()	{return (index_time + insert_time);}
	uint64_t getMemoryOverhead()	{return memoryOverhead;}
	uint64_t currentBlockId = 0;
	uint64_t eraseCnt = 0;      // Count of erase operations
	uint64_t eraseNum = 0;       // Total number of erased elements
	uint64_t insertCnt = 0;      // Count of insert operations
	SimDelta(int _W, int _FEATURE_NUM, int _MONITOR) {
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

		feature = new Feature_type[FEATURE_NUM];
        featureTable = new std::unordered_map<Feature_type, std::vector<int>>[FEATURE_NUM];
		#ifdef USE_SEARCH_SIZE
		std::cout << "Using search size, initial search size: " << USE_SEARCH_SIZE << std::endl;
		search_num_per_Table = new size_t[FEATURE_NUM];
		updateSearchSize(USE_SEARCH_SIZE);
		#endif
		#ifdef ERASE_TABLE
		std::cout << "Using erase table, initial eraseCnt: " << eraseCnt << std::endl;
		#endif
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
	~SimDelta() {
		#ifdef ADAPTIVE_REBUILD
		std::cout << "Rebuild monitor1: " << rebuild_monitor1 << std::endl;
		std::cout << "Rebuild monitor2: " << rebuild_monitor2 << std::endl;
		#endif
		#ifdef ADAPTIVE_SEARCH
		for (int i = 0; i < FEATURE_NUM; i++){
			std::cout << "SimDelta search size of table " << i << ": " << search_num_per_Table[i] << std::endl;
		}
		#endif
		#ifdef USE_SEARCH_SIZE
		delete[] search_num_per_Table;
		#endif
		std::cout << "SimDelta erase count: " << eraseCnt << std::endl;
		std::cout << "SimDelta erase number: " << eraseNum << std::endl;

		delete[] TRANSPOSE_M;
		delete[] TRANSPOSE_A;
		delete[] feature;
		delete[] featureTable;
	}
	int request(unsigned char* ptr, int &tag, int block_size);
	void calGearFeatures(unsigned char* ptr, int block_size);
	uint32_t GearHash(const unsigned char* data, uint32_t len, uint32_t &hash);
	void insert(int label);
	void calMemory();

	std::unordered_map<Feature_type, std::vector<int>>* getFeatureTable(){
		return featureTable;
	}
	int monitor;

	// private:
	// std::atomic<int> reference;
};

// Gear rolling hash function
uint32_t SimDelta::GearHash(const unsigned char* data, uint32_t len, uint32_t &hash) {
	for (uint32_t i = 0; i < len; ++i) {
		hash = (hash << 1) + G[data[i]];
	}
	return hash;
}

// Odess feature generation using Gear hash
void SimDelta::calGearFeatures(unsigned char* ptr, int block_size) {
	// Initialize features to maximum value
	for (int i = 0; i < FEATURE_NUM; ++i) {
		feature[i] = UINT32_MAX;
	}
	
	// Characterizing: collect rolling hashes
	std::vector<uint32_t> rolling_hashes;
	rolling_hashes.reserve(block_size / 16); // Reserve space for efficiency
	
	uint32_t hash = 0;
	for (uint32_t i = 0; i < static_cast<uint32_t>(block_size); ++i) {
		hash = (hash >> 1) + G[ptr[i]];
		// Sampling: collect hashes matching the mask
		if ((hash & mask) == 0) {
			rolling_hashes.push_back(hash);
		}
	}
	
	// Selecting: compute minimum hash for each feature
	const size_t hashes_size = rolling_hashes.size();
	for (uint32_t i = 0; i < FEATURE_NUM; ++i) {
		for (size_t j = 0; j < hashes_size; j++) {
			Feature_type temp = ((uint64_t) TRANSPOSE_M[i] * (uint64_t) rolling_hashes[j] + (uint64_t) TRANSPOSE_A[i]) % Twopower;
			if (feature[i] > temp) {
				feature[i] = temp;
			}
		}
	}
}

int SimDelta::request(unsigned char* ptr, int &tag, int block_size) {
	struct timeval start_time, end_time;
	
	// Calculate features
	gettimeofday(&start_time, NULL);
	calGearFeatures(ptr, block_size);
	gettimeofday(&end_time, NULL);
	produce_time += (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);

	// Search for matching blocks
	std::unordered_map<int, int> mp;
	gettimeofday(&start_time, NULL);
	
	for (int i = 0; i < FEATURE_NUM; i++) {
		auto it_table = featureTable[i].find(feature[i]);
		if (it_table == featureTable[i].end()) {
			continue;
		}
		
		std::vector<int>& table = it_table->second;
		size_t table_size = table.size();
		size_t search_size = table_size;

		#ifdef USE_SEARCH_SIZE
		search_size = std::min(table_size, search_num_per_Table[i]);
		#ifdef ADAPTIVE_SEARCH
		if (search_size == search_num_per_Table[i]) {  // Table is larger than search size
			#ifdef ADAPTIVE_REBUILD
			rebuild_monitor1 += FEATURE_NUM;
			#endif
			search_num_per_Table[i]++;
			
			// If search size exceeds monitor threshold, erase old entries
			if (search_size > static_cast<size_t>(monitor)) {
				search_num_per_Table[i] = search_size / 2;
				#ifdef ADAPTIVE_REBUILD
				rebuild_monitor1 += FEATURE_NUM;
				#endif
				auto it = std::next(table.begin(), table_size - search_num_per_Table[i]);
				
				if (it != table.end()) {
					eraseCnt++;
					table.erase(table.begin(), it);
				}
				eraseNum += (table_size - table.size());
				table_size = table.size();
				search_size = std::min(table_size, search_size);
			}
		} else {
			#ifdef ADAPTIVE_REBUILD
			rebuild_monitor2++;
			#endif
		}
		#endif  // ADAPTIVE_SEARCH
		#endif  // USE_SEARCH_SIZE

		// Search from the back (most recent entries)
		for (size_t j = 0; j < search_size; j++) {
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

	// Find the block with maximum matching features
	int reference = -1;
	int max_same_feature = 0;
	const int max_feature_low = FEATURE_NUM - 1;
	
	for (const auto& pair : mp) {
		if (pair.second > max_same_feature) {
			max_same_feature = pair.second;
			reference = pair.first;
		}
		if (max_same_feature == max_feature_low) {
			break;
		}
	}

	gettimeofday(&end_time, NULL);
	index_time += (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);
	tag = max_same_feature;
	return reference;
}


#ifdef USE_SEARCH_SIZE
void SimDelta::updateSearchSize(int size){
	for (int i = 0; i < FEATURE_NUM; i++){
		search_num_per_Table[i] = size;
	}
}
#endif

// Insert block label into feature tables
void SimDelta::insert(int label) {
	struct timeval start_time, end_time;
	gettimeofday(&start_time, NULL);
	
	#ifdef ADAPTIVE_REBUILD
	if ((rebuild_monitor1 > rebuild_monitor2) && (insertCnt > 100000000)) {
		std::cout << "------------------------------Rebuild Indexing------------------------------" << std::endl;
		std::cout << "Rebuild monitor1: " << rebuild_monitor1 
				  << "\tRebuild monitor2: " << rebuild_monitor2 
				  << "\nClear and rebuild feature table" << std::endl;
		std::cout << "Number of processed data blocks: " << label << std::endl;
		for (int i = 0; i < FEATURE_NUM; i++) {
			std::cout << "Search size of table " << i << ": " << search_num_per_Table[i] << std::endl;
			featureTable[i].clear();
		}
		rebuild_monitor1 = 0;
		rebuild_monitor2 = 0;
		updateSearchSize(USE_SEARCH_SIZE);
		insertCnt = 0;
	}
	#endif  // ADAPTIVE_REBUILD
	
	for (int i = 0; i < FEATURE_NUM; i++) {
		featureTable[i][feature[i]].push_back(label);
	}
	insertCnt++;

	gettimeofday(&end_time, NULL);
	insert_time += (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);
}

void SimDelta::calMemory() {
	memoryOverhead = 0;
	for (int i = 0; i < FEATURE_NUM; i++) {
		for (const auto& pair : featureTable[i]) {
			memoryOverhead += sizeof(Feature_type) + sizeof(int) * pair.second.size();
		}
	}
	
	const int memory_MB = memoryOverhead / (1024 * 1024);
	const int memory_KB = (memoryOverhead % (1024 * 1024)) / 1024;
	const int memory_B = memoryOverhead % 1024;
	
	std::cout << "Memory Overhead: " << memory_MB << "MB " << memory_KB << "KB " << memory_B << "B" << std::endl;
	std::cout << "Calculate FingerPrint Time: " << produce_time / 1000000 << "s " 
			  << produce_time % 1000000 / 1000 << "ms " 
			  << produce_time % 1000 << "us" << std::endl;
	std::cout << "Search Reference Block Time: " << index_time / 1000000 << "s " 
			  << index_time % 1000000 / 1000 << "ms " 
			  << index_time % 1000 << "us" << std::endl;
	std::cout << "Insert Time: " << insert_time / 1000000 << "s " 
			  << insert_time % 1000000 / 1000 << "ms " 
			  << insert_time % 1000 << "us" << std::endl;
}

#endif  // BEPRO_H


