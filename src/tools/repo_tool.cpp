#include "qlume/tools/repo_tool.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "qlume/util/json_keys.hpp"
#include "qlume/util/json_utils.hpp"
#include "qlume/util/process_utils.hpp"
#include "qlume/util/string_utils.hpp"

namespace qlume {

namespace {

namespace fs = std::filesystem;

constexpr std::size_t kMaxReadBytes = 24 * 1024;
constexpr int kMaxReadLines = 250;
constexpr int kMaxTreeEntries = 80;
constexpr int kMaxSearchHits = 30;
constexpr int kMaxSearchFiles = 5000;

std::string truncate_utf8(const std::string& text, std::size_t max_bytes) {
    if (max_bytes == 0 || text.size() <= max_bytes) return text;
    const auto parts = split_text_by_limit(text, static_cast<int>(max_bytes));
    std::string out = parts.empty() ? std::string{} : parts.front();
    out += "\n...[输出过长已截断]";
    return out;
}

std::string lower_copy(std::string s) {
    return to_lower(std::move(s));
}

// 校验相对路径：不允许绝对路径、不允许 ..、不允许 .git 段
bool validate_rel_path(const std::string& raw, std::string& clean, std::string& err) {
    clean.clear();
    if (raw.empty() || raw == ".") return true;
    std::string p = raw;
    std::replace(p.begin(), p.end(), '\\', '/');
    if (p.find(':') != std::string::npos || p[0] == '/') {
        err = "路径必须是仓库内的相对路径";
        return false;
    }
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (start <= p.size()) {
        const std::size_t slash = p.find('/', start);
        std::string part = slash == std::string::npos ? p.substr(start)
                                                       : p.substr(start, slash - start);
        if (part == "..") {
            err = "路径不允许包含 ..";
            return false;
        }
        if (part == ".git") {
            err = "禁止访问 .git 目录";
            return false;
        }
        if (!part.empty() && part != ".") parts.push_back(part);
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i) clean.push_back('/');
        clean += parts[i];
    }
    return true;
}

bool resolve_repo(const ReposcopeConfig& cfg, const std::string& repo_arg, fs::path& root,
                  std::string& repo_id, std::string& err) {
    repo_id = repo_arg.empty() ? cfg.default_repo : repo_arg;
    if (repo_id.empty()) {
        err = "未指定 repository，且未配置 default_repo";
        return false;
    }
    const auto it = cfg.repos.find(repo_id);
    if (it == cfg.repos.end()) {
        err = "未知仓库 id: " + repo_id + "（只允许配置白名单中的仓库）";
        return false;
    }
    std::error_code ec;
    const fs::path configured = fs::u8path(it->second);
    root = fs::weakly_canonical(configured, ec);
    if (ec || !fs::exists(root, ec) || !fs::is_directory(root, ec)) {
        err = "仓库目录不存在: " + it->second;
        return false;
    }
    return true;
}

// 把仓库内相对路径解析为绝对路径，并再次校验没有逃逸出仓库根目录
bool resolve_inside(const fs::path& root, const std::string& rel, fs::path& out,
                    std::string& err) {
    std::string clean;
    if (!validate_rel_path(rel, clean, err)) return false;
    std::error_code ec;
    out = clean.empty() ? root : fs::weakly_canonical(root / fs::u8path(clean), ec);
    if (ec) {
        err = "路径解析失败";
        return false;
    }
    const std::string root_s = root.generic_string();
    const std::string out_s = out.generic_string();
    if (out_s != root_s &&
        !(out_s.size() > root_s.size() && out_s.compare(0, root_s.size(), root_s) == 0 &&
          (out_s[root_s.size()] == '/' || root_s.back() == '/'))) {
        err = "路径逃逸出仓库目录";
        return false;
    }
    return true;
}

std::string rel_of(const fs::path& root, const fs::path& p) {
    std::error_code ec;
    const auto rel = fs::relative(p, root, ec);
    if (ec) return p.filename().generic_string();
    return rel.generic_string();
}

bool read_text_file(const fs::path& path, std::string& out, std::string& err,
                    std::size_t max_bytes) {
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) {
        err = "不是普通文件";
        return false;
    }
    const auto size = fs::file_size(path, ec);
    if (ec) {
        err = "无法读取文件信息";
        return false;
    }
    if (size > max_bytes) {
        err = "文件过大（超过读取上限）";
        return false;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        err = "无法打开文件";
        return false;
    }
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

std::string handle_read(const fs::path& root, const fs::path& repo_root,
                        const nlohmann::json& args) {
    const std::string rel = json_field_str(args, search_keys::kPath);
    if (rel.empty()) return "read 需要 path 参数（仓库内相对路径）";
    fs::path target;
    std::string err;
    if (!resolve_inside(root, rel, target, err)) return "读取失败: " + err;
    std::string content;
    if (!read_text_file(target, content, err, kMaxReadBytes * 4)) return "读取失败: " + err;
    if (content.find('\0') != std::string::npos) return "读取失败: 二进制文件不提供读取";
    int start = 1;
    int end = kMaxReadLines;
    const auto start_it = args.find(search_keys::kStart);
    if (start_it != args.end() && start_it->is_number_integer()) {
        start = (std::max)(1, start_it->get<int>());
    }
    const auto end_it = args.find(search_keys::kEnd);
    if (end_it != args.end() && end_it->is_number_integer()) {
        end = end_it->get<int>();
    }
    if (end <= 0) end = start + kMaxReadLines - 1;
    if (end - start + 1 > kMaxReadLines) end = start + kMaxReadLines - 1;

    std::string out = "文件: " + rel_of(repo_root, target) + "\n";
    std::size_t line_no = 0;
    std::size_t pos = 0;
    while (pos <= content.size()) {
        const std::size_t nl = content.find('\n', pos);
        std::string line = nl == std::string::npos ? content.substr(pos)
                                                   : content.substr(pos, nl - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        ++line_no;
        if (line_no > static_cast<std::size_t>(end)) break;
        if (line_no >= static_cast<std::size_t>(start)) {
            out += std::to_string(line_no) + ": " + line + "\n";
        }
        if (nl == std::string::npos) break;
        pos = nl + 1;
    }
    return truncate_utf8(out, kMaxReadBytes);
}

std::string handle_tree(const fs::path& root, const fs::path& repo_root,
                        const nlohmann::json& args) {
    const std::string rel = json_field_str(args, search_keys::kPath);
    fs::path base;
    std::string err;
    if (!resolve_inside(root, rel, base, err)) return "tree 失败: " + err;
    if (!fs::is_directory(base)) return "tree 失败: 目标不是目录";
    int depth = 2;
    const auto depth_it = args.find(search_keys::kDepth);
    if (depth_it != args.end() && depth_it->is_number_integer()) {
        depth = (std::max)(1, (std::min)(depth_it->get<int>(), 4));
    }
    int limit = kMaxTreeEntries;
    const auto limit_it = args.find(search_keys::kLimit);
    if (limit_it != args.end() && limit_it->is_number_integer()) {
        limit = (std::max)(1, (std::min)(limit_it->get<int>(), 200));
    }

    std::vector<std::string> entries;
    bool truncated = false;
    std::error_code ec;
    auto walk = [&](auto&& self, const fs::path& dir, int level) -> void {
        if (truncated) return;
        std::vector<fs::directory_entry> children;
        for (const auto& e : fs::directory_iterator(dir, ec)) {
            if (ec) break;
            if (e.path().filename() == ".git") continue;
            children.push_back(e);
        }
        std::sort(children.begin(), children.end(),
                  [](const fs::directory_entry& a, const fs::directory_entry& b) {
                      return a.path().filename().generic_string() <
                             b.path().filename().generic_string();
                  });
        for (const auto& e : children) {
            if (static_cast<int>(entries.size()) >= limit) {
                truncated = true;
                return;
            }
            std::string item = rel_of(repo_root, e.path());
            std::error_code fec;
            if (e.is_directory(fec)) {
                entries.push_back(item + "/");
                if (level < depth) self(self, e.path(), level + 1);
            } else {
                entries.push_back(item);
            }
        }
    };
    walk(walk, base, 1);
    std::string out = "仓库: " + rel_of(root, root) + " 目录: " +
                      (rel.empty() ? "." : rel) + "\n";
    for (const auto& line : entries) out += line + "\n";
    if (truncated) out += "...[条目过多已截断]\n";
    return truncate_utf8(out, 16384);
}

std::string handle_find(const fs::path& root, const fs::path& repo_root,
                        const nlohmann::json& args) {
    const std::string query = json_field_str(args, search_keys::kQuery);
    if (query.empty()) return "find 需要 query 参数（按路径片段匹配）";
    const std::string rel = json_field_str(args, search_keys::kPath);
    fs::path base;
    std::string err;
    if (!resolve_inside(root, rel, base, err)) return "find 失败: " + err;
    int limit = 30;
    const auto lim_it = args.find(search_keys::kLimit);
    if (lim_it != args.end() && lim_it->is_number_integer()) {
        limit = (std::max)(1, (std::min)(lim_it->get<int>(), 100));
    }
    const std::string needle = lower_copy(query);
    std::vector<std::string> hits;
    bool truncated = false;
    std::error_code ec;
    auto walk = [&](auto&& self, const fs::path& dir) -> void {
        if (truncated) return;
        for (const auto& e : fs::directory_iterator(dir, ec)) {
            if (ec) break;
            if (e.path().filename() == ".git") continue;
            const std::string item = rel_of(repo_root, e.path());
            if (lower_copy(item).find(needle) != std::string::npos) {
                if (static_cast<int>(hits.size()) >= limit) {
                    truncated = true;
                    return;
                }
                hits.push_back(item);
            }
            std::error_code fec;
            if (e.is_directory(fec)) self(self, e.path());
        }
    };
    walk(walk, base);
    if (hits.empty()) return "没有找到路径包含「" + query + "」的条目";
    std::string out = "路径匹配「" + query + "」：\n";
    for (const auto& h : hits) out += h + "\n";
    if (truncated) out += "...[结果过多已截断]\n";
    return truncate_utf8(out, 12000);
}

std::string handle_search(const fs::path& root, const fs::path& repo_root,
                          const nlohmann::json& args) {
    const std::string query = json_field_str(args, search_keys::kQuery);
    if (query.empty()) return "search 需要 query 参数（按文件内容匹配）";
    const std::string rel = json_field_str(args, search_keys::kPath);
    fs::path base;
    std::string err;
    if (!resolve_inside(root, rel, base, err)) return "search 失败: " + err;
    int limit = kMaxSearchHits;
    const auto lim_it = args.find(search_keys::kLimit);
    if (lim_it != args.end() && lim_it->is_number_integer()) {
        limit = (std::max)(1, (std::min)(lim_it->get<int>(), 100));
    }
    std::vector<std::string> hits;
    int visited = 0;
    bool truncated = false;
    std::error_code ec;
    auto walk = [&](auto&& self, const fs::path& dir) -> void {
        if (truncated) return;
        for (const auto& e : fs::directory_iterator(dir, ec)) {
            if (ec) break;
            if (e.path().filename() == ".git") continue;
            std::error_code fec;
            if (e.is_directory(fec)) {
                self(self, e.path());
                if (truncated) return;
                continue;
            }
            if (!e.is_regular_file(fec)) continue;
            if (++visited > kMaxSearchFiles) {
                truncated = true;
                return;
            }
            const auto size = fs::file_size(e.path(), fec);
            if (fec || size > 1024 * 1024) continue;
            std::ifstream in(e.path(), std::ios::binary);
            if (!in) continue;
            const std::string file_rel = rel_of(repo_root, e.path());
            int line_no = 0;
            std::string line;
            while (std::getline(in, line)) {
                ++line_no;
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (line.find('\0') != std::string::npos) break;
                if (line.find(query) != std::string::npos) {
                    std::string snippet = line.size() > 240 ? line.substr(0, 240) + "..." : line;
                    hits.push_back(file_rel + ":" + std::to_string(line_no) + ": " + snippet);
                    if (static_cast<int>(hits.size()) >= limit) {
                        truncated = true;
                        return;
                    }
                }
            }
        }
    };
    walk(walk, base);
    if (hits.empty()) return "没有找到包含「" + query + "」的内容";
    std::string out = "内容搜索「" + query + "」：\n";
    for (const auto& h : hits) out += h + "\n";
    if (truncated) out += "...[结果过多已截断]\n";
    return truncate_utf8(out, 16000);
}

std::string handle_git(const ReposcopeConfig& cfg, const fs::path& root,
                       const std::string& command, const nlohmann::json& args) {
    std::vector<std::string> argv;
    argv.push_back("-C");
    argv.push_back(root.generic_string());
    if (command == "status") {
        argv.push_back("status");
        argv.push_back("--short");
        argv.push_back("--branch");
    } else {
        int limit = 15;
        const auto lim_it = args.find(search_keys::kLimit);
        if (lim_it != args.end() && lim_it->is_number_integer()) {
            limit = (std::max)(1, (std::min)(lim_it->get<int>(), 50));
        }
        argv.push_back("log");
        argv.push_back("--oneline");
        argv.push_back("-n");
        argv.push_back(std::to_string(limit));
        const std::string rel = json_field_str(args, search_keys::kPath);
        if (!rel.empty()) {
            fs::path target;
            std::string err;
            if (!resolve_inside(root, rel, target, err)) return "log 失败: " + err;
            argv.push_back("--");
            argv.push_back(rel_of(root, target));
        }
    }
    const auto result = run_process("git", argv, cfg.timeout_ms,
                                    static_cast<std::size_t>((std::max)(1024, cfg.max_output_bytes)));
    if (!result.started) return "无法启动 git，请确认已安装 git 并加入 PATH";
    if (result.timed_out) return "git 命令超时";
    std::string out = result.output;
    if (result.exit_code != 0) return "git 命令失败（exit=" + std::to_string(result.exit_code) +
                                      "）：\n" + out;
    if (out.empty()) return "（无输出）";
    return out;
}

std::string execute_reposcope(const ReposcopeConfig& cfg, const nlohmann::json& args,
                              const ToolContext&) {
    const std::string command = json_field_str(args, search_keys::kCommand);
    if (command.empty()) return "reposcope 缺少 command 参数";
    fs::path root;
    std::string repo_id;
    std::string err;
    if (!resolve_repo(cfg, json_field_str(args, search_keys::kRepository), root, repo_id, err)) {
        return "reposcope 失败: " + err;
    }
    if (command == "read") return handle_read(root, root, args);
    if (command == "tree") return handle_tree(root, root, args);
    if (command == "find") return handle_find(root, root, args);
    if (command == "search") return handle_search(root, root, args);
    if (command == "status") return handle_git(cfg, root, "status", args);
    if (command == "log") return handle_git(cfg, root, "log", args);
    return "不允许的 reposcope 子命令: " + command +
           "（仅支持 status/tree/find/search/read/log）";
}

}  // namespace

RepoScope::RepoScope(ReposcopeConfig config) : config_(std::move(config)) {}

void RepoScope::register_tools(ToolRegistry& registry) const {
    if (!config_.enabled) return;
    ToolSpec spec;
    spec.name = "reposcope";
    spec.parallel_read = true;
    spec.allow_guest = false;   // 涉及本地仓库或登录态
    spec.description =
        "只读查询配置白名单中的本地 Git 仓库。支持 status/tree/find/search/read/log："
        "search 按文件内容查找，read 读取指定文件并带行号，path 必须是仓库内相对路径。";
    spec.parameters = {
        {"type", "object"},
        {"properties",
         {{search_keys::kCommand,
           {{"type", "string"},
            {"enum", nlohmann::json::array({"status", "tree", "find", "search", "read", "log"})},
            {"description", "查询命令"}}},
          {search_keys::kRepository,
           {{"type", "string"}, {"description", "仓库 id（省略则用默认仓库）"}}},
          {search_keys::kPath,
           {{"type", "string"}, {"description", "仓库内相对路径（可选）"}}},
          {search_keys::kQuery,
           {{"type", "string"}, {"description", "find/search 的匹配文本"}}},
          {search_keys::kStart,
           {{"type", "integer"}, {"minimum", 1}, {"description", "read 起始行号"}}},
          {search_keys::kEnd,
           {{"type", "integer"}, {"minimum", 1}, {"description", "read 结束行号"}}},
          {search_keys::kDepth,
           {{"type", "integer"}, {"minimum", 1}, {"maximum", 4},
            {"description", "tree 的目录深度（默认 2）"}}},
          {search_keys::kLimit,
           {{"type", "integer"}, {"minimum", 1}, {"description", "返回条数上限"}}}}},
        {"required", nlohmann::json::array({search_keys::kCommand})},
    };
    const ReposcopeConfig cfg = config_;
    registry.register_tool(spec, [cfg](const nlohmann::json& args,
                                       const ToolContext& ctx) -> std::string {
        return execute_reposcope(cfg, args, ctx);
    });
}

}  // namespace qlume
