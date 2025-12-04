#include <iostream>
#include <fstream>
#include <vector>
#include <set>
#include <bitset>
#include <map>
#include <cmath>
#include <algorithm>
#include <mutex>
#include <cstring>
#include <iomanip>
#include "best-fit.h"
#include "util/lz4.c"
extern "C" {
	#include "util/xdelta3/xdelta3.c"
}
#include "util/tools.h"

#define INF 987654321
// #define USE_MEMORY
#define FAST_CDC_CHUNINING

const int num_Threads = 30;

std::mutex mtx;

struct BRUTE_PARAMS {
    char* file_name;
#ifdef USE_MEMORY
    std::vector<std::array<char, BLOCK_SIZE>>* blocks;
#endif
	// char *current_block;
	// int current_block_size;
    int thread_num;
    int num_threads;
	std::vector<std::pair<int, std::vector<int>>> *request_results;
    int min_size = INF;
    int dcomp_lsh_ref = -1;
	std::vector<uint64_t> *chunks_offset;
	uint64_t* total;
	uint64_t* selfReduce;
	uint64_t* selfCnt;
	uint64_t* deltaReduce;
	uint64_t* deltaCnt;

};

// 执行xdelta的函数，带有多个参数
void xdelta_exe(BRUTE_PARAMS& brute_params, std::ofstream& bestFitBlocks) {
    char* file_name = brute_params.file_name;
#ifdef USE_MEMORY
    std::vector<std::array<char, BLOCK_SIZE>>* blocks = brute_params.blocks;
#endif

    // char *current_block = brute_params.current_block;
	// int current_block_size = brute_params.current_block_size;
    int thread_num = brute_params.thread_num;
    int num_threads = brute_params.num_threads;
    std::vector<std::pair<int, std::vector<int>>> *request_results = brute_params.request_results;
	std::vector<uint64_t> *chunks_offset = brute_params.chunks_offset;
	uint64_t* total = brute_params.total;
	uint64_t* selfReduce = brute_params.selfReduce;
	uint64_t* selfCnt = brute_params.selfCnt;
	uint64_t* deltaReduce = brute_params.deltaReduce;
	uint64_t* deltaCnt = brute_params.deltaCnt;
	// int *best_block = brute_params.best_block;
	// int *after_size = brute_params.after_size;
	std::cout << "thread : " << thread_num << " strats..." << std::endl; 

    int request_results_size = (*request_results).size();

#ifdef FAST_CDC_CHUNINING
	FILE *aux_file = fopen(file_name, "r+");
#else
    File_OP file_s(file_name);
#endif
	char current_block[MaxSize];
	int current_block_size = (int)BLOCK_SIZE;

    char aux_block[MaxSize];
	int aux_block_size = (int)BLOCK_SIZE;

	char compressed[2 * MaxSize];
	char delta_compressed[2 * MaxSize];

	int total_process = 0;
	for(int i = thread_num; i < request_results_size; i += num_threads){
		int comp_self = INF, dcomp_lsh = INF, dcomp_minSize = INF;
    	int referenceBlock = -1;

		int current_block_id = (*request_results)[i].first;

		// std::cout << "thread : "<< thread_num << " current_block_id : " <<  current_block_id << std::endl;
#ifdef FAST_CDC_CHUNINING
		current_block_size = (*chunks_offset)[current_block_id+1] - (*chunks_offset)[current_block_id];
		fseeko64(aux_file, (*chunks_offset)[current_block_id], SEEK_SET);
		fread(current_block, 1, current_block_size, aux_file);
#else
		memcpy(current_block, file_s.getBlockFromSeek(current_block_id), current_block_size);
#endif

		comp_self = LZ4_compress_default(current_block, compressed, current_block_size, 2 * current_block_size);

		if (!((*request_results)[i].second.empty())){
			for(auto aux_block_id: (*request_results)[i].second){
#ifdef FAST_CDC_CHUNINING
				aux_block_size = (*chunks_offset)[aux_block_id + 1] - (*chunks_offset)[aux_block_id];
				fseeko64(aux_file, (*chunks_offset)[aux_block_id], SEEK_SET);
				fread(aux_block, 1, aux_block_size, aux_file);
#else
				memcpy(aux_block, file_s.getBlockFromSeek(aux_block_id), aux_block_size);
#endif
				dcomp_lsh = xdelta3_compress(current_block, current_block_size, aux_block, aux_block_size, delta_compressed, 1);
				if (dcomp_lsh < dcomp_minSize){
					dcomp_minSize = dcomp_lsh;
					referenceBlock = aux_block_id;
				}
			}
		}
		mtx.lock();  // 手动加锁
		if (min(comp_self, current_block_size) > dcomp_minSize){
			bestFitBlocks << current_block_id << ",1," << referenceBlock << "," << current_block_size << "," << dcomp_minSize << "," << std::endl;
			(*total) += dcomp_minSize;
			(*deltaReduce) += (current_block_size - dcomp_minSize);
			(*deltaCnt)++;
			// after_size[current_block_id] = dcomp_minSize;
			// best_block[current_block_id] = referenceBlock;
		}else{
			bestFitBlocks << current_block_id << ",-1," << current_block_id << "," << current_block_size << "," << min(comp_self, current_block_size) << "," << std::endl;
			(*total) += comp_self;
			(*selfReduce) += (current_block_size - comp_self);
			(*selfCnt)++;
			// after_size[current_block_id] = min(comp_self, current_block_size);
			// best_block[current_block_id] = current_block_id;
		}
		mtx.unlock();  // 手动加锁

		if (total_process++ % 1000 == 0) {
			std::cerr << "thread : " << thread_num << "\tfinishes : " << total_process << "/" << request_results_size << "/" << num_threads << "\r" << std::endl;
		}

	}
#ifdef FAST_CDC_CHUNINING
	fclose(aux_file);
#endif
}

