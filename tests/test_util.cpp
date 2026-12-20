#include <cassert>
#include <filesystem>
#include <string>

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

    return 0;
}
