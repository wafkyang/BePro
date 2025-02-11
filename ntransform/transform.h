#include <tuple>
#include <limits>
#include <map>
#include <vector>
#include <algorithm>
#include <iostream>
#include <functional>
#include <random>
#include <sys/time.h>
#include <array>
#include "../util/xxhash.h"

#ifndef BLOCK_SIZE
	#define BLOCK_SIZE 8192
#endif

// NTransform
using namespace std;

class NTransform {
	private:
	std::mt19937 gen1, gen2;
	std::uniform_int_distribution<uint32_t> full_uint32_t;

	int W;
	int SF_NUM, FEATURE_NUM;

	uint32_t* TRANSPOSE_M;
	uint32_t* TRANSPOSE_A;

	const uint32_t A = 37, MOD = 1000000007;
	uint64_t Apower = 1;
	uint64_t Twopower = 1ULL << 32;

	uint32_t* feature;
	uint64_t* superfeature;

	std::map<uint64_t, std::vector<int>>* sfTable;
	uint64_t produce_time = 0, index_time = 0, insert_time = 0, calSF_time = 0;
	uint64_t memoryOverhead = 0;
	uint64_t findCnt = 0, notFindCnt = 0;

	void calFeatures(unsigned char* ptr, int block_size);
	void calSuperFeatures();

	public:
	NTransform(int _W, int _SF_NUM, int _FEATURE_NUM) {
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
	~NTransform() {
		std::cout << "the size of similarity table is " << sfTable->size() << std::endl;
		delete[] TRANSPOSE_M;
		delete[] TRANSPOSE_A;
		delete[] feature;
		delete[] superfeature;
		delete[] sfTable;
	}
	int request(unsigned char* ptr, int block_size);
	int request_new(unsigned char* ptr, int block_size);
	int combine_request(int label, unsigned char* ptr, int block_size);
	int combine_seq(vector<int> &seq);
	void insert(int label);
	void calMemory();
	uint64_t getFeatureTime(){ return produce_time + calSF_time;};
	uint64_t getIndexingTime(){ return index_time + insert_time;};
	uint64_t getMemoryOverhead()	{return memoryOverhead;}
	std::map<uint64_t, std::vector<int>>* getSfTable() {return sfTable;};
	uint32_t* getFeatures() {return feature;};
	void calFingerprints(unsigned char* ptr, uint32_t* fingerPrints, uint32_t* samplingFeatures);

};

void NTransform::calFeatures(unsigned char* ptr, int block_size){
	for (int i = 0; i < FEATURE_NUM; ++i) feature[i] = 0;
	for (int i = 0; i < SF_NUM; ++i) superfeature[i] = 0;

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
}



void NTransform::calFingerprints(unsigned char* ptr, uint32_t* fingerPrints, uint32_t* samplingFeatures){
	for (int i = 0; i < FEATURE_NUM; ++i) feature[i] = 0;
	for (int i = 0; i < SF_NUM; ++i) superfeature[i] = 0;

	int64_t fp = 0;

	for (int m = 0; m < W; m++) {
		fp *= (uint64_t) A;
		fp += (uint64_t) (unsigned char) ptr[m];
		fp %= (uint64_t) MOD;

	}

	for (int m = 0; m < BLOCK_SIZE - W + 1; m++) {

		for (int i = 0; i < FEATURE_NUM; i++) {
			uint32_t temp = ((uint64_t) TRANSPOSE_M[i] * (uint64_t) fp + (uint64_t) TRANSPOSE_A[i]) % Twopower;
			fingerPrints[i * (BLOCK_SIZE - W + 1) + m] = fp;
			samplingFeatures[i * (BLOCK_SIZE - W + 1) + m] = temp;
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
}

void NTransform::calSuperFeatures(){
	for (int i = 0; i < SF_NUM; ++i) {
		uint64_t temp[FEATURE_NUM / SF_NUM];
		for (int j = 0; j < FEATURE_NUM / SF_NUM; ++j) {
			temp[j] = feature[i * FEATURE_NUM / SF_NUM + j];
		}
		superfeature[i] = XXH64(temp, sizeof(uint64_t) * FEATURE_NUM / SF_NUM, 0);
	}
}


int NTransform::combine_request(int label, unsigned char* ptr, int block_size) {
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

	uint32_t r = full_uint32_t(gen2) % SF_NUM;
	insert(label);
	gettimeofday(&end_time, NULL);
	index_time += (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);
	notFindCnt++;
	return label;
}

int NTransform::request(unsigned char* ptr, int block_size) {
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

	uint32_t r = full_uint32_t(gen2) % SF_NUM;
	for (int i = 0; i < SF_NUM; ++i) {
		int index = (r + i) % SF_NUM;
		// int index = i;
		if (sfTable[index].count(superfeature[index])) {
			gettimeofday(&end_time, NULL);
			index_time += (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);
			findCnt++;
			return sfTable[index][superfeature[index]].back();
		}
	}
	gettimeofday(&end_time, NULL);
	index_time += (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);
	notFindCnt++;
	return -1;
}


int NTransform::request_new(unsigned char* ptr, int block_size) {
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

	std::vector<std::vector<int>> results;
	for (int i = 0; i < SF_NUM; ++i) {
		// int index = (r + i) % SF_NUM;
		int index = i;
		if (sfTable[index].count(superfeature[index])) {
			results.push_back(sfTable[index][superfeature[index]]);
		}
	}
	if (!results.empty()){
		std::vector<int> intersection = results[0];
		for (int i = 1; i < results.size();i++){
			std::vector<int> tempIntersection;
			std::set_intersection(intersection.begin(), intersection.end(),
								results[i].begin(), results[i].end(),
								std::back_inserter(tempIntersection));
			intersection = std::move(tempIntersection);
		}
		gettimeofday(&end_time, NULL);
		index_time += (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);
		return intersection.back();
	}else{	
		gettimeofday(&end_time, NULL);
		index_time += (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);
		return -1;
	}
}

// insert "prev calculated" sf: label
void NTransform::insert(int label) {
	struct timeval start_time, end_time;
	gettimeofday(&start_time, NULL);
	for (int i = 0; i < SF_NUM; ++i) {
		sfTable[i][superfeature[i]].push_back(label);
	}
	gettimeofday(&end_time, NULL);
	long long temp = (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);
	insert_time += temp;
}

void NTransform::calMemory() {

	for (int i = 0; i < SF_NUM; i++) {
		for (auto it = sfTable[i].begin(); it != sfTable[i].end(); it++) {
			memoryOverhead += sizeof(uint64_t) + sizeof(int) * it->second.size();
		}
	}
	int memory_MB = memoryOverhead / (1024 * 1024);
	int memory_KB = (memoryOverhead % (1024 * 1024)) / 1024;
	int memory_B = memoryOverhead % 1024;
	cout << "Memory Overhead : " << memory_MB << "MB " << memory_KB << "KB "<< memory_B << "B" << endl;
	cout << "Find the same min hash value count: " << findCnt << "\t Not find: " << notFindCnt << endl;

	// cout << "Calculate FingerPrint Time : " << produce_time / 1000000 << " s"<< endl;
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
											<< index_time % 1000 << "us " << endl;
	cout << "Insert Time : " 				<< insert_time / 1000000  << "s " 
											<< insert_time % 1000000 / 1000 << "ms " 
											<< insert_time % 1000 << "us " << endl;
}