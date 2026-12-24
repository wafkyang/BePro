#pragma once

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <unistd.h>
#include <vector>

namespace journal {

class InputStream {
    struct RefFd {
        const int fd;
        explicit RefFd(const std::filesystem::path& path) : fd(::open(path.c_str(), O_RDONLY)) {
            if (fd < 0) throw std::runtime_error("cannot open input segment: " + path.string());
        }
        RefFd(const RefFd&) = delete;
        RefFd& operator=(const RefFd&) = delete;
        ~RefFd() { ::close(fd); }
    };
    struct Segment {
        std::filesystem::path path;
        uint64_t start = 0;
        uint64_t end = 0;
        uint64_t size = 0;
        std::shared_ptr<RefFd> ref_fd;
    };

    static constexpr size_t max_open_fds = 128;

    std::vector<Segment> segments_;
    std::vector<uint64_t> ends_;
    std::vector<size_t> open_refs_;
    std::mutex refs_mutex_;
    uint64_t total_size_ = 0;
    int seq_fd_ = -1;
    size_t seq_seg_ = 0;
    uint64_t seq_off_ = 0;
    bool opened_ = false;

    static void checkTracePath(const std::filesystem::path& p, const std::string& trace_csv) {
        if (!trace_csv.empty() && std::filesystem::exists(trace_csv) &&
            std::filesystem::equivalent(p, trace_csv))
            throw std::invalid_argument("trace would overwrite input");
    }

    static std::vector<std::string> splitTabs(const std::string& line) {
        std::vector<std::string> cols;
        size_t pos = 0;
        while (true) {
            const size_t tab = line.find('\t', pos);
            if (tab == std::string::npos) {
                cols.push_back(line.substr(pos));
                break;
            }
            cols.push_back(line.substr(pos, tab - pos));
            pos = tab + 1;
        }
        return cols;
    }

    static bool isBlank(const std::string& s) {
        for (unsigned char ch : s) {
            if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') return false;
        }
        return true;
    }

    void closeSeq() noexcept {
        if (seq_fd_ >= 0) {
            ::close(seq_fd_);
            seq_fd_ = -1;
        }
    }

    void prepareReferences() {
        if (segments_.size() <= max_open_fds)
            for (auto& seg : segments_) seg.ref_fd = std::make_shared<RefFd>(seg.path);
        else open_refs_.reserve(max_open_fds);
    }

    // Pin the descriptor until the reader finishes, even if another worker
    // evicts this segment. Only the LRU update is serialized.
    std::shared_ptr<RefFd> getRefFd(size_t idx) {
        std::lock_guard<std::mutex> lock(refs_mutex_);
        Segment& seg = segments_[idx];
        if (seg.ref_fd) {
            open_refs_.erase(std::find(open_refs_.begin(), open_refs_.end(), idx));
        } else {
            if (open_refs_.size() >= max_open_fds) {
                segments_[open_refs_.front()].ref_fd.reset();
                open_refs_.erase(open_refs_.begin());
            }
            seg.ref_fd = std::make_shared<RefFd>(seg.path);
        }
        open_refs_.push_back(idx);
        return seg.ref_fd;
    }

    void addSegment(const std::filesystem::path& p, const std::string& trace_csv,
                    bool has_expected_bytes, uint64_t expected_bytes) {
        if (!std::filesystem::is_regular_file(p))
            throw std::runtime_error("expected a regular input file: " + p.string());
        checkTracePath(p, trace_csv);
        const uint64_t sz = std::filesystem::file_size(p);
        if (has_expected_bytes && sz != expected_bytes)
            throw std::runtime_error("manifest byte size mismatch for " + p.string());
        if (::access(p.c_str(), R_OK) != 0)
            throw std::runtime_error("cannot open input: " + p.string());
        if (sz > UINT64_MAX - total_size_)
            throw std::runtime_error("logical input stream size overflow");
        segments_.push_back(Segment{p, total_size_, total_size_ + sz, sz, {}});
        total_size_ += sz;
        ends_.push_back(total_size_);
    }

public:
    InputStream() = default;
    InputStream(const InputStream&) = delete;
    InputStream& operator=(const InputStream&) = delete;

    ~InputStream() { close(); }

    // The owner opens before dispatching reads and closes after all readers finish.
    void close() noexcept {
        closeSeq();
        for (Segment& seg : segments_) seg.ref_fd.reset();
        open_refs_.clear();
    }

