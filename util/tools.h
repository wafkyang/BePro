#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "fastcdc-c/fastcdc.h"

#ifndef BLOCK_SIZE
#define BLOCK_SIZE (8 * 1024)
#endif

#ifndef USE_CHUNKING_METHOD
#define USE_CHUNKING_METHOD NORMALIZED_CDC
#endif

namespace bepro {

struct FileCloser {
    void operator()(FILE* fp) const noexcept {
        if (fp != nullptr) {
            std::fclose(fp);
        }
    }
};

using UniqueFile = std::unique_ptr<FILE, FileCloser>;

inline UniqueFile openFileReadBinary(const char* filename) {
    return UniqueFile(std::fopen(filename, "rb"));
}

inline bool seekFileOffset(FILE* fp, uint64_t offset) {
    if (fp == nullptr) {
        return false;
    }
#if defined(_WIN32)
    return _fseeki64(fp, static_cast<__int64>(offset), SEEK_SET) == 0;
#else
    return fseeko(fp, static_cast<off_t>(offset), SEEK_SET) == 0;
#endif
}

inline int64_t getFileByteSize(FILE* fp) {
    if (fp == nullptr) {
        return -1;
    }
#if defined(_WIN32)
    if (_fseeki64(fp, 0, SEEK_END) != 0) {
        return -1;
    }
    const __int64 sz = _ftelli64(fp);
    _fseeki64(fp, 0, SEEK_SET);
    return static_cast<int64_t>(sz);
#else
    if (fseeko(fp, 0, SEEK_END) != 0) {
        return -1;
    }
    const off_t sz = ftello(fp);
    fseeko(fp, 0, SEEK_SET);
    return static_cast<int64_t>(sz);
#endif
}

inline uint64_t elapsedMicroseconds(std::chrono::steady_clock::time_point start,
                                    std::chrono::steady_clock::time_point end) {
    if (end <= start) {
        return 0;
    }
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(end - start).count());
}

inline std::string formatDuration(uint64_t total_us) {
    const uint64_t seconds = total_us / 1000000ULL;
    const uint64_t milliseconds = (total_us % 1000000ULL) / 1000ULL;
    const uint64_t microseconds = total_us % 1000ULL;
    std::ostringstream oss;
    oss << seconds << "s " << milliseconds << "ms " << microseconds << "us";
    return oss.str();
}

inline std::string extractBasename(const std::string& path) {
    const size_t pos = path.find_last_of("/\\");
    if (pos == std::string::npos) {
        return path;
    }
    return path.substr(pos + 1);
}

inline std::string getCurrentTimestamp() {
    const std::time_t now = std::time(nullptr);
    std::tm timeinfo{};
#if defined(_WIN32)
    localtime_s(&timeinfo, &now);
#else
    localtime_r(&now, &timeinfo);
#endif
    char buf[64];
    if (std::strftime(buf, sizeof(buf), "%Y-%m-%d_%H:%M:%S", &timeinfo) == 0) {
        return "0000-00-00_00:00:00";
    }
    return std::string(buf);
}

inline bool fixed_chunking(std::vector<uint64_t>& chunks_offsets,
                           const char* filename,
                           uint64_t block_size = BLOCK_SIZE) {
    chunks_offsets.clear();
    if (filename == nullptr || block_size == 0) {
        return false;
    }

    UniqueFile file = openFileReadBinary(filename);
    if (!file) {
        std::perror("Failed to open input file");
        return false;
    }

    const int64_t total_size = getFileByteSize(file.get());
    if (total_size < 0) {
        return false;
    }

    chunks_offsets.reserve(static_cast<size_t>(total_size / static_cast<int64_t>(block_size)) + 2);
    chunks_offsets.push_back(0);
    uint64_t offset = 0;
    const uint64_t u_total = static_cast<uint64_t>(total_size);
    while (offset < u_total) {
        const uint64_t next = std::min(offset + block_size, u_total);
        chunks_offsets.push_back(next);
        offset = next;
    }
    return true;
}

}  // namespace bepro

