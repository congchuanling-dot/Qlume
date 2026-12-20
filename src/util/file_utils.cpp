#include "qlume/util/file_utils.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace qlume {

void ensure_directory(const std::string& path) {
    std::error_code ec;
    std::filesystem::create_directories(path, ec);
}

void atomic_write_file(const std::string& path, const std::string& content) {
    const std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary);
        out << content;
    }
    std::rename(tmp.c_str(), path.c_str());
}

std::optional<std::string> read_file_text(const std::string& path) {
    std::ifstream in(path);
    if (!in.is_open()) {
        return std::nullopt;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

}  // namespace qlume