int main(int argc, char* argv[]) {
	if (argc != 4) {
		std::cerr << "Usage: ./BruteSimDelta [input_file] [window_size] [feature_Num]\n";
		std::cerr << "This method reads blocks from hardware one by one\n";
		return 1;
	}
	
	std::cout << "---------------------Test BruteSimDelta-------------------------------" << std::endl;
	std::cout << "This method reads blocks from hardware one by one" << std::endl;

	std::array<char, 100> timeString;
	GetNowTime(timeString);
	std::cout << timeString.data() << std::endl;
	struct timeval total_time_s, total_time_e;
	struct timeval request_time_s, request_time_e;
	
	const char* filename = argv[1];
	const int W = atoi(argv[2]);
	const int feature_Num = atoi(argv[3]);

	std::cout << "Input file: " << filename << std::endl;
	std::cout << "Window size: " << W << std::endl;
	std::cout << "Feature number: " << feature_Num << std::endl;
	std::cout << "Number of threads: " << num_Threads << std::endl;

	const char* file_name = strrchr(filename, '/');
	if (file_name != nullptr) {
		file_name++;
	} else {
		file_name = filename;
	}

    // 将 vector 写入文件
	std::string time_str(timeString.data(), 10);
    // std::ofstream bestFitResults("brute_" + std::string(file_name) + "_fastCDC_best_fit_results_" + time_str + ".csv");
	// bestFitResults << "blockID," <<"operate_type," << "ref_blockIDs," << std::endl;
    // std::cout << "best_fit results have been saved to file, dedup is itself, delta is the candidate blocks, other is -1.\n";	// 候选块的结果

    std::ofstream bestFitBlocks("brute_" + std::string(file_name) + "_fastCDC_best_fit_blocks_" + time_str + ".csv");
	bestFitBlocks << "blockID,"  << "operate_type," << "ref_blockIDs," << "block_size,"<< "after_size," << std::endl;
    std::cout << "best_fit blocks have been saved to file, dedup is itself, delta is the result blocks, others is -1.\n"; // 最终的基块

	std::map<XXH64_hash_t, int> dedup;
	std::vector<std::pair<int, std::vector<int>>> request_results;
	BruteSimDelta lsh(W, feature_Num);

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
	if (!seq_file) {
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
	std::cout << "the number of the blocks of the file is: " << N << std::endl;

#ifdef USE_MEMORY
    std::vector<std::array<char,BLOCK_SIZE>> blocks;
#endif

	// int best_block[N];
	// int after_size[N];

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
#ifdef USE_MEMORY
        blocks.push_back(block);
#endif
		gettimeofday(&end_time, NULL);
		readBlockTime += (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);
		
		gettimeofday(&start_time, NULL);
		XXH64_hash_t h = XXH64(block, block_size, 0);
		if (dedup.count(h)) { // deduplication
			dedupCnt += 1;
            // bestFitResults << i << ",0," << dedup[h] <<"," << std::endl;
            bestFitBlocks << i <<",0," << dedup[h] <<"," << block_size << ",0," << std::endl;
			// best_block[i] = dedup[h];
			// after_size[i] = 0;
			continue;
		}

		dedup[h] = i;
		gettimeofday(&end_time, NULL);
		dedupTime += (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);

		int dcomp_lsh = INF, dcomp_lsh_ref = -1;
		int tag = -1;
		gettimeofday(&request_time_s, NULL);

		std::vector<int> all_results = lsh.request(reinterpret_cast<unsigned char*>(block), tag, block_size);
		request_results.push_back(std::make_pair(i, all_results));
        
		if (all_results.empty()){
            dcomp_lsh_ref = -1;
            // bestFitResults << i << ",-1," << i << "," << std::endl;   // others
        }else{
            // bestFitResults << i << ",1,";
            // for (const auto& element : all_results) {
            //     bestFitResults << element << ",";
            // }
            // bestFitResults << std::endl;
			;
        }

// 		long long tempdelta = 0;
// 		if (dcomp_lsh_ref != -1) {	// lowerthreshold 2
// 			gettimeofday(&start_time, NULL);

//             std::vector<std::thread> threads;
//             BRUTE_PARAMS brute_params[num_Threads];
//             for (int j = 0; j < num_Threads; j++){
//                 brute_params[j].file_name = filename;
// #ifdef USE_MEMORY
//                 brute_params[j].blocks = &blocks;
// #endif
//                 brute_params[j].current_block = block;
//                 brute_params[j].thread_num = j;
//                 brute_params[j].num_threads = num_Threads;
//                 brute_params[j].all_results = all_results;

//                 threads.emplace_back(xdelta_exe, ref(brute_params[j]));
//             }
//             for (auto& thread : threads){
//                 thread.join();
//             }
//             for (int j = 0; j < num_Threads; j++){
//                 if (dcomp_lsh > brute_params[j].min_size){
//                     dcomp_lsh = brute_params[j].min_size;
//                     dcomp_lsh_ref = brute_params[j].dcomp_lsh_ref;
//                 }
//             }

// 			gettimeofday(&end_time, NULL);
// 			tempdelta = (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);
// 		}

// 		if (min(comp_self, BLOCK_SIZE) > dcomp_lsh) { // delta compress
// 			total += dcomp_lsh;
// 			deltaTime += tempdelta;
// 			deltaReduce += (BLOCK_SIZE - dcomp_lsh);
// 			deltaCnt += 1;
//             bestFitResults << "1 " << dcomp_lsh_ref << std::endl;
// 		}
// 		else {
// 			if (comp_self < BLOCK_SIZE) { // self compress
// 				total += comp_self;
// 				selfTime += tempself;
// 				selfReduce += (BLOCK_SIZE - comp_self);
// 				selfCnt += 1;
// 			}
// 			else { // no compress
// 				total += BLOCK_SIZE;
// 			}
//             bestFitResults << "2 " << std::endl;
// 		}

        lsh.insert(i);
        insertCnt++;

		gettimeofday(&request_time_e, NULL);
		requestTime += (request_time_e.tv_sec - request_time_s.tv_sec) * 1000000 + (request_time_e.tv_usec - request_time_s.tv_usec);

		if (i % 100 == 0) {
			fprintf(stderr, "%d/%lld\r", i, N);
		}
	}
	std::cout << std::endl;
	fclose(seq_file);
    // bestFitResults.close();

std::cout << "start compression..." << std::endl;
	struct timeval start_time, end_time;
	gettimeofday(&start_time, NULL);

	std::vector<std::thread> threads;
	BRUTE_PARAMS brute_params[num_Threads];
	for (int j = 0; j < num_Threads; j++){
		brute_params[j].file_name = filename;
		brute_params[j].thread_num = j;
		brute_params[j].num_threads = num_Threads;
		brute_params[j].request_results = &request_results;
		brute_params[j].chunks_offset = &chunks_offset;
		brute_params[j].total = &total;
		brute_params[j].selfReduce = &selfReduce;
		brute_params[j].deltaReduce = &deltaReduce;
		brute_params[j].selfCnt = &selfCnt;
		brute_params[j].deltaCnt = &deltaCnt;
		// brute_params[j].best_block = best_block;
		// brute_params[j].after_size = after_size;

		threads.emplace_back(xdelta_exe, ref(brute_params[j]), std::ref(bestFitBlocks));
	}
	for (auto& thread : threads){
		thread.join();
	}
	gettimeofday(&end_time, NULL);
	deltaTime += (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);

	// for (int i = 0; i < N; i++){
	// 	block_size = chunks_offset[i+1] - chunks_offset[i];
	// 	if (after_size[i] == 0){
	// 		// bestFitBlocks << i << ",0," << best_block[i] << "," << block_size <<",0," <<std::endl;
	// 		;
	// 	}else if(best_block[i] == i){
	// 		// bestFitBlocks << i << ",-1," << best_block[i] << "," << block_size << after_size[i] << "," << std::endl;
	// 		total += after_size[i];
	// 		selfReduce += block_size - after_size[i];
	// 		selfCnt++;
	// 	}else{
	// 		// bestFitBlocks << i << ",1," << best_block[i] << "," << block_size << after_size[i] << "," << std::endl;
	// 		total += after_size[i];
	// 		deltaReduce += block_size - after_size[i];
	// 		deltaCnt++;
	// 	}
	// }
	bestFitBlocks.close();

//     int i_comp = 0, size_comp = request_results.size();
//     for (auto result: request_results){
// 		struct timeval start_time, end_time;
// 		int comp_self = INF, dcomp_lsh = INF;
//         long long tempself = 0, tempdelta = 0;

// #ifdef FAST_CDC_CHUNINING
// 		block_size = chunks_offset[result.first + 1] - chunks_offset[result.first];
// 		fseeko64(aux_file, chunks_offset[result.first], SEEK_SET);
// 		fread(block, 1, block_size, aux_file);
// #else
// 		// int block_size = block_size;
// 		memcpy(block, file_s.getBlockFromSeek(result.first), block_size);
// #endif

// 		gettimeofday(&start_time, NULL);
// 		comp_self = LZ4_compress_default(block, compressed, block_size, 2 * block_size);
// 		gettimeofday(&end_time, NULL);

// 		tempself = (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);

// 		for (int j = 0; j < num_Threads; j++){
// 			if (dcomp_lsh > brute_params[j].min_size){
// 				dcomp_lsh = brute_params[j].min_size;
// 				dcomp_lsh_ref = brute_params[j].dcomp_lsh_ref;
// 			}
// 		}

// 		gettimeofday(&end_time, NULL);
// 		tempdelta = (end_time.tv_sec - start_time.tv_sec) * 1000000 + (end_time.tv_usec - start_time.tv_usec);

// 		if (min(comp_self, block_size) > dcomp_lsh) { // delta compress
// 			total += dcomp_lsh;
// 			deltaTime += tempdelta;
// 			deltaReduce += (block_size - dcomp_lsh);
// 			deltaCnt += 1;
//             #ifdef CDF
//             cdf_file << "N-Trans," << (double)dcomp_lsh / block_size << "," << result.second << std::endl;
//             #endif
// 		}else if(comp_self < block_size){    // self compress
//             total += comp_self;
//             selfTime += tempself;
//             selfReduce += (block_size - comp_self);
//             selfCnt += 1;
//             #ifdef CDF
//             cdf_file << "N-Trans," << (double)comp_self / block_size << "," << -2 << std::endl;
//             #endif
//         }else{ // no compress
//             total += block_size;
//             #ifdef CDF
//             cdf_file << "N-Trans," << 1.0 << "," << -3 << std::endl;
//             #endif
//         }

//         if (i_comp++ % 1000 == 0) {
// 			// fprintf(stderr, "%d/%lld\t\t%d/%d\r", i, N, lsh.getRebuildMonitor1(), lsh.getRebuildMonitor2());
// 			std::cerr << i_comp << "/" << size_comp << "\r" << std::flush;
// 		}
//     }
//     std::cout << std::endl;    
// 		fclose(aux_file);



	cout << "BruteSimDelta" << endl;
	gettimeofday(&total_time_e, NULL);
	long long total_time = (total_time_e.tv_sec - total_time_s.tv_sec) * 1000000 + (total_time_e.tv_usec - total_time_s.tv_usec);
	// insertCnt = lsh.insertCnt;

    // cout << "Write best-fit to file..." << endl;

	cout << "Total time(us): " << total_time <<"us" << endl;
	cout << "Total time: " << (total_time_e.tv_sec - total_time_s.tv_sec) << "s "
							<< (total_time_e.tv_usec - total_time_s.tv_usec) / 1000 << "ms "
							<< (total_time_e.tv_usec - total_time_s.tv_usec) % 1000 << "us " << endl;

	cout << "The Number of Blocks : " << N 
		<< "\tRequest Time : " << requestTime / 1000000  << "s "
                            << requestTime % 1000000 / 1000 << "ms " 
                            << requestTime % 1000 << "us" << endl;
    cout << "Read Blocks Time : " << readBlockTime / 1000000  << "s "
                                << readBlockTime % 1000000 / 1000 << "ms " 
                                << readBlockTime % 1000 << "us" << endl;
    cout << "Dedup Time : " << dedupTime / 1000000  << "s "
                            << dedupTime % 1000000 / 1000 << "ms " 
                            << dedupTime % 1000 << "us" << endl;

	std::cout << "Trace: " << argv[1] << std::endl;
	std::cout << "Method: BruteSimDelta_test, W = " << W << ", feature_Num = " << feature_Num << std::endl;
	const double drr = (static_cast<double>(total) * 100.0) / fileSize;
	std::cout << "Final size: " << total << "/" << fileSize << " (" 
			  << std::fixed << std::setprecision(2) << drr << "%) ("
			  << (100.0 / drr) << "x)" << std::endl;

	// cout << "fn : " << fn << " fp : " << fp << " tp : " << tp << " tn : " << tn << endl;

	cout << "Delta Time : " << deltaTime / 1000000  << "s "
                            << deltaTime % 1000000 / 1000 << "ms " 
                            << deltaTime % 1000 << "us";
    cout << "\tSelf Time : " << selfTime / 1000000  << "s "
                            << selfTime % 1000000 / 1000 << "ms " 
                            << selfTime % 1000 << "us" << endl;

	std::cout << "Delta size: " << deltaReduce << "\tSelf size: " << selfReduce << std::endl;
	std::cout << "Delta count: " << deltaCnt << "\tSelf count: " << selfCnt << std::endl;
	std::cout << "Dedup count: " << dedupCnt << "\tInsert SF count: " << insertCnt << std::endl;
	
	lsh.calMemory();
	GetNowTime(timeString);
	std::cout << timeString.data() << std::endl;
	
	return 0;
}
