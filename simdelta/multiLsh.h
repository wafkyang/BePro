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
#ifndef BLOCK_SIZE
	#define BLOCK_SIZE 8192
#endif
#define USE_SEARCH_SIZE 1
#define ADAPTIVE_SEARCH
#define EARSE_TABLE
// #define ADAPTIVE_REBUILD
typedef uint32_t Feature_type;

// Simdelta
using namespace std;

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
	uint64_t earseCnt = 0, earseNum = 0;
	uint64_t insertCnt;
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
		std::cout << "using search size, the init search size is: " << USE_SEARCH_SIZE << std::endl;
		search_num_per_Table = new size_t[FEATURE_NUM];
		updateSearchSize(USE_SEARCH_SIZE);
		#endif
		std::cout << "using earse table, the init earseCnt is: " << earseCnt << std::endl;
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
		cout << "rebuild_monitor1 : " << rebuild_monitor1 << endl;
		cout << "rebuild_monitor2 : " << rebuild_monitor2 << endl;
		#endif
		#ifdef ADAPTIVE_SEARCH
		for (int i = 0; i < FEATURE_NUM; i++){
			cout << "SimDelta search size of the " << i << "th table is: " << search_num_per_Table[i] << endl;
		}
		#endif
		#ifdef USE_SEARCH_SIZE
		delete[] search_num_per_Table;
		#endif
		cout << "SimDelta earse count : " << earseCnt << endl;
		cout << "SimDelta earse number : " << earseNum << endl;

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

// Gear rolling hash
uint32_t SimDelta::GearHash(const unsigned char* data, uint32_t len, uint32_t &hash) {
    // uint32_t hash_l = hash;
    for (uint32_t i = 0; i < len; ++i) {
        hash = (hash << 1) + G[data[i]];    // Ddelta 
    }
    return hash;
}

// Odess feature generation
void SimDelta::calGearFeatures(unsigned char* ptr, int block_size){
    for (int i = 0; i < FEATURE_NUM; ++i) {
		feature[i] = UINT32_MAX;	// UINT16_MAX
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
			Feature_type temp = ((uint64_t) TRANSPOSE_M[i] * (uint64_t) rolling_hashes[j] + (uint64_t) TRANSPOSE_A[i]) % Twopower;
			if (feature[i] >= temp) {
				feature[i] = temp;
			}
		}
    }
	// return feature;
}

int SimDelta::request(unsigned char* ptr, int &tag, int block_size) {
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

		#ifdef USE_SEARCH_SIZE
		search_size = std::min(table_size, search_num_per_Table[i]);
		#ifdef ADAPTIVE_SEARCH		
		if(search_size == search_num_per_Table[i]){		// The actual table is larger
			// search_num_per_Table[i]++;
			#ifdef ADAPTIVE_REBUILD
			rebuild_monitor1 += FEATURE_NUM;
			#endif
			search_num_per_Table[i]++;
										// If each time you take the value, update the value to a large number, 
										// and then the large number decreases a little bit each time
			if(search_size > monitor){
				search_num_per_Table[i] = search_size / 2;
				#ifdef ADAPTIVE_REBUILD
					rebuild_monitor1 += FEATURE_NUM;
				#endif
				auto it = std::next(table.begin(), table_size - search_num_per_Table[i]);

				// If the target value is found, erase is used to remove all elements 
				// from the beginning of the vector before this iterator
				if (it != table.end()) {
					earseCnt++;
					table.erase(table.begin(), it);
				}
				earseNum +=  (table_size - table.size());
				table_size = table.size();
				search_size = std::min(table_size, search_size);
			}



		}else{
			#ifdef ADAPTIVE_REBUILD
				rebuild_monitor2++;
			#endif
		}
		#endif	// ADAPTIVE_SEARCH
		#endif	// USE_SEARCH_SIZE

        for (int j = 0; j < search_size; j++) {
			int id_value = table[table_size - j - 1];		// Start at the back.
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
	int max_feature_low = (int)FEATURE_NUM - 1;
    // for (std::unordered_map<int, std::atomic<int>>::iterator it = mp.begin(); it != mp.end(); it++) {
    //     if (max < it->second) {
    //         max = it->second;
    //         reference = it->first;
    //     }
    // }
	for (auto it = mp.begin(); it != mp.end(); ++it){
		if (max_same_feature < it->second) {
            max_same_feature = it->second;
            reference = it->first;
        }
		if(max_same_feature == max_feature_low){
			break;
		}
	}
	// if (!(mp.empty())){
	// 	auto maxElement = std::max_element(
	// 		mp.begin(),
	// 		mp.end(),
	// 		[](const auto& p1, const auto& p2) {
	// 			return p1.second < p2.second;
	// 		}
	// 	);
	// 	reference = maxElement->first;
	// 	max_same_feature = maxElement->second;
	// }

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

// insert "prev calculated" sf: label
void SimDelta::insert(int label) {
	struct timeval start_time, end_time;
	gettimeofday(&start_time, NULL);
	#ifdef ADAPTIVE_REBUILD
	if((rebuild_monitor1 > rebuild_monitor2) && (insertCnt > 100000000)){
		std::cout << "------------------------------rebuild indexing------------------------------" << std::endl;
		cout << "rebuild monitor1 is: " << rebuild_monitor1 << 
				"\trebuild monitor2 is: " << rebuild_monitor2 << 
				"\nclear and rebuild feature Table" << endl;
		cout << "The number of processed data blocks is: " << label  << endl;
		for(int i = 0; i<FEATURE_NUM; i++){
			cout << "search size of the " << i << "th table is: " << search_num_per_Table[i] << endl;
			featureTable[i].clear();
		}
		rebuild_monitor1 = 0;
		rebuild_monitor2 = 0;
		int searchSize = USE_SEARCH_SIZE;
		updateSearchSize(searchSize);
		insertCnt = 0;
	}
	#endif	// ADAPTIVE_REBUILD
    for (int i = 0; i < FEATURE_NUM; i++) {
        featureTable[i][feature[i]].push_back(label);
    }
	insertCnt++;

	gettimeofday(&end_time, NULL);
	long long temp = (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);
	insert_time += temp;
}

void SimDelta::calMemory() {
	for (int i = 0; i < FEATURE_NUM; i++) {
		for (auto it = featureTable[i].begin(); it != featureTable[i].end(); it++) {
			memoryOverhead += sizeof(Feature_type) + sizeof(int) * it->second.size();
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


