#include "qlume/tools/biliscope_tool.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "qlume/util/http_utils.hpp"
#include "qlume/util/json_keys.hpp"
#include "qlume/util/json_utils.hpp"
#include "qlume/util/process_utils.hpp"
#include "qlume/util/string_utils.hpp"

namespace qlume {

namespace {

bool is_valid_video_target(const std::string& target) {
    if (target.empty() || target.size() > 500) return false;
    if (target.front() == '-') return false;
    const std::string lower = to_lower(target);
    if (lower.rfind("https://www.bilibili.com/video/", 0) == 0 ||
        lower.rfind("https://bilibili.com/video/", 0) == 0 ||
        lower.rfind("https://b23.tv/", 0) == 0) {
        return target.find_first_of(" \t\r\n") == std::string::npos;
    }
    if (lower.rfind("bv", 0) == 0) {
        if (target.size() < 8 || target.size() > 24) return false;
        for (char c : target) {
            if (!std::isalnum(static_cast<unsigned char>(c))) return false;
        }
        return true;
    }
    if (lower.rfind("av", 0) == 0) {
        if (target.size() < 3) return false;
        for (std::size_t i = 2; i < target.size(); ++i) {
            if (!std::isdigit(static_cast<unsigned char>(target[i]))) return false;
        }
        return true;
    }
    return false;
}

bool is_valid_text_target(const std::string& target) {
    if (target.empty() || target.size() > 200) return false;
    for (char c : target) {
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F) return false;
    }
    return true;
}

std::string truncate_text(const std::string& text, int max_bytes) {
    if (max_bytes <= 0 || static_cast<int>(text.size()) <= max_bytes) return text;
    const auto parts = split_text_by_limit(text, max_bytes);
    std::string out = parts.empty() ? std::string{} : parts.front();
    out += "\n...[输出过长已截断]";
    return out;
}

// 按 UTF-8 边界截断，不发截断标记（用于行内简介等字段）
std::string clip_utf8(const std::string& text, int max_bytes) {
    if (max_bytes <= 0 || static_cast<int>(text.size()) <= max_bytes) return text;
    const auto parts = split_text_by_limit(text, max_bytes);
    return parts.empty() ? std::string{} : parts.front();
}

int clamp_int(const nlohmann::json& args, const char* key, int def, int min_v, int max_v) {
    int v = def;
    const auto it = args.find(key);
    if (it != args.end() && it->is_number_integer()) v = it->get<int>();
    return (std::max)(min_v, (std::min)(v, max_v));
}

std::optional<std::string> run_bili(const BiliscopeConfig& cfg,
                                    const std::vector<std::string>& args) {
    const auto result = run_process(
        cfg.bili_bin, args, cfg.timeout_ms,
        static_cast<std::size_t>((std::max)(1024, cfg.max_output_bytes * 2)));
    if (!result.started) return std::nullopt;   // 外部 CLI 未安装，交给直连 API 兜底
    if (result.timed_out) return std::string("bili 命令超时");
    std::string out = truncate_text(result.output, cfg.max_output_bytes);
    if (result.exit_code != 0) {
        return "bili 命令失败（exit=" + std::to_string(result.exit_code) + "）：\n" + out;
    }
    if (out.empty()) return std::string("（bili 无输出）");
    return out;
}

// ---- 直连 Bilibili 公开 API 的只读兜底（未安装 bili CLI 时使用） ----
std::string html_strip_basic(const std::string& s) {
    std::string out;
    bool in_tag = false;
    for (char c : s) {
        if (c == '<') in_tag = true;
        else if (c == '>') in_tag = false;
        else if (!in_tag) out.push_back(c);
    }
    std::string cleaned;
    bool space = false;
    for (char c : out) {
        if (std::isspace(static_cast<unsigned char>(c))) {
            if (!space && !cleaned.empty()) cleaned.push_back(' ');
            space = true;
        } else {
            cleaned.push_back(c);
            space = false;
        }
    }
    return trim_whitespace(cleaned);
}

std::optional<nlohmann::json> bili_api_get(const BiliscopeConfig& cfg, const std::string& url,
                                           const std::string& cookie = {}) {
    std::vector<HttpHeader> headers = {
        {"User-Agent",
         "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
         "(KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36"},
        {"Accept", "application/json"},
        {"Referer", "https://www.bilibili.com/"},
    };
    if (!cookie.empty()) headers.push_back({"Cookie", cookie});
    const auto resp = http_request("GET", url, headers, {}, cfg.timeout_ms);
    if (!resp) return std::nullopt;
    try {
        return nlohmann::json::parse(*resp);
    } catch (const nlohmann::json::exception&) {
        return std::nullopt;
    }
}

// 搜索接口缺少 buvid3 会触发 -412 风控，先取指纹 cookie 再请求
std::string bili_search_cookie(const BiliscopeConfig& cfg) {
    const auto j = bili_api_get(cfg, "https://api.bilibili.com/x/frontend/finger/spi");
    if (!j || j->value("code", -1) != 0) return {};
    const auto data_it = j->find("data");
    if (data_it == j->end() || !data_it->is_object()) return {};
    const std::string b3 = json_field_str(*data_it, "b_3");
    const std::string b4 = json_field_str(*data_it, "b_4");
    std::string cookie;
    if (!b3.empty()) cookie += "buvid3=" + b3;
    if (!b4.empty()) {
        if (!cookie.empty()) cookie += "; ";
        cookie += "buvid4=" + b4;
    }
    return cookie;
}

std::string format_duration(std::int64_t secs) {
    if (secs <= 0) return "未知";
    const std::int64_t h = secs / 3600;
    const std::int64_t m = (secs % 3600) / 60;
    const std::int64_t s = secs % 60;
    char buf[32];
    if (h > 0) std::snprintf(buf, sizeof(buf), "%lld:%02lld:%02lld",
                             static_cast<long long>(h), static_cast<long long>(m),
                             static_cast<long long>(s));
    else std::snprintf(buf, sizeof(buf), "%02lld:%02lld", static_cast<long long>(m),
                       static_cast<long long>(s));
    return buf;
}

std::string fallback_video(const BiliscopeConfig& cfg, const std::string& target,
                           const nlohmann::json& args) {
    std::string param;
    const std::string lower = to_lower(target);
    if (lower.rfind("bv", 0) == 0) {
        param = "bvid=" + url_encode(target);
    } else if (lower.rfind("av", 0) == 0) {
        param = "aid=" + url_encode(target.substr(2));
    } else {
        const std::size_t bv_pos = target.find("BV");
        if (bv_pos != std::string::npos) {
            std::string bvid;
            for (std::size_t i = bv_pos; i < target.size() && bvid.size() < 14; ++i) {
                if (std::isalnum(static_cast<unsigned char>(target[i]))) bvid.push_back(target[i]);
            }
            if (bvid.size() >= 8) param = "bvid=" + url_encode(bvid);
        }
    }
    if (param.empty()) return "video 的 target 无法识别为 BV/av 号";
    const auto j = bili_api_get(cfg, "https://api.bilibili.com/x/web-interface/view?" + param);
    if (!j || j->value("code", -1) != 0) {
        return "bili 直连 API 获取视频信息失败（可能触发风控或视频不存在）";
    }
    const auto& d = j->at("data");
    std::string out = "标题: " + json_field_str(d, "title") + "\n";
    out += "BV: " + json_field_str(d, "bvid") + "\n";
    const auto owner_it = d.find("owner");
    if (owner_it != d.end() && owner_it->is_object()) {
        out += "UP主: " + json_field_str(*owner_it, "name") + "\n";
    }
    out += "时长: " + format_duration(json_field_i64(d, "duration")) + "\n";
    const auto stat_it = d.find("stat");
    if (stat_it != d.end() && stat_it->is_object()) {
        out += "播放: " + std::to_string(json_field_i64(*stat_it, "view")) +
               " 弹幕: " + std::to_string(json_field_i64(*stat_it, "danmaku")) +
               " 点赞: " + std::to_string(json_field_i64(*stat_it, "like")) +
               " 投币: " + std::to_string(json_field_i64(*stat_it, "coin")) +
               " 收藏: " + std::to_string(json_field_i64(*stat_it, "favorite")) + "\n";
    }
    std::string desc = json_field_str(d, "desc");
    if (!desc.empty()) out += "简介: " + clip_utf8(desc, 500) + "\n";
    out += "链接: https://www.bilibili.com/video/" + json_field_str(d, "bvid") + "\n";
    if (args.value(search_keys::kComments, false)) {
        const std::int64_t aid = json_field_i64(d, "aid");
        const auto rj = bili_api_get(
            cfg, "https://api.bilibili.com/x/v2/reply?type=1&oid=" + std::to_string(aid) +
                     "&sort=2&ps=5");
        if (rj && rj->value("code", -1) == 0) {
            const auto data_it = rj->find("data");
            if (data_it != rj->end() && data_it->is_object()) {
                const auto replies_it = data_it->find("replies");
                if (replies_it != data_it->end() && replies_it->is_array()) {
                    out += "热门评论:\n";
                    for (const auto& r : *replies_it) {
                        if (!r.is_object()) continue;
                        const auto content_it = r.find("content");
                        if (content_it != r.end() && content_it->is_object()) {
                            out += "- " + json_field_str(*content_it, "message") + "\n";
                        }
                    }
                }
            }
        }
    }
    if (args.value(search_keys::kSubtitle, false) || args.value(search_keys::kAi, false) ||
        args.value(search_keys::kRelated, false)) {
        out += "（直连 API 回退模式暂不支持字幕 / AI 摘要 / 相关推荐）\n";
    }
    return truncate_text(out, cfg.max_output_bytes);
}

std::string fallback_search(const BiliscopeConfig& cfg, const std::string& target,
                            const nlohmann::json& args) {
    const std::string type = json_field_str(args, search_keys::kType);
    const bool user_search = (type == "user");
    const int page = clamp_int(args, search_keys::kPage, 1, 1, 5);
    const int max_items = clamp_int(args, search_keys::kMax, 10, 1, 20);
    const std::string url =
        std::string("https://api.bilibili.com/x/web-interface/search/type?search_type=") +
        (user_search ? "bili_user" : "video") + "&keyword=" + url_encode(target) +
        "&page=" + std::to_string(page);
    const auto j = bili_api_get(cfg, url, bili_search_cookie(cfg));
    if (!j || j->value("code", -1) != 0) return "bili 直连 API 搜索失败（可能触发风控）";
    const auto data_it = j->find("data");
    if (data_it == j->end() || !data_it->is_object()) return "搜索无结果";
    const auto res_it = data_it->find(search_keys::kResult);
    if (res_it == data_it->end() || !res_it->is_array()) return "搜索无结果";
    std::string out = "Bilibili 搜索「" + target + "」：\n";
    int n = 0;
    for (const auto& item : *res_it) {
        if (n >= max_items) break;
        if (!item.is_object()) continue;
        if (user_search) {
            const std::string uname = json_field_str(item, "uname");
            const std::string mid = std::to_string(json_field_i64(item, "mid"));
            if (uname.empty()) continue;
            out += "[" + std::to_string(n + 1) + "] " + uname + "（mid=" + mid + "）\n";
            const std::string usign = html_strip_basic(json_field_str(item, "usign"));
            if (!usign.empty()) out += "  签名: " + usign + "\n";
        } else {
            std::string title = html_strip_basic(json_field_str(item, "title"));
            if (title.empty()) continue;
            out += "[" + std::to_string(n + 1) + "] " + title + "\n";
            std::string video_id = json_field_str(item, "bvid");
            if (video_id.empty()) {
                const std::int64_t aid = json_field_i64(item, "aid");
                if (aid > 0) video_id = "av" + std::to_string(aid);
            }
            if (video_id.empty()) video_id = "-";
            out += "  BV: " + video_id + " | UP: " +
                   json_field_str(item, "author") + " | 播放: " +
                   std::to_string(json_field_i64(item, "play")) + "\n";
            const std::string desc = html_strip_basic(json_field_str(item, "description"));
            if (!desc.empty()) out += "  简介: " + clip_utf8(desc, 150) + "\n";
        }
        ++n;
    }
    if (n == 0) return "没有搜索到相关结果";
    return truncate_text(out, cfg.max_output_bytes);
}

std::string fallback_hot(const BiliscopeConfig& cfg, const nlohmann::json& args) {
    const int page = clamp_int(args, search_keys::kPage, 1, 1, 5);
    const int max_items = clamp_int(args, search_keys::kMax, 10, 1, 20);
    const std::string url = "https://api.bilibili.com/x/web-interface/popular?ps=" +
                            std::to_string(max_items) + "&pn=" + std::to_string(page);
    const auto j = bili_api_get(cfg, url);
    if (!j || j->value("code", -1) != 0) return "bili 直连 API 获取热门失败";
    const auto data_it = j->find("data");
    if (data_it == j->end() || !data_it->is_object()) return "热门无结果";
    const auto list_it = data_it->find("list");
    if (list_it == data_it->end() || !list_it->is_array()) return "热门无结果";
    std::string out = "Bilibili 热门视频：\n";
    int n = 0;
    for (const auto& item : *list_it) {
        if (n >= max_items) break;
        if (!item.is_object()) continue;
        out += "[" + std::to_string(n + 1) + "] " + json_field_str(item, "title") +
               " (" + json_field_str(item, "bvid") + ")\n";
        const auto owner_it = item.find("owner");
        if (owner_it != item.end() && owner_it->is_object()) {
            out += "  UP: " + json_field_str(*owner_it, "name") + "\n";
        }
        ++n;
    }
    return truncate_text(out, cfg.max_output_bytes);
}

std::string execute_biliscope(const BiliscopeConfig& cfg, const nlohmann::json& args) {
    const std::string command = json_field_str(args, search_keys::kCommand);
    if (command.empty()) return "biliscope 缺少 command 参数";
    const std::string target = trim_whitespace(json_field_str(args, search_keys::kTarget));

    if (command == "video") {
        if (!is_valid_video_target(target)) {
            return "video 的 target 必须是 BV 号 / av 号 / bilibili 视频链接";
        }
        std::vector<std::string> argv = {"video"};
        if (args.value(search_keys::kSubtitle, false)) argv.push_back("--subtitle");
        if (args.value(search_keys::kComments, false)) argv.push_back("--comments");
        if (args.value(search_keys::kAi, false)) argv.push_back("--ai");
        if (args.value(search_keys::kRelated, false)) argv.push_back("--related");
        argv.push_back("--");
        argv.push_back(target);
        if (auto out = run_bili(cfg, argv)) return *out;
        return fallback_video(cfg, target, args) ;
    }
    if (command == "search") {
        if (!is_valid_text_target(target)) return "search 需要合法的 target（关键词）";
        const std::string type = json_field_str(args, search_keys::kType);
        const std::string search_type = (type == "user") ? "user" : "video";
        const int page = clamp_int(args, search_keys::kPage, 1, 1, 5);
        const int max_items = clamp_int(args, search_keys::kMax, 10, 1, 20);
        if (auto out = run_bili(cfg, {"search", "--type", search_type, "--page",
                                      std::to_string(page), "--max", std::to_string(max_items),
                                      "--", target})) {
            return *out;
        }
        return fallback_search(cfg, target, args);
    }
    if (command == "user") {
        if (!is_valid_text_target(target)) return "user 需要合法的 target（UP 主标识）";
        if (auto out = run_bili(cfg, {"user", "--", target})) return *out;
        // 无 CLI 时用用户搜索近似返回
        nlohmann::json user_args = args;
        user_args[search_keys::kType] = "user";
        return fallback_search(cfg, target, user_args);
    }
    if (command == "user-videos") {
        if (!is_valid_text_target(target)) return "user-videos 需要合法的 target（UP 主标识）";
        const int max_items = clamp_int(args, search_keys::kMax, 10, 1, 20);
        if (auto out = run_bili(cfg, {"user-videos", "--max", std::to_string(max_items), "--",
                                      target})) {
            return *out;
        }
        return "未安装 bili CLI，直连 API 回退暂不支持 user-videos，请配置 biliscope.bili_bin";
    }
    if (command == "hot") {
        const int page = clamp_int(args, search_keys::kPage, 1, 1, 5);
        const int max_items = clamp_int(args, search_keys::kMax, 10, 1, 20);
        if (auto out = run_bili(cfg, {"hot", "--page", std::to_string(page), "--max",
                                      std::to_string(max_items)})) {
            return *out;
        }
        return fallback_hot(cfg, args);
    }
    if (command == "rank") {
        const int day = clamp_int(args, search_keys::kDay, 3, 3, 7) == 7 ? 7 : 3;
        const int max_items = clamp_int(args, search_keys::kMax, 10, 1, 20);
        if (auto out = run_bili(cfg, {"rank", "--day", std::to_string(day), "--max",
                                      std::to_string(max_items)})) {
            return *out;
        }
        return "未安装 bili CLI，直连 API 回退暂不支持 rank，请配置 biliscope.bili_bin";
    }
    return "不允许的 biliscope 子命令: " + command +
           "（仅支持 video/search/user/user-videos/hot/rank）";
}

}  // namespace

