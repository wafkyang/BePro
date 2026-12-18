/**
 * FastCDC content-defined chunking implementation.
 *
 * References:
 *   Wen Xia et al., "FastCDC: a Fast and Efficient Content-Defined Chunking
 *   Approach for Data Deduplication", USENIX ATC'16, pp. 101-114.
 *   Wen Xia et al., "The Design of Fast Content-Defined Chunking for Data
 *   Deduplication based Storage Systems", IEEE TPDS, 2020.
 */

#ifndef FASTCDC_H
#define FASTCDC_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FASTCDC_SYMBOL_COUNT 256
#define FASTCDC_MIN_SIZE (8192 / 4)
#define FASTCDC_NORMALIZED_MIN_SIZE (6 * 1024)
#define FASTCDC_NORMALIZED_MID_SIZE (8 * 1024)
#define FASTCDC_MAX_SIZE (8192 * 4)

/* Backward-compatible size aliases */
#define MinSize FASTCDC_MIN_SIZE
#define MaxSize FASTCDC_MAX_SIZE

typedef enum FastCDCMethod {
    ORIGIN_CDC = 1,
    ROLLING_2Bytes = 2,
    NORMALIZED_CDC = 3,
    NORMALIZED_2Bytes = 4
} FastCDCMethod;

typedef int (*FastCDCChunkFn)(const unsigned char* data, int len);

extern const uint64_t GEARv2[FASTCDC_SYMBOL_COUNT];

void fastCDC_init(void);
FastCDCChunkFn fastcdc_get_chunker(int method);

int cdc_origin_64(const unsigned char* p, int n);
int rolling_data_2byes_64(const unsigned char* p, int n);
int normalized_chunking_64(const unsigned char* p, int n);
int normalized_chunking_2byes_64(const unsigned char* p, int n);

#ifdef __cplusplus
}
#endif

#endif /* FASTCDC_H */
