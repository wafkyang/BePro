#include "fastcdc.h"

// USE_CHUNKING_METHOD
#define USE_CHUNKING_METHOD 3

int main(int argc, char** argv) {
    // random file path 
    char* random_file_path = "/home/y50018108/datasets/scilab.zip";
    printf("the file is %s\n", random_file_path);

    // codes below are just for testing
    FILE *random_file;

    uint8_t SHA1_digest[20];
    uLong weakHash;
    size_t readStatus = 0;

    int chunk_num = 0, end = CacheSize - 1;
    unsigned char *fileCache = (char *)malloc(CacheSize);
    memset(fileCache, 0, sizeof(CacheSize));

    int offset = 0, chunkLength = 0, readFlag = 0;
    fastCDC_init();

    random_file = fopen(random_file_path, "r+");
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
            printf(stderr, "No implement other chunking method");
    }


    for (;;) {
        chunk_num += 1;

        gettimeofday(&tmStart, NULL);

        // original fastcdc
        chunkLength = chunking(fileCache + offset, CacheSize - offset + 1); 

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
    return 0;
}