inline void GetNowTime(std::array<char, 100>& timeString) {
    const std::string ts = bepro::getCurrentTimestamp();
    std::snprintf(timeString.data(), timeString.size(), "%s", ts.c_str());
}

inline bool fastcdc_chunking(std::vector<uint64_t>& chunks_offsets,
                             const char* filename,
                             int method = USE_CHUNKING_METHOD) {
    chunks_offsets.clear();
    if (filename == nullptr) {
        return false;
    }

    FastCDCChunkFn chunker = fastcdc_get_chunker(method);
    if (chunker == nullptr) {
        std::cerr << "Error: Unsupported FastCDC chunking method: " << method << std::endl;
        return false;
    }

    bepro::UniqueFile file = bepro::openFileReadBinary(filename);
    if (!file) {
        std::perror("Failed to open input file");
        return false;
    }

    fastCDC_init();

    constexpr size_t kStreamBufferSize = 16 * 1024 * 1024;  // 16 MiB streaming buffer
    static_assert(kStreamBufferSize >= 2 * FASTCDC_MAX_SIZE,
                  "Stream buffer must hold at least two max-size chunks");

    std::vector<unsigned char> buffer(kStreamBufferSize);
    chunks_offsets.push_back(0);

    size_t valid_bytes = std::fread(buffer.data(), 1, buffer.size(), file.get());
    if (std::ferror(file.get())) {
        std::cerr << "Error: Failed while reading input file during FastCDC chunking" << std::endl;
        return false;
    }
    bool eof_reached = (valid_bytes < buffer.size());

    size_t offset = 0;
    uint64_t total_offset = 0;
    uint64_t chunk_num = 0;
    uint64_t small_chunk_num = 0;
    uint64_t chunking_time_us = 0;

    while (offset < valid_bytes) {
        if (!eof_reached && (valid_bytes - offset) < FASTCDC_MAX_SIZE) {
            const size_t remaining = valid_bytes - offset;
            if (remaining > 0 && offset > 0) {
                std::memmove(buffer.data(), buffer.data() + offset, remaining);
            }
            const size_t to_read = buffer.size() - remaining;
            const size_t nread = std::fread(buffer.data() + remaining, 1, to_read, file.get());
            if (std::ferror(file.get())) {
                std::cerr << "Error: Failed while refilling buffer during FastCDC chunking" << std::endl;
                return false;
            }
            valid_bytes = remaining + nread;
            offset = 0;
            if (nread < to_read) {
                eof_reached = true;
            }
        }

        const size_t available = valid_bytes - offset;
        if (available == 0) {
            break;
        }

        const int slice_len =
            static_cast<int>(std::min<size_t>(available, static_cast<size_t>(FASTCDC_MAX_SIZE)));

        const auto t0 = std::chrono::steady_clock::now();
        const int chunk_len = chunker(buffer.data() + offset, slice_len);
        const auto t1 = std::chrono::steady_clock::now();

        if (chunk_len <= 0 || static_cast<size_t>(chunk_len) > available) {
            std::cerr << "Error: Invalid FastCDC chunk length " << chunk_len << std::endl;
            return false;
        }

        chunking_time_us += bepro::elapsedMicroseconds(t0, t1);
        offset += static_cast<size_t>(chunk_len);
        total_offset += static_cast<uint64_t>(chunk_len);
        chunks_offsets.push_back(total_offset);
        chunk_num++;
        if (chunk_len <= 4096) {
            small_chunk_num++;
        }

        if (offset == valid_bytes && !eof_reached) {
            valid_bytes = std::fread(buffer.data(), 1, buffer.size(), file.get());
            if (std::ferror(file.get())) {
                std::cerr << "Error: Failed while reading next buffer during FastCDC chunking" << std::endl;
                return false;
            }
            offset = 0;
            if (valid_bytes < buffer.size()) {
                eof_reached = true;
            }
        }
    }

    std::cout << "FastCDC chunking finished: " << chunk_num << " chunks ("
              << small_chunk_num << " <= 4KB), total " << total_offset << " bytes, time "
              << bepro::formatDuration(chunking_time_us) << std::endl;
    return true;
}

