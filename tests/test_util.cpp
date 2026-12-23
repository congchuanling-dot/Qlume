#include <cassert>
#include <filesystem>
#include <fstream>
#include <string>

#include "qlume/core/media.hpp"
#include "qlume/util/file_utils.hpp"
#include "qlume/util/http_utils.hpp"
#include "qlume/util/json_keys.hpp"
#include "qlume/util/json_utils.hpp"
#include "qlume/util/process_utils.hpp"
#include "qlume/util/string_utils.hpp"
#include "qlume/util/time_utils.hpp"
#include "qlume/util/validation_utils.hpp"

int main() {
    using namespace qlume;

    // ---- string_utils：字符串操作 ----
    {
        assert(trim_whitespace("  hi \n\t") == "hi");
        assert(trim_whitespace("   ") == "");
        assert(trim_chars("`\"hi'`", " \n\r\t`\"'") == "hi");
        assert(to_lower("AbC123") == "abc123");
        assert(ends_with("hello", "lo"));
        assert(ends_with("hello", "hello"));
        assert(!ends_with("hello", "hello!"));
        assert(count_occurrences("aaaa", "aa") == 2);   // 不重叠
        assert(count_occurrences("abc", "") == 0);

        // 文本切分：按 UTF-8 边界切分，拼接后与原文本一致
        const std::string zh = "你好你好";
        const auto parts_zh = split_text_by_limit(zh, 6);
        assert(parts_zh.size() == 2);
        assert(parts_zh[0] == "你好" && parts_zh[1] == "你好");
        std::string joined;
        for (const auto& p : split_text_by_limit(zh, 4)) {
            assert(p.size() <= 4);
            joined += p;
        }
        assert(joined == zh);
        assert(split_text_by_limit("", 10).empty());
        assert(split_text_by_limit("aaaaa", 2).size() == 3);
    }

    // ---- string_utils：编码转换 ----
    {
        assert(to_wide("abc") == L"abc");
        assert(to_wide("").empty());
        assert(base64_encode("") == "");
        assert(base64_encode("a") == "YQ==");
        assert(base64_encode("ab") == "YWI=");
        assert(base64_encode("hello") == "aGVsbG8=");
    }

    // ---- json_keys：协议字段名常量与字符串字面量保持一致 ----
    {
        assert(std::string(onebot_keys::kUserId) == "user_id");
        assert(std::string(onebot_keys::kGroupId) == "group_id");
        assert(std::string(onebot_keys::kMessageId) == "message_id");
        assert(std::string(ai_keys::kMessages) == "messages");
        assert(std::string(memory_keys::kLastAccessedAt) == "last_accessed_at");
        assert(std::string(config_keys::kWebSearch) == "web_search");
        assert(std::string(search_keys::kResults) == "results");
    }

    // ---- json_utils ----
    {
        const nlohmann::json j = {
            {"num", -12}, {"strnum", "-34"}, {"name", "abc"}, {"flag", true}};
        assert(json_to_i64(j["num"]) == -12);
        assert(json_to_i64(j["strnum"]) == -34);
        assert(json_to_i64(j["flag"]) == 0);
        assert(json_to_i64(nlohmann::json()) == 0);
        assert(json_field_i64(j, "num") == -12);
        assert(json_field_i64(j, "missing") == 0);
        assert(json_field_str(j, "name") == "abc");
        assert(json_field_str(j, "missing").empty());
        assert(json_field_str(j, "num").empty());

        assert(extract_json_object("```json\n{\"add\":[1]}\n```") == "{\"add\":[1]}");
        assert(extract_json_object("no braces").empty());
        assert(extract_json_object("}{").empty());
    }

    // ---- time_utils ----
    {
        assert(now_epoch_seconds() > 0);
        const std::int64_t a = steady_now_ms();
        const std::int64_t b = steady_now_ms();
        assert(b >= a);
        const std::string t = format_local_time(1700000000);
        assert(t.size() == 19 && t[4] == '-' && t[10] == ' ');
        assert(format_local_time(0) == "未知时间");
    }

    // ---- file_utils ----
    {
        const std::string dir = "build/.test_util";
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);   // 清理上次残留
        ensure_directory(dir + "/sub");
        assert(std::filesystem::exists(dir + "/sub"));
        const std::string path = dir + "/sub/data.txt";
        atomic_write_file(path, "hello file");
        const auto content = read_file_text(path);
        assert(content.has_value() && *content == "hello file");
        assert(!read_file_text(dir + "/not_exists.txt").has_value());
        std::filesystem::remove_all(dir, ec);
    }

    // ---- validation_utils ----
    {
        assert(is_likely_incomplete(""));
        assert(is_likely_incomplete("然后"));
        assert(is_likely_incomplete("看看（补充"));
        assert(!is_likely_incomplete("这个图里是什么"));
        assert(!is_likely_incomplete("已经完成。"));
    }

    // ---- http_utils：URL 解析 ----
    {
        UrlParts p;
        assert(parse_ws_url("ws://127.0.0.1:3001/", p));
        assert(p.host == L"127.0.0.1" && p.port == 3001 && p.path == L"/");
        assert(parse_ws_url("ws://example.com/ws", p));
        assert(p.host == L"example.com" && p.port == 80 && p.path == L"/ws");
        assert(!parse_ws_url("wss://example.com/", p));   // 暂不支持 wss

        assert(parse_http_url("http://127.0.0.1:3000/get_msg", p));
        assert(p.host == L"127.0.0.1" && p.port == 3000 && p.path == L"/get_msg");
        assert(parse_http_url("https://example.com/a?b=1", p));
        assert(p.host == L"example.com" && p.port == 443 && p.path == L"/a?b=1");

        UrlParts q;
        assert(parse_url(to_wide("https://api.deepseek.com/v1/chat/completions"), q));
        assert(q.host == L"api.deepseek.com" && q.port == 443);
        assert(q.path == L"/v1/chat/completions");

        assert(url_encode("abc 123/中文") == "abc%20123%2F%E4%B8%AD%E6%96%87");
        assert(url_encode("a-b_c.d~") == "a-b_c.d~");
    }

    // ---- process_utils：外部命令执行 ----
    {
        const auto r = run_process("cmd.exe", {"/d", "/c", "echo qlume_process_test"});
        assert(r.started && !r.timed_out && r.exit_code == 0);
        assert(r.output.find("qlume_process_test") != std::string::npos);
        const auto bad = run_process("qlume_no_such_executable_xyz", {});
        assert(!bad.started);
    }

    // ---- json_keys / 新增常量的基本校验 ----
    {
        assert(std::string(search_keys::kCommand) == "command");
        assert(std::string(search_keys::kRepository) == "repository");
        assert(std::string(config_keys::kReposcope) == "reposcope");
        assert(std::string(config_keys::kBiliscope) == "biliscope");
    }

    // ---- UTF-8 尾部截断 ----
    {
        assert(truncate_utf8_tail("hello", 10) == "hello");
        assert(truncate_utf8_tail("hello", 0) == "hello");
        assert(truncate_utf8_tail("hello", 3) == "llo");
        // 中文每字 3 字节：从字节中间开始会被推到码点边界
        const std::string zh = "你好世界";
        const std::string tail = truncate_utf8_tail(zh, 7);   // 7 字节 -> 只能保留最后 2 个汉字
        assert(tail == "世界");
        assert(truncate_utf8_tail(zh, 6) == "世界");
        assert(truncate_utf8_tail(zh, 1).empty());
    }

    // ---- 表情包库与本地图片 ----
    {
        const std::string base = "build/.test_util_media";
        std::error_code ec;
        std::filesystem::remove_all(base, ec);
        std::filesystem::create_directories(base + "/stickers", ec);
        std::filesystem::create_directories(base + "/images", ec);

        // 非法 PNG 头以外的字节；魔数满足即可（测试不渲染图片）
        const std::string png_bytes = std::string("\x89PNG\r\n\x1a\n", 8) + "payload";
        {
            std::ofstream(base + "/stickers/hi.png", std::ios::binary) << png_bytes;
            std::ofstream(base + "/outside.png", std::ios::binary) << png_bytes;
            std::ofstream(base + "/images/pic.png", std::ios::binary) << png_bytes;
            std::ofstream(base + "/images/not_image.png", std::ios::binary) << "not an image";
            std::ofstream(base + "/images/pic.txt", std::ios::binary) << png_bytes;
            std::ofstream(base + "/stickers/manifest.json")
                << R"({"stickers":[
                    {"id":"hi","file":"hi.png","description":"打招呼"},
                    {"id":"escape","file":"../outside.png","description":"越界"}
                ]})";
        }

        StickerLibrary stickers(base + "/stickers", 1024 * 1024);
        std::string err;
        const auto uri = stickers.resolve_data_uri("hi", &err);
        assert(uri.has_value());
        assert(uri->rfind("base64://", 0) == 0);
        assert(!stickers.resolve_data_uri("missing", &err).has_value());
        assert(!stickers.resolve_data_uri("../bad", &err).has_value());
        assert(!stickers.resolve_data_uri("escape", &err).has_value());
        const std::string catalog = stickers.catalog_text();
        assert(catalog.find("hi") != std::string::npos);
        assert(catalog.find("打招呼") != std::string::npos);

        const std::vector<std::string> roots = {base + "/images"};
        assert(local_image_to_data_uri(base + "/images/pic.png", roots, 1024 * 1024, &err)
                   .has_value());
        // 越界目录、错误扩展名、伪造魔数都应拒绝
        assert(!local_image_to_data_uri(base + "/outside.png", roots, 1024 * 1024, &err)
                    .has_value());
        assert(!local_image_to_data_uri(base + "/images/pic.txt", roots, 1024 * 1024, &err)
                    .has_value());
        assert(!local_image_to_data_uri(base + "/images/not_image.png", roots, 1024 * 1024, &err)
                    .has_value());
        // 大小上限
        assert(!local_image_to_data_uri(base + "/images/pic.png", roots, 4, &err).has_value());

        const std::vector<ReplySegment> segs = {
            {ReplySegment::Kind::kText, "你好"},
            {ReplySegment::Kind::kSticker, "hi"},
            {ReplySegment::Kind::kImage, base + "/images/pic.png"},
            {ReplySegment::Kind::kSticker, "missing"},
            {ReplySegment::Kind::kAt, "12345"},
        };
        const auto resolved = resolve_reply_media(segs, stickers, roots, 1024 * 1024);
        assert(resolved.size() == 5);
        assert(resolved[0].kind == ReplySegment::Kind::kText);
        assert(resolved[1].kind == ReplySegment::Kind::kImage &&
               resolved[1].data.rfind("base64://", 0) == 0);
        assert(resolved[2].kind == ReplySegment::Kind::kImage);
        assert(resolved[3].kind == ReplySegment::Kind::kText &&
               resolved[3].data.find("发送失败") != std::string::npos);
        assert(resolved[4].kind == ReplySegment::Kind::kAt && resolved[4].data == "12345");

        std::filesystem::remove_all(base, ec);
    }

    assert(qlume::tail_chars("测试中文🙂", 3) == "中文🙂");
    assert(qlume::tail_chars("测试", 0) == "测试");
    return 0;
}