BiliScope::BiliScope(BiliscopeConfig config) : config_(std::move(config)) {}

void BiliScope::register_tools(ToolRegistry& registry) const {
    if (!config_.enabled) return;
    ToolSpec spec;
    spec.name = "biliscope";
    spec.allow_guest = true;   // 当前内置工具对所有可交互用户开放
    spec.description =
        "通过外部 bili CLI 只读查询 Bilibili 公开信息。"
        "video 查询视频信息/字幕/评论摘要（target 为 BV/av/视频链接），"
        "search 搜索视频或用户，user/user-videos 查询 UP 主，hot/rank 查询热门排行。";
    spec.parameters = {
        {"type", "object"},
        {"properties",
         {{search_keys::kCommand,
           {{"type", "string"},
            {"enum", nlohmann::json::array(
                         {"video", "search", "user", "user-videos", "hot", "rank"})},
            {"description", "子命令"}}},
          {search_keys::kTarget,
           {{"type", "string"}, {"description", "BV/av/链接、关键词或 UP 主标识"}}},
          {search_keys::kType,
           {{"type", "string"}, {"enum", nlohmann::json::array({"video", "user"})},
            {"description", "search 类型，默认 video"}}},
          {search_keys::kPage,
           {{"type", "integer"}, {"minimum", 1}, {"maximum", 5},
            {"description", "页码（search/hot）"}}},
          {search_keys::kMax,
           {{"type", "integer"}, {"minimum", 1}, {"maximum", 20},
            {"description", "返回条数上限，默认 10"}}},
          {search_keys::kDay,
           {{"type", "integer"}, {"enum", nlohmann::json::array({3, 7})},
            {"description", "rank 统计天数"}}},
          {search_keys::kSubtitle,
           {{"type", "boolean"}, {"description", "video 是否获取字幕"}}},
          {search_keys::kComments,
           {{"type", "boolean"}, {"description", "video 是否获取评论"}}},
          {search_keys::kAi,
           {{"type", "boolean"}, {"description", "video 是否输出 AI 摘要"}}},
          {search_keys::kRelated,
           {{"type", "boolean"}, {"description", "video 是否获取相关推荐"}}}}},
        {"required", nlohmann::json::array({search_keys::kCommand})},
    };
    const BiliscopeConfig cfg = config_;
    registry.register_tool(spec, [cfg](const nlohmann::json& args,
                                       const ToolContext&) -> std::string {
        return execute_biliscope(cfg, args);
    });
}

}  // namespace qlume
