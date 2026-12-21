// Standalone input generator. No index, admission decision or CDC boundary is
// consulted while constructing these streams. All sizes are bytes unless noted.
#include <algorithm>
#include <charconv>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using Rng = std::mt19937;
using std::string;
constexpr size_t MiB = 1024 * 1024;

// Use the engine output directly to avoid distribution differences between
// libstdc++ and libc++. Separate streams keep the four files independent.
string token(Rng& r, size_t n) {
    constexpr char alphabet[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-";
    string out(n, ' ');
    for (auto& ch : out) ch = alphabet[r() % 64];
    return out;
}

void noise(Rng& r, string& out) {
    for (auto& ch : out) ch = static_cast<char>(r() & 255u);
}

void write_part(std::ostream& out, const string& s, size_t& remaining) {
    const auto n = std::min(s.size(), remaining);
    out.write(s.data(), static_cast<std::streamsize>(n));
    remaining -= n;
}

// One small analytics script is shared even by unrelated pages. The fixed
// site ID was selected to produce a frequent Gear minimum in one table.
// Each page embeds a different serialized application state. A later crawl
// replaces a small slice of that state, retaining older versions as references.
void web(std::ostream& out, size_t remaining) {
    Rng r(0x575153);
    const string shell = "<!doctype html><script>load('" + token(r, 46) + "')</script>";
    std::vector<string> pages;
    constexpr size_t page_size = 6144;
    const size_t page_count = std::min<size_t>(1800, std::max<size_t>(1, remaining / 7000));
    const auto prefix = shell + "<main data-state='";
    const string suffix = "'></main>\n";
    for (size_t i = 0; i < page_count; ++i) {
        pages.push_back(prefix + token(r, page_size - prefix.size() - suffix.size()) + suffix);
    }
    while (remaining) {
        for (auto& page : pages) {
            write_part(out, page, remaining);
            if (!remaining) break;
            const auto pos = 128 + r() % (page.size() - 384);
            page.replace(pos, 128, token(r, 128));
        }
    }
}

// Four 64 KiB extents of independent rows with short reused headers
// alternate with one extent of incompressible binary blobs.
void low_similarity(std::ostream& out, size_t remaining) {
    Rng r(0x534f46);
    std::vector<string> headers(128, string(128, '\0'));
    for (auto& h : headers) noise(r, h);
    string row(1024, '\0');
    size_t row_id = 0;
    while (remaining) {
        noise(r, row);
        if ((row_id++ / 64) % 5 != 4) {
            const auto& header = headers[r() % headers.size()];
            row.replace(0, header.size(), header);
        }
        write_part(out, row, remaining);
    }
}

// Each release traverses the same source tree in path order. Unchanged files
// coexist with edited functions and an occasional whole-file replacement.
class Versions {
    Rng r{0x434f4445};
    std::vector<string> files;
    size_t next = 0;
    string source_file() {
        string s;
        while (s.size() < 16384) {
            auto name = "update_" + token(r, 12);
            std::replace(name.begin(), name.end(), '-', '_');
            s += "static unsigned " + name + "(unsigned value) {\n";
            for (int j = 0; j < 8; ++j) {
                const auto mask = r();
                const auto scale = r() | 1u;
                s += "    value = (value ^ " + std::to_string(mask) + "u) * "
                     + std::to_string(scale) + "u;\n";
            }
            s += "    return value ^ (value >> 7);\n}\n";
        }
        return s;
    }

public:
    Versions() {
        for (int i = 0; i < 32; ++i) files.push_back(source_file());
    }
    void write(std::ostream& out, size_t remaining) {
        while (remaining) {
            auto& file = files[next];
            next = (next + 1) % files.size();
            write_part(out, file, remaining);
            const auto action = r() % 100;
            if (action < 4) {
                file = source_file();
            } else if (action < 68) {
                for (int j = 0; j < 5; ++j) {
                    constexpr char assignment[] = "value = (value ^ ";
                    const auto pos = file.find(assignment, r() % file.size());
                    if (pos != string::npos) {
                        const auto start = pos + sizeof(assignment) - 1;
                        const auto end = file.find('u', start);
                        file.replace(start, end - start, std::to_string(r()));
                    }
                }
            }
        }
    }
};

void generate(const string& path, size_t size, char kind) {
    std::ofstream out;
    out.exceptions(std::ios::badbit | std::ios::failbit);
    out.open(path, std::ios::binary | std::ios::trunc);
    switch (kind) {
        case 'A': web(out, size); break;
        case 'B': low_similarity(out, size); break;
        case 'C': Versions().write(out, size); break;
        case 'D': {
            Versions releases;
            releases.write(out, size / 4);
            low_similarity(out, size / 4);
            web(out, size / 4);
            releases.write(out, size / 4);
            break;
        }
    }
    out.close();
    std::cout << path << " (" << size << " bytes)\n";
}
}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2 || argc > 3)
            throw std::invalid_argument("usage: journal_workloads DIR [MiB_per_file]");
        size_t size = 12;
        if (argc == 3) {
            const string arg = argv[2];
            const auto parsed = std::from_chars(arg.data(), arg.data() + arg.size(), size);
            if (parsed.ec != std::errc{} || parsed.ptr != arg.data() + arg.size()
                || size == 0 || size > SIZE_MAX / MiB)
                throw std::invalid_argument("MiB_per_file must be a positive integer within range");
        }
        for (char kind : string("ABCD"))
            generate(string(argv[1]) + "/" + kind + ".bin", size * MiB, kind);
    } catch (const std::exception& ex) {
        std::cerr << "journal_workloads: " << ex.what() << '\n';
        return 1;
    }
}
