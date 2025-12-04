#include <iostream>
#include <fstream>
#include <vector>
#include <set>
#include <bitset>
#include <map>
#include <cmath>
#include <algorithm>
#include <cstring>
#include <iomanip>
#include "bePro.h"
#include "util/lz4.c"
extern "C" {
	#include "util/xdelta3/xdelta3.c"
}
#include "util/tools.h"

#define INF 987654321
#define FAST_CDC_CHUNINING

// Without Benefit filtering means that all found blocks can be treated as similar blocks, 
// that is, there is no lowerThreshold.
// Only BF does not have it, others are not affected at all.

int main(int argc, char* argv[]) {
	if (argc != 7) {
		std::cerr << "Usage: ./SimDeltaNoBF [input_file] [window_size] [lowerThreshold] [insertThreshold] [upperThreshold] [monitor]\n";
		std::cerr << "Example: ./SimDeltaNoBF /dir/data 32 2 4 5 1024\n";
		std::cerr << "This method reads blocks from hardware one by one\n";
		#ifdef USE_SEARCH_SIZE
		std::cout << "Using search size" << std::endl;
		#endif
		return 1;
	}
	
	std::cout << "---------------------SimDeltaNoBF-------------------------------" << std::endl;
	std::cout << "This method reads blocks from hardware one by one" << std::endl;

	std::array<char, 100> timeString;
	GetNowTime(timeString);
	std::cout << timeString.data() << endl;
	struct timeval total_time_s, total_time_e;
	struct timeval request_time_s, request_time_e;
	
	const char* filename = argv[1];
	const int W = atoi(argv[2]);
	const int lowerThreshold = atoi(argv[3]);
	const int insertThreshold = atoi(argv[4]);
	const int upperThreshold = atoi(argv[5]);
	const int monitor = atoi(argv[6]);

	std::cout << "Input file: " << filename << std::endl;
	std::cout << "Window size: " << W << std::endl;
	std::cout << "Lower threshold: " << lowerThreshold << std::endl;
	std::cout << "Insert threshold: " << insertThreshold << std::endl;
	std::cout << "Upper threshold: " << upperThreshold << std::endl;
	std::cout << "Workload monitor threshold: " << monitor << std::endl;
	
	const char* file_name = strrchr(filename, '/');
	if (file_name != nullptr) {
		file_name++;
	} else {
		file_name = filename;
	}

	std::string time_str(timeString.data(), 10);

#ifdef CDF
    cout << "using CDF..." << endl;
	std::string cdf_filename(std::string(file_name) + "_beProNoBF_fastCDC_cdf_" + time_str + ".csv");
	std::ofstream cdf_file(cdf_filename, std::ios::out);
    cout << "the file of cdf is saved to: " << cdf_filename <<endl;
    cdf_file << "blockID," <<  "operate_type," << "ref_blockID," << "block_size," << "after_size,"<< std::endl;
#endif

	std::map<XXH64_hash_t, int> dedup;
	std::vector<std::pair<int, int>> request_results;
	SimDelta lsh(W, upperThreshold, monitor);
	
	uint64_t total = 0;
	// long long fp = 0, tp = 0, fn = 0, tn = 0;
	uint64_t readBlockTime = 0, dedupTime = 0;
	uint64_t deltaTime = 0,  selfTime = 0;
	uint64_t deltaReduce = 0, selfReduce = 0;
	uint64_t deltaCnt = 0, selfCnt = 0, dedupCnt = 0, insertCnt = 0;
	uint64_t requestTime = 0;
	int block_size = (int)BLOCK_SIZE;
	int aux_block_size = block_size;
	long long N = 0;
	uint64_t fileSize = 0;

	char compressed[2 * MaxSize];
	char delta_compressed[2 * MaxSize];

	gettimeofday(&total_time_s, NULL);

#ifdef FAST_CDC_CHUNINING
	std::vector<uint64_t> chunks_offset;
	fastcdc_chunking(chunks_offset, filename);
	N = chunks_offset.size() - 1;
	fileSize = chunks_offset[N];

	FILE* seq_file = fopen(filename, "rb");
	FILE* aux_file = fopen(filename, "rb");
	if (!seq_file || !aux_file) {
		std::cerr << "Error: Cannot open file for reading" << std::endl;
		return 1;
	}
	char block[MaxSize];
	char aux_block[MaxSize];
	// char *block = (char *)malloc(MaxSize);
	// char *aux_block = (char *)malloc(MaxSize);
#else
	File_OP file_t(filename);
	File_OP file_s(filename);

	N = file_t.getBlockNum();
	fileSize = file_t.getFileSize();
	char block[block_size];
	char aux_block[block_size];
	// char *block = (char *)malloc(block_size);
	// char *aux_block = (char *)malloc(block_size);
#endif
	std::cout << "Number of blocks in file: " << N << std::endl;

	for (int i = 0; i < N; ++i) {
		struct timeval start_time, end_time;
		// RECIPE r;
		gettimeofday(&start_time, NULL);
#ifdef FAST_CDC_CHUNINING
		block_size = static_cast<int>(chunks_offset[i+1] - chunks_offset[i]);
		if (fread(block, 1, block_size, seq_file) != static_cast<size_t>(block_size)) {
			std::cerr << "Warning: Failed to read block " << i << std::endl;
			continue;
		}
#else
		memcpy(block, file_t.nextBlock(), block_size);
#endif			
		gettimeofday(&end_time, NULL);
		readBlockTime += (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);
		
		gettimeofday(&start_time, NULL);
		XXH64_hash_t h = XXH64(block, block_size, 0);
		if (dedup.count(h)) { // deduplication
			dedupCnt += 1;
#ifdef CDF
            cdf_file << i << ",0," << dedup[h] << "," << block_size << ",0," << std::endl;
#endif
			continue;
		}

		dedup[h] = i;
		gettimeofday(&end_time, NULL);
		dedupTime += (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);
		lsh.currentBlockId = i;

		int dcomp_lsh_ref = -1;
		int tag = -1;

		gettimeofday(&request_time_s, NULL);
		dcomp_lsh_ref = lsh.request(reinterpret_cast<unsigned char*>(block), tag, block_size);

		request_results.push_back(std::make_pair(i, dcomp_lsh_ref));

		if (tag <= insertThreshold) {	// insert threshold 4
			lsh.insert(i);
		}
		gettimeofday(&request_time_e, NULL);
		requestTime += (request_time_e.tv_sec - request_time_s.tv_sec) * 1000000 + 
						(request_time_e.tv_usec - request_time_s.tv_usec);
		// f.recipe_insert(r);

		if (i % 5000 == 0) {
			std::cerr << i << "/" << N << "\r" << std::flush;
		}
	}
	// f.recipe_write();
#ifdef FAST_CDC_CHUNINING
	fclose(seq_file);
#endif
	std::cout << std::endl;
	
	std::cout << "start compression..." << std::endl;
    int i_comp = 0, size_comp = request_results.size();
    for (auto result: request_results){
		struct timeval start_time, end_time;
		int comp_self = INF, dcomp_lsh = INF;
        long long tempself = 0, tempdelta = 0;

#ifdef FAST_CDC_CHUNINING
		if (result.second != -1){
			aux_block_size = chunks_offset[result.second + 1] - chunks_offset[result.second];
			fseeko64(aux_file, chunks_offset[result.second], SEEK_SET);
			fread(aux_block, 1, aux_block_size, aux_file);
		}
		block_size = chunks_offset[result.first + 1] - chunks_offset[result.first];
		fseeko64(aux_file, chunks_offset[result.first], SEEK_SET);
		fread(block, 1, block_size, aux_file);
#else
		// int block_size = block_size;
		memcpy(block, file_s.getBlockFromSeek(result.first), block_size);
		memcpy(aux_block, file_s.getBlockFromSeek(result.second), aux_block_size);
#endif

		gettimeofday(&start_time, NULL);
		comp_self = LZ4_compress_default(block, compressed, block_size, 2 * block_size);
		gettimeofday(&end_time, NULL);
		tempself = (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);

        if (result.second != -1){
			gettimeofday(&start_time, NULL);
			dcomp_lsh = xdelta3_compress(block, block_size, aux_block, aux_block_size, delta_compressed, 1);
			gettimeofday(&end_time, NULL);
			tempdelta = (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);
        }

		if (min(comp_self, block_size) > dcomp_lsh) { // delta compress
			total += dcomp_lsh;
			deltaTime += tempdelta;
			deltaReduce += (block_size - dcomp_lsh);
			deltaCnt += 1;
#ifdef CDF
            cdf_file << result.first << ",1," << result.second << "," << block_size << "," << dcomp_lsh << "," << std::endl;
#endif
		}else if(comp_self < block_size){    // self compress
				total += comp_self;
				selfTime += tempself;
				selfReduce += (block_size - comp_self);
				selfCnt += 1;
#ifdef CDF
                cdf_file << result.first << ",-1," << result.first << "," << block_size << "," << comp_self << "," << std::endl;
#endif
        }else{ // no compress
				total += block_size;
#ifdef CDF
                cdf_file << result.first << ",-1," << result.first << "," << block_size << "," << block_size << "," << std::endl;
#endif
        }
        if (i_comp++ % 5000 == 0) {
			// fprintf(stderr, "%d/%lld\t\t%d/%d\r", i, N, lsh.getRebuildMonitor1(), lsh.getRebuildMonitor2());
			std::cerr << i_comp << "/" << size_comp << "\r" << std::flush;
		}
    }
	std::cout << std::endl;
#ifdef FAST_CDC_CHUNINING
	fclose(aux_file);
#endif

	std::cout << "SimDelta" << endl;
	gettimeofday(&total_time_e, NULL);
	long long total_time = (total_time_e.tv_sec - total_time_s.tv_sec) * 1000000 + (total_time_e.tv_usec - total_time_s.tv_usec);
	insertCnt = lsh.insertCnt;

	std::cout << "Total time(us): " << total_time <<"us" << endl;
	std::cout << "Total time: " << (total_time_e.tv_sec - total_time_s.tv_sec) << "s "
							<< (total_time_e.tv_usec - total_time_s.tv_usec) / 1000 << "ms "
							<< (total_time_e.tv_usec - total_time_s.tv_usec) % 1000 << "us " << endl;
	std::cout << "The Number of Blocks : " << N << "\tRequest Time : " << requestTime / 1000000  << "s "
                                                                << requestTime % 1000000 / 1000 << "ms " 
                                                                << requestTime % 1000 << "us" << endl;
    std::cout << "Read Blocks Time : " << readBlockTime / 1000000  << "s "
                                << readBlockTime % 1000000 / 1000 << "ms " 
                                << readBlockTime % 1000 << "us" << endl;
    std::cout << "Dedup Time : " << dedupTime / 1000000  << "s "
                            << dedupTime % 1000000 / 1000 << "ms " 
                            << dedupTime % 1000 << "us" << endl;

	std::cout << "Trace: " << argv[1] << std::endl;
	std::cout << "Method: SimDelta, W = " << W << ", lowerThreshold = " << lowerThreshold
			  << ", insertThreshold = " << insertThreshold << ", upperThreshold = " << upperThreshold << std::endl;
	const double dataReductionRatio = (static_cast<double>(total) * 100.0) / fileSize;
	std::cout << "Final size: " << total << "/" << fileSize << " (" 
			  << std::fixed << std::setprecision(2) << dataReductionRatio << "%) ("
			  << (100.0 / dataReductionRatio) << "x)" << std::endl;

	// cout << "fn : " << fn << " fp : " << fp << " tp : " << tp << " tn : " << tn << endl;

	std::cout << "Delta Time : " << deltaTime / 1000000  << "s "
                            << deltaTime % 1000000 / 1000 << "ms " 
                            << deltaTime % 1000 << "us";
    std::cout << "\tSelf Time : " << selfTime / 1000000  << "s "
                            << selfTime % 1000000 / 1000 << "ms " 
                            << selfTime % 1000 << "us" << endl;

	std::cout << "Delta size: " << deltaReduce << "\tSelf size: " << selfReduce << std::endl;
	std::cout << "Delta count: " << deltaCnt << "\tSelf count: " << selfCnt << std::endl;
	std::cout << "Dedup count: " << dedupCnt << "\tInsert SF count: " << insertCnt << std::endl;

	lsh.calMemory();

	const long long non_dedup_blocks = N - dedupCnt;
	if (non_dedup_blocks > 0) {
		std::cout << "DRR: " << (100.0 / dataReductionRatio) << "\tDCE: ";
		if (deltaCnt > 0) {
			std::cout << (static_cast<double>(deltaReduce) / deltaCnt);
		} else {
			std::cout << "0";
		}
		std::cout << "\tSRC: " << (static_cast<double>(deltaCnt) / non_dedup_blocks) << std::endl;
		std::cout << "AFT: " << (static_cast<double>(lsh.getFeatureTime()) / non_dedup_blocks)
				  << "\tAIT: " << (static_cast<double>(lsh.getIndexingTime()) / non_dedup_blocks);
		if (deltaCnt > 0) {
			std::cout << "\tADT: " << (static_cast<double>(deltaTime) / deltaCnt) << std::endl;
		} else {
			std::cout << "\tADT: 0" << std::endl;
		}
	}
	
	const uint64_t total_processing_time = lsh.getFeatureTime() + lsh.getIndexingTime() + 
										   deltaTime + readBlockTime + dedupTime;
	if (total_processing_time > 0) {
		std::cout << "FME: " << (static_cast<double>(lsh.getMemoryOverhead()) / fileSize)
				  << "\tThroughput: " << (static_cast<double>(fileSize) / total_processing_time) << std::endl;
	}

#ifdef CDF
    cdf_file.close();
#endif

#ifdef FAST_CDC_CHUNINING
	const char *result_name = "_beProNoBF_CDC_result.csv";
#else
	const char *result_name = "_beProNoBF_result.csv";
#endif
	std::string result_filename(std::string(file_name) + result_name + time_str + ".csv");

    std::ofstream result_file(result_filename, std::ios::out);
    cout << "the request_results of ref block is saved to: " << result_filename <<endl;
	result_file << "blockID" << ",block_size" << ",ref_blockID" << ",ref_block_size" << "," << std::endl;
    for (const auto& result : request_results) {
		if (result.second != -1){
        	result_file << result.first << "," << chunks_offset[result.first +1] - chunks_offset[result.first] << "," <<result.second <<","<< chunks_offset[result.second +1] - chunks_offset[result.second] << "," <<std::endl;
		}else{
			result_file << result.first << "," << chunks_offset[result.first +1] - chunks_offset[result.first] << "," << result.second <<",0," <<std::endl;
		}
    }
    result_file.close();
    std::cout << "results save successed!" << std::endl;

	GetNowTime(timeString);
	std::cout << timeString.data() << std::endl;
	
	return 0;
}
