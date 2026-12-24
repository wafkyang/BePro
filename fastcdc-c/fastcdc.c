#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "fastcdc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define STREAM_BUFFER_SIZE (16 * 1024 * 1024)

static double elapsed_seconds(const struct timespec* start, const struct timespec* end) {
    return (double)(end->tv_sec - start->tv_sec) +
           (double)(end->tv_nsec - start->tv_nsec) * 1e-9;
}

int main(int argc, char** argv) {
    if (argc < 2 || argc > 3) {
        fprintf(stderr, "Usage: %s <input_file> [method: 1=origin, 2=rolling2B, 3=normalized, 4=normalized2B]\n",
                argv[0]);
        return 1;
    }

    const char* file_path = argv[1];
    int method = NORMALIZED_CDC;
    if (argc == 3) {
        method = atoi(argv[2]);
    }

    FastCDCChunkFn chunking = fastcdc_get_chunker(method);
    if (chunking == NULL) {
        fprintf(stderr, "Error: Unsupported FastCDC method %d (expected 1..4)\n", method);
        return 1;
    }

    FILE* fp = fopen(file_path, "rb");
    if (fp == NULL) {
        perror("Failed to open input file");
        return 1;
    }

    unsigned char* buffer = (unsigned char*)malloc(STREAM_BUFFER_SIZE);
    if (buffer == NULL) {
        fprintf(stderr, "Error: Failed to allocate %d-byte stream buffer\n", STREAM_BUFFER_SIZE);
        fclose(fp);
        return 1;
    }

    fastCDC_init();

    size_t valid_bytes = fread(buffer, 1, STREAM_BUFFER_SIZE, fp);
    int eof_reached = feof(fp);
    size_t offset = 0;
    uint64_t chunk_num = 0;
    uint64_t small_chunk_num = 0;
    uint64_t total_bytes = 0;
    double chunk_time_s = 0.0;

    while (offset < valid_bytes) {
        if (!eof_reached && (valid_bytes - offset) < FASTCDC_MAX_SIZE) {
            size_t remaining = valid_bytes - offset;
            if (remaining > 0 && offset > 0) {
                memmove(buffer, buffer + offset, remaining);
            }
            size_t nread = fread(buffer + remaining, 1, STREAM_BUFFER_SIZE - remaining, fp);
            valid_bytes = remaining + nread;
            offset = 0;
            if (nread == 0) {
                eof_reached = 1;
            }
        }

        size_t avail = valid_bytes - offset;
        if (avail == 0) {
            break;
        }

        int slice_len = (avail > FASTCDC_MAX_SIZE) ? FASTCDC_MAX_SIZE : (int)avail;

        struct timespec t0, t1;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        int chunk_len = chunking(buffer + offset, slice_len);
        clock_gettime(CLOCK_MONOTONIC, &t1);

        if (chunk_len <= 0) {
            break;
        }

        chunk_time_s += elapsed_seconds(&t0, &t1);
        offset += (size_t)chunk_len;
        total_bytes += (uint64_t)chunk_len;
        chunk_num++;
        if (chunk_len <= 4096) {
            small_chunk_num++;
        }

        if (offset == valid_bytes && !eof_reached) {
            valid_bytes = fread(buffer, 1, STREAM_BUFFER_SIZE, fp);
            offset = 0;
            if (valid_bytes == 0) {
                eof_reached = 1;
            }
        }
    }

    printf("File: %s\n", file_path);
    printf("Total bytes: %llu\n", (unsigned long long)total_bytes);
    printf("Chunk count: %llu\n", (unsigned long long)chunk_num);
    printf("Small chunks (<=4KB): %llu\n", (unsigned long long)small_chunk_num);
    printf("Chunking time: %.6f s\n", chunk_time_s);

    free(buffer);
    fclose(fp);
    return 0;
}