class File_OP {
public:
    explicit File_OP(const char* file)
        : File_OP(file, 0, BLOCK_SIZE) {}

    File_OP(const char* file, int batch_nums, size_t block_size = BLOCK_SIZE)
        : file_name_(file != nullptr ? file : ""),
          block_size_(block_size > 0 ? block_size : BLOCK_SIZE),
          batch_nums_(batch_nums > 0 ? batch_nums : 0),
          block_(block_size_, 0) {
        if (batch_nums_ > 0) {
            temp_blocks_.assign(static_cast<size_t>(batch_nums_) * block_size_, 0);
            blocks_.resize(static_cast<size_t>(batch_nums_), nullptr);
            for (int i = 0; i < batch_nums_; ++i) {
                blocks_[static_cast<size_t>(i)] =
                    temp_blocks_.data() + static_cast<size_t>(i) * block_size_;
            }
        }
        initFile();
    }

    File_OP(const File_OP&) = delete;
    File_OP& operator=(const File_OP&) = delete;

    bool isOpen() const noexcept { return fp_ != nullptr; }
    long long getBlockNum() const noexcept { return block_count_; }
    uint64_t getFileSize() const noexcept {
        return static_cast<uint64_t>(block_count_) * block_size_;
    }
    uint64_t get_file_size() const noexcept { return getFileSize(); }
    long long getSeekNum() const noexcept { return seek_for_block_; }

    char* getFirstBlock() { return getBlockFromSeek(0); }
    char** getFirstBlocks() { return getBlocksFromSeek(0); }

    bool seekFile(long long block_index) {
        if (block_index < 0 || block_index > block_count_) {
            return false;
        }
        seek_for_block_ = block_index;
        const uint64_t offset = static_cast<uint64_t>(seek_for_block_) * block_size_;
        if (!fp_) {
            fp_ = bepro::openFileReadBinary(file_name_.c_str());
        }
        return fp_ && bepro::seekFileOffset(fp_.get(), offset);
    }

    char* getBlockFromSeek(int i) {
        if (!seekFile(i)) {
            return nullptr;
        }
        return nextBlock();
    }

    char** getBlocksFromSeek(int i) {
        if (!seekFile(i)) {
            return nullptr;
        }
        return nextBlocks();
    }

    char* nextBlock() {
        if (seek_for_block_ >= block_count_ || !fp_) {
            return block_.data();
        }
        const size_t nread = std::fread(block_.data(), 1, block_size_, fp_.get());
        if (nread < block_size_) {
            std::memset(block_.data() + nread, 0, block_size_ - nread);
        }
        seek_for_block_++;
        return block_.data();
    }

    char** nextBlocks() {
        if (seek_for_block_ >= block_count_ || !fp_ || blocks_.empty()) {
            return blocks_.empty() ? nullptr : blocks_.data();
        }
        long long read_nums = batch_nums_;
        if (seek_for_block_ > block_count_ - batch_nums_) {
            read_nums = block_count_ - seek_for_block_;
        }
        const size_t items =
            std::fread(blocks_[0], block_size_, static_cast<size_t>(read_nums), fp_.get());
        (void)items;
        seek_for_block_ += read_nums;
        return blocks_.data();
    }

private:
    void initFile() {
        if (file_name_.empty() || block_size_ == 0) {
            return;
        }
        fp_ = bepro::openFileReadBinary(file_name_.c_str());
        if (!fp_) {
            return;
        }
        const int64_t size = bepro::getFileByteSize(fp_.get());
        if (size > 0) {
            block_count_ = size / static_cast<int64_t>(block_size_);
        }
        seekFile(0);
    }

    std::string file_name_;
    size_t block_size_ = BLOCK_SIZE;
    long long block_count_ = 0;
    int batch_nums_ = 0;
    std::vector<char> block_;
    std::vector<char> temp_blocks_;
    std::vector<char*> blocks_;
    bepro::UniqueFile fp_;
    long long seek_for_block_ = 0;
};
