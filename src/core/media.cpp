#include "qlume/core/media.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <map>

#include <nlohmann/json.hpp>

#include "qlume/util/file_utils.hpp"
#include "qlume/util/json_keys.hpp"
#include "qlume/util/json_utils.hpp"
#include "qlume/util/string_utils.hpp"

namespace qlume {

namespace {

namespace fs = std::filesystem;

bool is_safe_sticker_id(const std::string& id) {
    if (id.empty() || id.size() > 48) return false;
    for (unsigned char c : id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

bool has_image_extension(const fs::path& path) {
    const std::string ext = to_lower(path.extension().string());
    return ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".gif" ||
           ext == ".webp" || ext == ".bmp";
}

bool is_within_root(const fs::path& target, const fs::path& root) {
    const std::string r = root.generic_string();
    const std::string t = target.generic_string();
    if (t == r) return true;
    if (r.empty()) return false;
    if (t.size() <= r.size()) return false;
    if (r.back() == '/') return t.compare(0, r.size(), r) == 0;
    return t.compare(0, r.size(), r) == 0 && t[r.size()] == '/';
}

// 读取图片文件并校验大小/扩展名/魔数，返回 base64://...
std::optional<std::string> encode_image_file(const fs::path& path, std::size_t max_bytes,
                                             std::string* error) {
    auto fail = [&](const std::string& msg) -> std::optional<std::string> {
        if (error != nullptr) *error = msg;
        return std::nullopt;
    };
    if (!has_image_extension(path)) return fail("图片扩展名不支持");
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) return fail("图片文件不存在");
    const auto size = fs::file_size(path, ec);
    if (ec) return fail("无法读取图片大小");
    if (max_bytes > 0 && size > max_bytes) return fail("图片超过大小上限");
    std::ifstream in(path, std::ios::binary);
    if (!in) return fail("无法打开图片");
    std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (bytes.empty()) return fail("图片为空");
    const auto* b = reinterpret_cast<const unsigned char*>(bytes.data());
    const bool is_png = bytes.size() >= 4 && b[0] == 0x89 && b[1] == 'P' && b[2] == 'N' && b[3] == 'G';
    const bool is_jpg = bytes.size() >= 3 && b[0] == 0xFF && b[1] == 0xD8 && b[2] == 0xFF;
    const bool is_gif = bytes.size() >= 6 && bytes.compare(0, 6, "GIF87a") == 0;
    const bool is_gif2 = bytes.size() >= 6 && bytes.compare(0, 6, "GIF89a") == 0;
    const bool is_webp = bytes.size() >= 12 && bytes.compare(0, 4, "RIFF") == 0 &&
                         bytes.compare(8, 4, "WEBP") == 0;
    const bool is_bmp = bytes.size() >= 2 && bytes[0] == 'B' && bytes[1] == 'M';
    if (!is_png && !is_jpg && !is_gif && !is_gif2 && !is_webp && !is_bmp) {
        return fail("文件内容不是支持的图片格式");
    }
    return "base64://" + base64_encode(bytes);
}

}  // namespace

StickerLibrary::StickerLibrary(std::string stickers_dir, std::size_t max_bytes)
    : dir_(std::move(stickers_dir)), max_bytes_(max_bytes) {}

void StickerLibrary::reload_locked() const {
    const fs::path manifest = fs::path(dir_) / "manifest.json";
    std::error_code ec;
    const auto t = fs::last_write_time(manifest, ec);
    if (ec) {
        if (loaded_ && entries_.empty() && manifest_mtime_ == fs::file_time_type{}) return;
        entries_.clear();
        loaded_ = true;
        manifest_mtime_ = fs::file_time_type{};
        return;
    }
    if (loaded_ && t == manifest_mtime_) return;
    entries_.clear();
    manifest_mtime_ = t;
    loaded_ = true;
    const auto text = read_file_text(manifest.string());
    if (!text) return;
    try {
        const auto j = nlohmann::json::parse(*text);
        const auto it = j.find("stickers");
        if (it == j.end() || !it->is_array()) return;
        for (const auto& item : *it) {
            if (!item.is_object()) continue;
            Entry e;
            e.id = json_field_str(item, onebot_keys::kId);
            if (e.id.empty()) e.id = json_field_str(item, "name");
            e.file = json_field_str(item, onebot_keys::kFile);
            e.description = json_field_str(item, "description");
            if (!is_safe_sticker_id(e.id) || e.file.empty()) continue;
            entries_.push_back(std::move(e));
        }
    } catch (const nlohmann::json::exception&) {
        entries_.clear();
    }
}

bool StickerLibrary::empty() const {
    std::lock_guard<std::mutex> lock(mutex_);
    reload_locked();
    return entries_.empty();
}

std::optional<std::string> StickerLibrary::resolve_data_uri(const std::string& id,
                                                            std::string* error) const {
    if (!is_safe_sticker_id(id)) {
        if (error != nullptr) *error = "表情包 id 非法";
        return std::nullopt;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    reload_locked();
    for (const auto& e : entries_) {
        if (e.id != id) continue;
        const fs::path root = fs::weakly_canonical(fs::path(dir_));
        std::error_code ec;
        const fs::path target = fs::weakly_canonical(root / fs::u8path(e.file), ec);
        if (ec || !is_within_root(target, root)) {
            if (error != nullptr) *error = "表情包路径非法";
            return std::nullopt;
        }
        return encode_image_file(target, max_bytes_, error);
    }
    if (error != nullptr) *error = "表情包不存在: " + id;
    return std::nullopt;
}

std::string StickerLibrary::catalog_text() const {
    std::lock_guard<std::mutex> lock(mutex_);
    reload_locked();
    if (entries_.empty()) return {};
    std::string out = "【可用表情包】发送时使用 [sticker:id]\n";
    for (const auto& e : entries_) {
        out += "- " + e.id;
        if (!e.description.empty()) out += "：" + e.description;
        out += "\n";
    }
    return out;
}

std::optional<std::string> local_image_to_data_uri(const std::string& path,
                                                   const std::vector<std::string>& allowed_roots,
                                                   std::size_t max_bytes,
                                                   std::string* error) {
    auto fail = [&](const std::string& msg) -> std::optional<std::string> {
        if (error != nullptr) *error = msg;
        return std::nullopt;
    };
    if (path.empty()) return fail("图片路径为空");
    std::error_code ec;
    const fs::path target = fs::weakly_canonical(fs::u8path(path), ec);
    if (ec || !fs::exists(target, ec) || !fs::is_regular_file(target, ec)) {
        return fail("图片文件不存在");
    }
    bool allowed = false;
    for (const auto& root_str : allowed_roots) {
        if (root_str.empty()) continue;
        const fs::path root = fs::weakly_canonical(fs::u8path(root_str), ec);
        if (!ec && is_within_root(target, root)) {
            allowed = true;
            break;
        }
    }
    if (!allowed) return fail("图片路径不在允许目录内");
    return encode_image_file(target, max_bytes, error);
}

std::vector<ReplySegment> resolve_reply_media(const std::vector<ReplySegment>& segments,
                                              const StickerLibrary& stickers,
                                              const std::vector<std::string>& image_roots,
                                              std::size_t max_bytes) {
    std::vector<ReplySegment> out;
    out.reserve(segments.size());
    for (const auto& seg : segments) {
        if (seg.kind == ReplySegment::Kind::kSticker) {
            std::string err;
            if (auto uri = stickers.resolve_data_uri(seg.data, &err)) {
                out.push_back({ReplySegment::Kind::kImage, std::move(*uri)});
            } else {
                out.push_back({ReplySegment::Kind::kText, "[表情包发送失败: " + err + "]"});
            }
            continue;
        }
        if (seg.kind == ReplySegment::Kind::kImage) {
            std::string err;
            if (auto uri = local_image_to_data_uri(seg.data, image_roots, max_bytes, &err)) {
                out.push_back({ReplySegment::Kind::kImage, std::move(*uri)});
            } else {
                out.push_back({ReplySegment::Kind::kText, "[本地图片发送失败: " + err + "]"});
            }
            continue;
        }
        out.push_back(seg);
    }
    return out;
}

}  // namespace qlume
