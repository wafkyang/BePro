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
#define CDF
#define FAST_CDC_CHUNINING

int main(int argc, char* argv[]) {
	if (argc != 7) {
		std::cerr << "Usage: ./simDelta [input_file] [window_size] [lowerThreshold] [insertThreshold] [upperThreshold] [monitor]\n";
		std::cerr << "Example: ./simDelta /dir/data 32 2 4 5 1024\n";
		std::cerr << "This method reads blocks from hardware one by one\n";
		#ifdef USE_SEARCH_SIZE
		std::cout << "Using search size" << std::endl;
		#endif
		return 1;
	}
	
	std::cout << "---------------------BePro-------------------------------" << std::endl;
	std::cout << "This method reads blocks from hardware one by one" << std::endl;

	std::array<char, 100> timeString;
	GetNowTime(timeString);
	std::cout << timeString.data() << std::endl;
	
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
		file_name++;  // Skip the '/'
	} else {
		file_name = filename;
	}

	const std::string time_str(timeString.data(), 10);

#ifdef CDF
	std::cout << "Using CDF..." << std::endl;
	const std::string cdf_filename(std::string(file_name) + "_bePro_fastCDC_cdf_" + time_str + ".csv");
	std::ofstream cdf_file(cdf_filename, std::ios::out);
	if (!cdf_file.is_open()) {
		std::cerr << "Error: Cannot open CDF file for writing" << std::endl;
		return 1;
	}
	std::cout << "CDF file saved to: " << cdf_filename << std::endl;
	cdf_file << "blockID,operate_type,ref_blockID,block_size,after_size" << std::endl;
#endif

	std::map<XXH64_hash_t, int> dedup;
	std::vector<std::pair<int, int>> request_results;
	SimDelta lsh(W, upperThreshold, monitor);
	
	uint64_t total = 0;
	uint64_t readBlockTime = 0, dedupTime = 0;
	uint64_t deltaTime = 0, selfTime = 0;
	uint64_t deltaSize = 0, selfSize = 0;
	uint64_t dedupReduce = 0, deltaReduce = 0, selfReduce = 0;
	uint64_t deltaCnt = 0, selfCnt = 0, dedupCnt = 0, insertCnt = 0;
	uint64_t requestTime = 0;
	int block_size = static_cast<int>(BLOCK_SIZE);
	int aux_block_size = block_size;
	long long N = 0;
	uint64_t fileSize = 0;

	char compressed[2 * MaxSize];
	char delta_compressed[2 * MaxSize];

	gettimeofday(&total_time_s, NULL);

#ifdef FAST_CDC_CHUNINING
	std::vector<uint64_t> chunks_offset;
	fastcdc_chunking(chunks_offset, const_cast<char*>(filename));
	N = chunks_offset.size() - 1;
	if (N <= 0) {
		std::cerr << "Error: No chunks found in file" << std::endl;
		return 1;
	}
	fileSize = chunks_offset[N];

	FILE* seq_file = fopen(filename, "rb");
	FILE* aux_file = fopen(filename, "rb");
	if (!seq_file || !aux_file) {
		std::cerr << "Error: Cannot open file for reading" << std::endl;
		return 1;
	}
	char block[MaxSize];
	char aux_block[MaxSize];
#else
	File_OP file_t(const_cast<char*>(filename));
	File_OP file_s(const_cast<char*>(filename));

	N = file_t.getBlockNum();
	fileSize = file_t.getFileSize();
	char block[block_size];
	char aux_block[block_size];
#endif
	std::cout << "Number of blocks in file: " << N << std::endl;

	for (int i = 0; i < N; ++i) {
		struct timeval start_time, end_time;
		
		// Read block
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
		
		// Deduplication check
		gettimeofday(&start_time, NULL);
		XXH64_hash_t h = XXH64(block, block_size, 0);
		if (dedup.count(h)) {  // Deduplication
			dedupCnt++;
			dedupReduce += block_size;
			#ifdef CDF
			cdf_file << i << ",0," << dedup[h] << "," << block_size << ",0" << std::endl;
			#endif
			continue;
		}

		dedup[h] = i;
		gettimeofday(&end_time, NULL);
		dedupTime += (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);
		
		lsh.currentBlockId = i;

		// Request similar block
		int dcomp_lsh_ref = -1;
		int tag = -1;

		gettimeofday(&request_time_s, NULL);
		dcomp_lsh_ref = lsh.request(reinterpret_cast<unsigned char*>(block), tag, block_size);

		if (tag >= lowerThreshold) {
			request_results.push_back(std::make_pair(i, dcomp_lsh_ref));
		} else {
			request_results.push_back(std::make_pair(i, -1));
		}

		if (tag <= insertThreshold) {
			lsh.insert(i);
		}
		gettimeofday(&request_time_e, NULL);
		requestTime += (request_time_e.tv_sec - request_time_s.tv_sec) * 1000000 + 
					   (request_time_e.tv_usec - request_time_s.tv_usec);

		if (i % 5000 == 0) {
			std::cerr << i << "/" << N << "\r" << std::flush;
		}
	}
