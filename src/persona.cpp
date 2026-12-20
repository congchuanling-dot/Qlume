#include "qlume/persona.hpp"

#include "qlume/util/file_utils.hpp"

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
    const auto content = read_file_text(path);
    if (!content) return;   // 读不到文件，保留默认
    if (!content->empty()) {
        text_ = *content;
        mtime_ = t;
    }
}

}  // namespace qlume
