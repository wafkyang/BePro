#pragma once
#include <iostream>
// #include <stdio.h>
// #include <cstdio>
#include <tuple>
#include <limits>
#include <map>
#include <vector>
#include <algorithm>
#include <functional>
#include <random>
#include <cstring>
#include <iomanip>
#include <sys/time.h>
#include <ctime>
extern "C" {
	#include "fastcdc-c/fastcdc.h"
}
#ifndef BLOCK_SIZE
    #define BLOCK_SIZE (8 * 1024)
#endif

using namespace std;
#define USE_CHUNKING_METHOD 3

void fastcdc_chunking(std::vector<uint64_t>& chunks_offsets, char* filename){
    printf("the file is %s\n", filename);
    // codes below are just for testing
    FILE *random_file;
    size_t readStatus = 0;
    int chunk_num = 0, end = CacheSize - 1;
    unsigned char *fileCache = (unsigned char *)malloc(CacheSize);
    memset(fileCache, 0, sizeof(CacheSize));

    int offset = 0, chunkLength = 0, readFlag = 0;
    uint64_t total_offset = 0;
    chunks_offsets.push_back(total_offset);
    fastCDC_init();

    random_file = fopen(filename, "r+");
    if (random_file == NULL) {
        perror("Fail to open file");
        exit(-1);
    }

    readStatus = fread(fileCache, 1, CacheSize, random_file);

    switch (USE_CHUNKING_METHOD)
    {
        case ORIGIN_CDC:
            chunking = cdc_origin_64;
            break;

        case ROLLING_2Bytes:
            chunking = rolling_data_2byes_64;
            break;
        
        case NORMALIZED_CDC:
            chunking = normalized_chunking_64;
            break;

        case NORMALIZED_2Bytes:
            chunking = normalized_chunking_2byes_64;
            break;
        
        default:
            fprintf(stderr, "No implement other chunking method");
    }


    for (;;) {
        chunk_num += 1;

        gettimeofday(&tmStart, NULL);

        // original fastcdc
        chunkLength = chunking(fileCache + offset, CacheSize - offset + 1); 
        total_offset += chunkLength;
        chunks_offsets.push_back(total_offset);

        gettimeofday(&tmEnd, NULL);
        totalTm += ((tmEnd.tv_sec - tmStart.tv_sec) * 1000000 +
                    (tmEnd.tv_usec - tmStart.tv_usec));  //微秒

        // if(chunkLength <= 1024 * 4) ++smalChkCnt;
        offset += chunkLength;

        if (CacheSize - offset < MaxSize) {
            memcpy(fileCache, fileCache + offset + 1, CacheSize - offset);
            readStatus = fread(fileCache + CacheSize - offset, 1, offset, random_file);
            end = CacheSize - 1 - offset + readStatus;

            if (readStatus < offset + 1) {
                // all the files are read
                readFlag = 1;
            }

            offset = 0;
        }

        if (offset >= end && readFlag == 1) 
            break;
    }

    printf("totalTime is %f s\n", totalTm / 1000000);
    printf("chunknum is %d\n", chunk_num);
    printf("small chunknum is %d\n", smalChkCnt);

    // clear the items
    free(fileCache);
    // fileCache = NULL;
}

void GetNowTime(std::array<char, 100>& timeString){
	// time_t currentTime = time(nullptr);
	// cout << ctime(&currentTime);
	std::time_t now = std::time(nullptr);
    std::tm* timeinfo = std::localtime(&now);
    // char timeString[100];
    std::strftime(timeString.data(), timeString.size(), "%Y-%m-%d_%H:%M:%S", timeinfo);
    // cout << timeString.data() << endl;

    // std::cout << std::put_time(timeinfo, "%Y-%m-%d %H:%M:%S ") << "\n";

    // return timeString;

}

class File_OP {
    public:

    File_OP(char* file){
        read_file_size(file);
        block = new char[BLOCK_SIZE];

        blocks = nullptr;
        temp_blocks = nullptr;
        batchNums = -1;
        seekForBlock = 0;
        seekFile(0);
    }
    File_OP(char* file, int b_nums){
        batchNums = b_nums;
        read_file_size(file);
        
        blocks = new char *[batchNums];
        temp_blocks = new char[batchNums * BLOCK_SIZE];
        for(int i = 0; i < batchNums +1; i++){
            // blocks[i] = new char[BLOCK_SIZE];
            blocks[i] = temp_blocks + i * BLOCK_SIZE;
        }
        block = nullptr;
        seekForBlock = 0;
        seekFile(0);
    }

    void read_file_size(char* file);
    long long getBlockNum() { return N; }
    long long get_file_size() { return N * BLOCK_SIZE;   };
    char* getFirstBlock()   {   return getBlockFromSeek(0); };
    char** getFirstBlocks() {   return getBlocksFromSeek(0); };
    char* getBlockFromSeek(int i);
    char** getBlocksFromSeek(int i);
    char* nextBlock();
    char** nextBlocks();
    void seekFile(long long s);
    long long getSeekNum() {    return seekForBlock;   }

