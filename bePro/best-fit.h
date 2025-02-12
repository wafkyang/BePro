#include <iostream>
#include <tuple>
#include <limits>
#include <map>
#include <unordered_map>
#include <vector>
#include <array>
#include <algorithm>
#include <functional>
#include <random>
#include <thread>
#include <atomic>
#include "util/xxhash.h"
#include <sys/time.h>
#ifndef BLOCK_SIZE
	#define BLOCK_SIZE 8192
#endif
// // #define USE_LSH
// #define USE_SEARCH_SIZE 1
// // #define SEARCH_SIZE 1024
// #define ADAPTIVE_SEARCH
// #define ADAPTIVE_REBUILD

using namespace std;

bool compareByValue(const std::pair<int, int>& a, const std::pair<int, int>& b) {
    return a.second > b.second;
}

void get_baseChunk(int start_id, int end_id, std::vector<int>& features, std::unordered_map<int, int>& mp){
    if (!(start_id < end_id)) {
        return;
    }
    // std::cout << "start_id: " << start_id <<"\t end_id: " << end_id <<std::endl;

    // std::vector<int>::iterator start = features.begin() + start_id;
    // std::vector<int>::iterator end = features.begin() + end_id;
    // for (std::vector<int>::iterator it = start; it!=end; it++){
    //     mp[*it]++;
    // }
    for (int i = start_id; i < end_id; i++){
        mp[features[i]]++;
    }

}

class BruteSimDelta {
	private:
	std::mt19937 gen1, gen2;
	std::uniform_int_distribution<uint32_t> full_uint32_t;

	int updeteSearchSizeCount = 10000;
	int W;
	int FEATURE_NUM;

	uint32_t* TRANSPOSE_M;
	uint32_t* TRANSPOSE_A;

	const uint32_t A = 37, MOD = 1000000007;
	uint64_t Apower = 1;
	uint64_t Twopower = 1ULL << 32;

	uint32_t* feature;
    std::unordered_map<uint32_t, std::vector<int>>* featureTable;
    // std::unordered_map<uint32_t, LFUcacheList>* featureTableCache;
	
	public:
	uint64_t produce_time = 0, index_time = 0, insert_time = 0;
	uint64_t insertCnt;
	BruteSimDelta(int _W, int _FEATURE_NUM) {
		gen1 = std::mt19937(922);
		gen2 = std::mt19937(314159);
		// reference.store(-1);
		full_uint32_t = std::uniform_int_distribution<uint32_t>(std::numeric_limits<uint32_t>::min(), std::numeric_limits<uint32_t>::max());
		insertCnt = 0;
		W = _W;
		FEATURE_NUM = _FEATURE_NUM;

		TRANSPOSE_M = new uint32_t[FEATURE_NUM];
		TRANSPOSE_A = new uint32_t[FEATURE_NUM];

		feature = new uint32_t[FEATURE_NUM];
        featureTable = new std::unordered_map<uint32_t, std::vector<int>>[FEATURE_NUM];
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
	~BruteSimDelta() {
		delete[] TRANSPOSE_M;
		delete[] TRANSPOSE_A;
		delete[] feature;
        delete[] featureTable;
	}
	std::vector<int> request(unsigned char* ptr, int &tag, int block_size);
	uint32_t* calFeatures(unsigned char* ptr, int block_size);
	void insert(int label);
	void calMemory();
	void calSigleTableSim(int i, bool& stop, std::unordered_map<int, std::atomic<int>>& mp);
	int calBlockSimilarity(uint32_t* firstBlockFeature, uint32_t* secondBlockFeature);
	std::unordered_map<uint32_t, std::vector<int>>* getFeatureTable(){
		return featureTable;
	}

	// private:
	// std::atomic<int> reference;
};


int BruteSimDelta::calBlockSimilarity(uint32_t* firstBlockFeature, uint32_t* secondBlockFeature){
	int similarity = 0;
	for(int i = 0; i < FEATURE_NUM; i++){
		if (firstBlockFeature[i] == secondBlockFeature[i]){
			similarity++;
		}
	}
	return similarity;
}

uint32_t* BruteSimDelta::calFeatures(unsigned char* ptr, int block_size){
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

		if (m != BLOCK_SIZE - W) {
			fp *= (uint64_t) A;
			fp += (uint64_t) (unsigned char) ptr[m + W];
			fp %= (uint64_t) MOD;
		}
	}
	return feature;
}

std::vector<int> BruteSimDelta::request(unsigned char* ptr, int &tag, int block_size) {
	struct timeval start_time, end_time;
	gettimeofday(&start_time, NULL);

	calFeatures(ptr, block_size);

	gettimeofday(&end_time, NULL);
	long long temp = (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);
	produce_time += temp;

	// std::unordered_map<int, std::atomic<int>> mp;    
	std::unordered_map<int, int> mp;    
	gettimeofday(&start_time, NULL);
    int reference = -1;
    int max_same_feature = 0;
    for (int i = 0; i < FEATURE_NUM; i++) {
		size_t search_size = 0;
		search_size = featureTable[i][feature[i]].size();

        for (int j = 0; j < search_size; j++) {
			int id_value = featureTable[i][feature[i]][j];
        	mp[id_value]++;
			// if (mp[id_value] == FEATURE_NUM) {
			// 	gettimeofday(&end_time, NULL);
			// 	temp = (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);
			// 	index_time += temp;

			// 	tag = FEATURE_NUM;
			// 	return id_value;
			// }
        }
        // int threads_num = 10;
        // std::vector<std::thread> threads;
        // // std::cout << "search_size: " << search_size << std::endl;
        // int avg_size = (int)(search_size / threads_num) + 1;
        // for (int j = 0; j < threads_num; j++){
        //     int start_id = ((j * avg_size) < search_size) ? (j * avg_size) : search_size;
        //     int end_id = (((j+1) * avg_size) < search_size)? ((j+1) * avg_size) : search_size;
            
        //     threads.emplace_back(get_baseChunk, start_id, end_id, ref(featureTable[i][feature[i]]), ref(mp));
        // }
        // for (auto& thread : threads){
        //     thread.join();
        // }
    }

	// for (auto it = mp.begin(); it != mp.end(); ++it){
	// 	if (max_same_feature < it->second) {
    //         max_same_feature = it->second;
    //         reference = it->first;
    //     }
	// }

    std::vector<std::pair<int, int>> mp_vec(mp.begin(), mp.end());
    std::sort(mp_vec.begin(), mp_vec.end(), compareByValue);
    // std::unordered_map<int, int> results; 
    std::vector<int> results; 

    int use_threshold = mp_vec[0].second;
    for (const auto& pair : mp_vec){
        if(pair.second < use_threshold){
            break;
        }
        // results[pair.first] = pair.second;
        results.push_back(pair.first);
    }

	gettimeofday(&end_time, NULL);
	temp = (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);
	index_time += temp;
    tag = max_same_feature;
	return results;
}

// insert "prev calculated" sf: label
void BruteSimDelta::insert(int label) {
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

void BruteSimDelta::calMemory() {
	uint64_t memoryOverhead = 0;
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

}