    void open(const std::string& path, bool is_manifest, size_t max_files,
              const std::string& trace_csv) {
        if (opened_) throw std::logic_error("input stream is single-use");
        opened_ = true;
        if (!is_manifest) {
            if (max_files) throw std::invalid_argument("--max-files requires --manifest");
            addSegment(std::filesystem::path(path), trace_csv, false, 0);
            prepareReferences();
            return;
        }
        const std::filesystem::path manifest_path(path);
        if (!std::filesystem::is_regular_file(manifest_path))
            throw std::runtime_error("expected a regular manifest file");
        checkTracePath(manifest_path, trace_csv);
        std::ifstream in(manifest_path);
        if (!in) throw std::runtime_error("cannot open manifest");
        const std::filesystem::path base_dir = manifest_path.parent_path();
        bool saw_first = false, tsv_mode = false;
        size_t path_col = 0, bytes_col = std::string::npos;
        std::string line;
        size_t line_no = 0;
        while (std::getline(in, line)) {
            ++line_no;
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (isBlank(line) || line.front() == '#') continue;
            if (!saw_first) {
                saw_first = true;
                const auto cols = splitTabs(line);
                if (cols.size() > 1) {
                    for (size_t i = 0; i < cols.size(); ++i) {
                        if (cols[i] == "path") { tsv_mode = true; path_col = i; }
                        else if (cols[i] == "bytes") bytes_col = i;
                    }
                    if (tsv_mode) continue;
                }
            }
            if (max_files && segments_.size() >= max_files) break;
            std::string entry;
            bool has_expected_bytes = false;
            uint64_t expected_bytes = 0;
            if (tsv_mode) {
                const auto cols = splitTabs(line);
                if (cols.size() <= path_col || cols[path_col].empty())
                    throw std::runtime_error("invalid manifest TSV line " + std::to_string(line_no));
                entry = cols[path_col];
                if (bytes_col != std::string::npos && cols.size() > bytes_col && !cols[bytes_col].empty()) {
                    const auto& bstr = cols[bytes_col];
                    auto res = std::from_chars(bstr.data(), bstr.data() + bstr.size(), expected_bytes);
                    if (res.ec != std::errc{} || res.ptr != bstr.data() + bstr.size())
                        throw std::runtime_error("invalid bytes column in manifest line " + std::to_string(line_no));
                    has_expected_bytes = true;
                }
            } else {
                entry = line;
            }
            std::filesystem::path seg_path(entry);
            if (seg_path.is_relative() && !base_dir.empty()) seg_path = base_dir / seg_path;
            addSegment(seg_path, trace_csv, has_expected_bytes, expected_bytes);
        }
        if (in.bad()) throw std::runtime_error("manifest read error");
        if (segments_.empty()) throw std::runtime_error("manifest contains no input files");
        prepareReferences();
    }

    size_t segmentCount() const noexcept { return segments_.size(); }
    uint64_t totalSize() const noexcept { return total_size_; }

    size_t readNext(unsigned char* dst, size_t max_bytes) {
        size_t got = 0;
        while (got < max_bytes && seq_seg_ < segments_.size()) {
            const Segment& seg = segments_[seq_seg_];
            if (seq_off_ >= seg.size) {
                closeSeq();
                ++seq_seg_;
                seq_off_ = 0;
                continue;
            }
            if (seq_fd_ < 0) {
                seq_fd_ = ::open(seg.path.c_str(), O_RDONLY);
                if (seq_fd_ < 0) throw std::runtime_error("cannot open input: " + seg.path.string());
#ifdef POSIX_FADV_SEQUENTIAL
                (void)::posix_fadvise(seq_fd_, 0, 0, POSIX_FADV_SEQUENTIAL);
#endif
            }
            const size_t want = static_cast<size_t>(std::min<uint64_t>(max_bytes - got, seg.size - seq_off_));
            const ssize_t n = ::read(seq_fd_, dst + got, want);
            if (n < 0) {
                if (errno == EINTR) continue;
                throw std::runtime_error("input read error");
            }
            if (n == 0) throw std::runtime_error("unexpected EOF in input");
            got += static_cast<size_t>(n);
            seq_off_ += static_cast<uint64_t>(n);
            if (seq_off_ >= seg.size) {
                closeSeq();
                ++seq_seg_;
                seq_off_ = 0;
            }
        }
        return got;
    }

    void pread(uint64_t logical_offset, char* dst, size_t len) {
        if (!len) return;
        if (logical_offset > total_size_ || len > total_size_ - logical_offset)
            throw std::runtime_error("short reference read");
        auto it = std::upper_bound(ends_.begin(), ends_.end(), logical_offset);
        size_t idx = static_cast<size_t>(it - ends_.begin());
        size_t done = 0;
        uint64_t pos = logical_offset;
        while (done < len) {
            if (idx >= segments_.size()) throw std::runtime_error("short reference read");
            const Segment& seg = segments_[idx];
            if (pos >= seg.end) { ++idx; continue; }
            std::shared_ptr<RefFd> pin;
            if (segments_.size() > max_open_fds) pin = getRefFd(idx);
            const int fd = pin ? pin->fd : seg.ref_fd->fd;
            const size_t chunk = static_cast<size_t>(std::min<uint64_t>(len - done, seg.end - pos));
            size_t seg_done = 0;
            while (seg_done < chunk) {
                const ssize_t n = ::pread(fd, dst + done + seg_done, chunk - seg_done,
                                          static_cast<off_t>((pos - seg.start) + seg_done));
                if (n < 0 && errno == EINTR) continue;
                if (n <= 0) throw std::runtime_error("short reference read");
                seg_done += static_cast<size_t>(n);
            }
            done += chunk;
            pos += chunk;
            ++idx;
        }
    }
};

}  // namespace journal
