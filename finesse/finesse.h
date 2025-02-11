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
// 
#ifndef BLOCK_SIZE
	#define BLOCK_SIZE (8 * 1024)
#endif


// finesse
using namespace std;

class Finesse {
	private:
	std::mt19937 gen1, gen2;
	std::uniform_int_distribution<uint32_t> full_uint32_t;

	int W;
	int SF_NUM, FEATURE_NUM;

	uint32_t* TRANSPOSE_M;
	uint32_t* TRANSPOSE_A;
	int* subchunkIndex;

	const uint32_t A = 37, MOD = 1000000007;
	uint64_t Apower = 1;
	uint64_t Twopower = 1ULL << 32;

	uint32_t* feature;
	uint64_t* superfeature;

	std::map<uint64_t, std::vector<int>>* sfTable;
    uint64_t produce_time = 0, index_time = 0, insert_time = 0, calSF_time = 0;
	uint64_t memoryOverhead = 0;

	void calFeatures(unsigned char* ptr);
	void calSuperFeatures();

	public:
	Finesse(int _W, int _SF_NUM, int _FEATURE_NUM) {
		gen1 = std::mt19937(922);
		gen2 = std::mt19937(314159);
		full_uint32_t = std::uniform_int_distribution<uint32_t>(std::numeric_limits<uint32_t>::min(), std::numeric_limits<uint32_t>::max());

		W = _W;
		SF_NUM = _SF_NUM;
		FEATURE_NUM = _FEATURE_NUM;

		TRANSPOSE_M = new uint32_t[FEATURE_NUM];
		TRANSPOSE_A = new uint32_t[FEATURE_NUM];

		feature = new uint32_t[FEATURE_NUM];
		superfeature = new uint64_t[SF_NUM];
		subchunkIndex = new int[FEATURE_NUM + 1];
		subchunkIndex[0] = 0;

		sfTable = new std::map<uint64_t, std::vector<int>>[SF_NUM];

		for (int i = 0; i < FEATURE_NUM; ++i) {
			TRANSPOSE_M[i] = ((full_uint32_t(gen1) >> 1) << 1) + 1;
			TRANSPOSE_A[i] = full_uint32_t(gen1);
		}
		for (int i = 0; i < W - 1; ++i) {
			Apower *= A;
			Apower %= MOD;
		}
	}

	~Finesse() {
		delete[] TRANSPOSE_M;
		delete[] TRANSPOSE_A;
		delete[] feature;
		delete[] superfeature;
		delete[] subchunkIndex;
		delete[] sfTable;
	}
	int request(unsigned char* ptr, int block_size);
	void insert(int label);
	uint64_t getFeatureTime(){ return produce_time + calSF_time;};
	uint64_t getIndexingTime(){ return index_time + insert_time;};
	uint64_t getMemoryOverhead()	{return memoryOverhead;}
	void calMemory();
};

void Finesse::calFeatures(unsigned char* ptr){
	for (int i = 0; i < FEATURE_NUM; ++i) feature[i] = 0;
	for (int i = 0; i < SF_NUM; ++i) superfeature[i] = 0;

	for (int i = 0; i < FEATURE_NUM; ++i) {
		int64_t fp = 0;
		for (int j = subchunkIndex[i]; j < subchunkIndex[i] + W; ++j) {
			fp *= A;
			fp += (unsigned char)ptr[j];
			fp %= MOD;
		}

		for (int j = subchunkIndex[i]; j < subchunkIndex[i + 1] - W + 1; ++j) {
			// uint32_t temp = ((uint64_t) TRANSPOSE_M[i] * (uint64_t)fp + (uint64_t) TRANSPOSE_A[i]) % Twopower;
			// if(feature[i] < temp) feature[i] = temp;

			if (fp > feature[i]) feature[i] = fp;

			fp -= (ptr[j] * Apower) % MOD;
			while (fp < 0) fp += MOD;
			if (j != subchunkIndex[i + 1] - W) {
				fp *= A;
				fp += ptr[j + W];
				fp %= MOD;
			}
		}
	}
}

void Finesse::calSuperFeatures(){
	for (int i = 0; i < FEATURE_NUM / SF_NUM; ++i) {
		std::sort(feature + i * SF_NUM, feature + (i + 1) * SF_NUM);
	}

	for (int i = 0; i < SF_NUM; ++i) {
		uint64_t temp[FEATURE_NUM / SF_NUM];
		for (int j = 0; j < FEATURE_NUM / SF_NUM; ++j) {
			temp[j] = feature[j * SF_NUM + i];
		}
		superfeature[i] = XXH64(temp, sizeof(uint64_t) * FEATURE_NUM / SF_NUM, 0);
	}
}

int Finesse::request(unsigned char* ptr, int block_size) {
	struct timeval start_time, end_time;
	subchunkIndex[FEATURE_NUM] = block_size;
	for (int i = 0; i < FEATURE_NUM - 1; ++i) {
		subchunkIndex[i + 1] = (block_size * (i + 1)) / FEATURE_NUM;
	}
	gettimeofday(&start_time, NULL);

	calFeatures(ptr);

	gettimeofday(&end_time, NULL);
	produce_time += (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);	
	gettimeofday(&start_time, NULL);

	calSuperFeatures();

	gettimeofday(&end_time, NULL);
	calSF_time += (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);
	gettimeofday(&start_time, NULL);

	uint32_t r = full_uint32_t(gen2) % SF_NUM;
	for (int i = 0; i < SF_NUM; ++i) {
		int index = (r + i) % SF_NUM;
		if (sfTable[index].count(superfeature[index])) {
			gettimeofday(&end_time, NULL);
			index_time += (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);
			return sfTable[index][superfeature[index]].back();
		}
	}
	gettimeofday(&end_time, NULL);
	index_time += (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);
	return -1;
}

// insert "prev calculated" sf: label
void Finesse::insert(int label) {
	struct timeval start_time, end_time;
	gettimeofday(&start_time, NULL);
	for (int i = 0; i < SF_NUM; ++i) {
		sfTable[i][superfeature[i]].push_back(label);
	}
	gettimeofday(&end_time, NULL);
	long long temp = (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);
	insert_time += temp;
}

void Finesse::calMemory() {
	for (int i = 0; i < SF_NUM; i++) {
		for (auto it = sfTable[i].begin(); it != sfTable[i].end(); it++) {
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