#ifdef FAST_CDC_CHUNINING
	fclose(seq_file);
#endif
	std::cout << std::endl;
	
	std::cout << "Starting compression..." << std::endl;
	int i_comp = 0;
	const size_t size_comp = request_results.size();
	
	for (const auto& result : request_results) {
		struct timeval start_time, end_time;
		int comp_self = INF, dcomp_lsh = INF;
		long long tempself = 0, tempdelta = 0;

		#ifdef FAST_CDC_CHUNINING
		if (result.second != -1) {
			aux_block_size = static_cast<int>(chunks_offset[result.second + 1] - chunks_offset[result.second]);
			fseeko64(aux_file, chunks_offset[result.second], SEEK_SET);
			if (fread(aux_block, 1, aux_block_size, aux_file) != static_cast<size_t>(aux_block_size)) {
				std::cerr << "Warning: Failed to read aux block " << result.second << std::endl;
			}
		}
		block_size = static_cast<int>(chunks_offset[result.first + 1] - chunks_offset[result.first]);
		fseeko64(aux_file, chunks_offset[result.first], SEEK_SET);
		if (fread(block, 1, block_size, aux_file) != static_cast<size_t>(block_size)) {
			std::cerr << "Warning: Failed to read block " << result.first << std::endl;
		}
		#else
		memcpy(block, file_s.getBlockFromSeek(result.first), block_size);
		if (result.second != -1) {
			memcpy(aux_block, file_s.getBlockFromSeek(result.second), aux_block_size);
		}
		#endif

		// Self compression
		gettimeofday(&start_time, NULL);
		comp_self = LZ4_compress_default(block, compressed, block_size, 2 * block_size);
		gettimeofday(&end_time, NULL);
		tempself = (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);

		// Delta compression
		if (result.second != -1) {
			gettimeofday(&start_time, NULL);
			dcomp_lsh = xdelta3_compress(block, block_size, aux_block, aux_block_size, delta_compressed, 1);
			gettimeofday(&end_time, NULL);
			tempdelta = (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);
		}

		// Choose best compression method
		const int min_comp_self = std::min(comp_self, block_size);
		if (min_comp_self > dcomp_lsh) {  // Delta compression is better
			total += dcomp_lsh;
			deltaTime += tempdelta;
			deltaReduce += (block_size - dcomp_lsh);
			deltaSize += block_size;
			deltaCnt++;
			#ifdef CDF
			cdf_file << result.first << ",1," << result.second << "," << block_size << "," << dcomp_lsh << std::endl;
			#endif
		} else if (comp_self < block_size) {  // Self compression is better
			total += comp_self;
			selfTime += tempself;
			selfReduce += (block_size - comp_self);
			selfSize += block_size;
			selfCnt++;
			#ifdef CDF
			cdf_file << result.first << ",-1," << result.first << "," << block_size << "," << comp_self << std::endl;
			#endif
		} else {  // No compression
			total += block_size;
			#ifdef CDF
			cdf_file << result.first << ",-1," << result.first << "," << block_size << "," << block_size << std::endl;
			#endif
		}
		
		if (i_comp++ % 5000 == 0) {
			std::cerr << i_comp << "/" << size_comp << "\r" << std::flush;
		}
	}
	std::cout << std::endl;
	#ifdef FAST_CDC_CHUNINING
	fclose(aux_file);
	#endif

	std::cout << "SimDelta" << std::endl;
	gettimeofday(&total_time_e, NULL);
	const long long total_time = (total_time_e.tv_sec - total_time_s.tv_sec) * 1000000 + 
								  (total_time_e.tv_usec - total_time_s.tv_usec);
	insertCnt = lsh.insertCnt;

	std::cout << "Total time(us): " << total_time << "us" << std::endl;
	std::cout << "Total time: " << (total_time_e.tv_sec - total_time_s.tv_sec) << "s "
			  << (total_time_e.tv_usec - total_time_s.tv_usec) / 1000 << "ms "
			  << (total_time_e.tv_usec - total_time_s.tv_usec) % 1000 << "us" << std::endl;
	std::cout << "Number of blocks: " << N << "\tRequest time: " << requestTime / 1000000 << "s "
			  << requestTime % 1000000 / 1000 << "ms " 
			  << requestTime % 1000 << "us" << std::endl;
	std::cout << "Read blocks time: " << readBlockTime / 1000000 << "s "
			  << readBlockTime % 1000000 / 1000 << "ms " 
			  << readBlockTime % 1000 << "us" << std::endl;
	std::cout << "Dedup time: " << dedupTime / 1000000 << "s "
			  << dedupTime % 1000000 / 1000 << "ms " 
			  << dedupTime % 1000 << "us" << std::endl;

	std::cout << "Trace: " << argv[1] << std::endl;
	std::cout << "Method: SimDelta, W = " << W << ", lowerThreshold = " << lowerThreshold
			  << ", insertThreshold = " << insertThreshold << ", upperThreshold = " << upperThreshold << std::endl;
	
	const double dataReductionRatio = (static_cast<double>(total) * 100.0) / fileSize;
	std::cout << "Final size: " << total << "/" << fileSize << " (" 
			  << std::fixed << std::setprecision(2) << dataReductionRatio << "%) ("
			  << (100.0 / dataReductionRatio) << "x)" << std::endl;

	std::cout << "Delta time: " << deltaTime / 1000000 << "s "
			  << deltaTime % 1000000 / 1000 << "ms " 
			  << deltaTime % 1000 << "us";
	std::cout << "\tSelf time: " << selfTime / 1000000 << "s "
			  << selfTime % 1000000 / 1000 << "ms " 
			  << selfTime % 1000 << "us" << std::endl;

	std::cout << "Dedup count: " << dedupCnt << "\tDedup size: " << dedupReduce 
			  << "\tDedup reduce: " << dedupReduce << std::endl;
	std::cout << "Delta count: " << deltaCnt << "\tDelta size: " << deltaSize 
			  << "\tDelta reduce: " << deltaReduce << std::endl;
	std::cout << "Self count: " << selfCnt << "\tSelf size: " << selfSize 
			  << "\tSelf reduce: " << selfReduce << std::endl;
	std::cout << "Insert SF count: " << insertCnt << std::endl;
	if (deltaCnt > 0) {
		std::cout << "Delta Compression Efficiency (DCE): " 
				  << (static_cast<double>(deltaReduce) / deltaCnt) << std::endl;
	}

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
	const char* result_name = "_bePro_CDC_result_";
	#else
	const char* result_name = "_bePro_result_";
	#endif
	const std::string result_filename(std::string(file_name) + result_name + time_str + ".csv");

	std::ofstream result_file(result_filename, std::ios::out);
	if (!result_file.is_open()) {
		std::cerr << "Error: Cannot open result file for writing" << std::endl;
		return 1;
	}
	std::cout << "Request results saved to: " << result_filename << std::endl;
	result_file << "blockID,block_size,ref_blockID,ref_block_size" << std::endl;
	
	#ifdef FAST_CDC_CHUNINING
	for (const auto& result : request_results) {
		if (result.second != -1) {
			result_file << result.first << "," 
						<< (chunks_offset[result.first + 1] - chunks_offset[result.first]) << ","
						<< result.second << ","
						<< (chunks_offset[result.second + 1] - chunks_offset[result.second]) << std::endl;
		} else {
			result_file << result.first << "," 
						<< (chunks_offset[result.first + 1] - chunks_offset[result.first]) << ","
						<< result.second << ",0" << std::endl;
		}
	}
	#else
	for (const auto& result : request_results) {
		result_file << result.first << "," << block_size << ","
					<< result.second << "," << (result.second != -1 ? block_size : 0) << std::endl;
	}
	#endif
	result_file.close();
	std::cout << "Results saved successfully!" << std::endl;

	GetNowTime(timeString);
	std::cout << timeString.data() << std::endl;
	
	return 0;
}
