#include "qlume/persona.hpp"

#include <fstream>
#include <sstream>

namespace qlume {

std::string Persona::get(const std::string& path) {
    std::lock_guard<std::mutex> lock(mu_);
    reload(path);
    return text_;
}

void Persona::reload(const std::string& path) {
    std::error_code ec;
    const auto t = std::filesystem::last_write_time(path, ec);
    if (ec) return;   // 文件不存在，保留默认
    if (t == mtime_) return;
    std::ifstream in(path);
    if (!in) return;
    std::ostringstream ss;
    ss << in.rdbuf();
    const std::string s = ss.str();
    if (!s.empty()) {
        text_ = s;
        mtime_ = t;
    }
}

}  // namespace qlume
