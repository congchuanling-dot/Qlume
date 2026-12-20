#pragma once

#include <cstddef>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "qlume/core/onebot.hpp"

namespace qlume {

// 表情包库：读取 stickers_dir/manifest.json
// 格式：{"stickers":[{"id":"hi","file":"hi.png","description":"打招呼"}]}
class StickerLibrary {
public:
    explicit StickerLibrary(std::string stickers_dir = {},
                            std::size_t max_bytes = 4 * 1024 * 1024);

    // 读取 manifest 与图片是否可用
    bool empty() const;

    // 把表情包 id 解析成 OneBot image 段可用的 base64:// 数据；失败返回 nullopt
    std::optional<std::string> resolve_data_uri(const std::string& id,
                                                std::string* error = nullptr) const;

    // 提供给模型的可用表情包清单（空库返回空串）
    std::string catalog_text() const;

private:
    struct Entry {
        std::string id;
        std::string file;
        std::string description;
    };
    void reload_locked() const;

    std::string dir_;
    std::size_t max_bytes_;
    mutable std::mutex mutex_;
    mutable bool loaded_ = false;
    mutable std::filesystem::file_time_type manifest_mtime_{};
    mutable std::vector<Entry> entries_;
};

// 读取本地图片并编码为 base64://...；要求路径位于 allowed_roots 之一、
// 扩展名合法、大小不超过 max_bytes、文件头魔数合法。
std::optional<std::string> local_image_to_data_uri(const std::string& path,
                                                   const std::vector<std::string>& allowed_roots,
                                                   std::size_t max_bytes,
                                                   std::string* error = nullptr);

// 发送前把 kSticker/kImage 占位段解析成真正可发送的 kImage 段；
// 解析失败的段替换为简短文本提示，避免把原始标记发给用户。
std::vector<ReplySegment> resolve_reply_media(const std::vector<ReplySegment>& segments,
                                              const StickerLibrary& stickers,
                                              const std::vector<std::string>& image_roots,
                                              std::size_t max_bytes);

}  // namespace qlume