    ~File_OP(){
        if (block){
            delete[] block;
            block = nullptr;
        }        
        if(temp_blocks){
            delete[] temp_blocks;
            temp_blocks =nullptr;
        }
        if (blocks){
            // for(int i = 0; i< batchNums +1; i++){
            //     delete[] blocks[i];
            //     blocks[i] = nullptr;    
            // }
            delete[] blocks;
            blocks = nullptr;
        }

        if(fp){
            fclose(fp);
            fp = nullptr;
        }
    }


    private:
    char fileName[100];
    long long N;
    int batchNums;
    char* block;
    char** blocks;
    char* temp_blocks;
    FILE* fp = nullptr;
    long long seekForBlock;
};

void File_OP::seekFile(long long s){
    seekForBlock = s;
    uint64_t offset = (uint64_t) seekForBlock * BLOCK_SIZE;
    if(fp)  fseeko64(fp, offset, SEEK_SET);
    else {
        fp = fopen(fileName, "rb"); 
        fseeko64(fp, offset, SEEK_SET);
        }  
}

void File_OP::read_file_size(char* file){
	// printf("Trace: %s\n", file);
	sprintf(fileName, "%s", file);
    if(!fp) fp = fopen(fileName, "rb");
	fseek(fp, 0L, SEEK_END);  
	long long size = ftell(fp);
	// cout << "file size : " << size << endl;
	N = size / (BLOCK_SIZE);
	// cout << "Total Block : " << N << endl;
}

char* File_OP::getBlockFromSeek(int i) { 
	// FILE * fp = fopen(fileName, "rb");    
    seekFile(i);
	// uint64_t offset = (uint64_t) i * BLOCK_SIZE;
	// fseeko64(fp, offset, SEEK_SET);
	// // char temp[BLOCK_SIZE];
	// int now = fread(block, 1, BLOCK_SIZE, fp);
    // seekForBlock = i + 1;
	// // fclose(fp);
	// // memcpy(trace, temp, BLOCK_SIZE);
	return nextBlock();
}

char** File_OP::getBlocksFromSeek(int i) { 
	// FILE * fp = fopen(fileName, "rb");
    seekFile(i);
	// uint64_t offset = (uint64_t) i * BLOCK_SIZE;
	// fseeko64(fp, offset, SEEK_SET);
    // cout << "read blocks of offset is " << offset << endl;
    // // cout << blocks[0] <<endl;

	// // int now = fread(blocks[0], BLOCK_SIZE , batchNums , fp);
    // for(int j = 0; j < batchNums; j++){
    //     int byteRead = fread(blocks[j], BLOCK_SIZE, 1, fp);
    // }
	// // fclose(fp);
	// // memcpy(trace, temp, BLOCK_SIZE);
    // seekForBlocks = i + batchNums;
	return nextBlocks();
}


char* File_OP::nextBlock(){
    if (seekForBlock >= N){
        std::cout << "read file finish, the last Block is the " << N << "th Block." << endl;
        return block;
    }
    // uint64_t offset = (uint64_t) seekForBlock * BLOCK_SIZE;
    // fseeko64(fp, offset, SEEK_SET);

	if(fp) int now = fread(block, 1, BLOCK_SIZE, fp);
    else{
        fp = fopen(fileName, "rb");
	    fseek(fp, 0L, (uint64_t) seekForBlock * BLOCK_SIZE);
        int now = fread(block, 1, BLOCK_SIZE, fp);
    }
    seekForBlock += 1;

    return block;
}

char** File_OP::nextBlocks(){
    long long read_nums = batchNums;
    if (seekForBlock >= N){
        std::cout << "read file finish, EOF" << endl;
        return blocks;
    }
    if (seekForBlock >= N-batchNums){
        read_nums = N - seekForBlock;
        std::cout << "The number of the last batch is: " << read_nums << endl;
    }
    // uint64_t offset = (uint64_t) seekForBlocks * BLOCK_SIZE;
    // fseeko64(fp, offset, SEEK_SET);
    
	if(fp) int now = fread(blocks[0], BLOCK_SIZE, read_nums, fp);
    else{
        fp = fopen(fileName, "rb");
	    fseek(fp, 0L, (uint64_t) seekForBlock * BLOCK_SIZE);
        int now = fread(blocks[0], BLOCK_SIZE, read_nums, fp);
    }
    // for(int j = 0; j < read_nums; j++){
    //     int byteRead = fread(blocks[j], BLOCK_SIZE, 1, fp);
    // }
    seekForBlock += read_nums;
    // cout << "the blocks of this read is: " << read_nums <<endl;
    return blocks;  
}


