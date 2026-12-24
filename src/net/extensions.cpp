#include "qlume/net/extensions.hpp"

#include <algorithm>
#include <cstdlib>
#include <cmath>
#include <sstream>

#include "qlume/util/http_utils.hpp"
#include "qlume/util/json_keys.hpp"
#include "qlume/util/string_utils.hpp"
#include "qlume/util/process_utils.hpp"

namespace qlume {
namespace {

using Json = nlohmann::json;
using namespace extension_keys;

bool use_volc(const MediaConfig& cfg) {
    return cfg.speech_provider == "volcengine" ||
           (cfg.speech_provider == "auto" && cfg.asr_model.empty() && cfg.tts_model.empty());
}

bool configured(const char* name) {
    const auto* value = std::getenv(name);
    return value && *value;
}

bool enabled(const char* name) {
    const auto* value = std::getenv(name);
    if (!value) return true;
    const auto flag = to_lower(trim_whitespace(value));
    return flag != "false" && flag != "0" && flag != "no" && flag != "off";
}

// 语音协议独立于主模型。密钥由适配进程从环境中读取，不传递到命令行。
std::optional<std::string> volc_speech(const MediaConfig& cfg, const std::string& mode,
                                       const std::string& input, std::size_t limit) {
    auto result = run_process(cfg.python_bin, {"-X", "utf8", "scripts/volc_voice.py", mode},
                              65000, limit, input);
    if (!result.started || result.timed_out || result.output_truncated || result.exit_code ||
        result.output.empty()) return std::nullopt;
    return std::move(result.output);
}

bool authenticate(std::vector<HttpHeader>& headers, const std::string& env) {
    if (env.empty()) return true;
    const auto* key = std::getenv(env.c_str());
    if (!key || !*key) return false;
    headers.push_back({"Authorization", std::string("Bearer ") + key});
    return true;
}

std::optional<std::string> media_post(const MediaConfig& cfg, const std::string& path,
                                      const std::string& body, std::size_t limit,
                                      const std::string& type = "application/json") {
    std::vector<HttpHeader> headers{{"Content-Type", type}};
    if (cfg.api_base.empty() || !authenticate(headers, cfg.api_key_env)) return std::nullopt;
    return http_request("POST", cfg.api_base + path, headers, body, cfg.timeout_ms, {limit, true});
}

std::string audio_format(const std::string& bytes) {
    if (bytes.rfind("RIFF", 0) == 0 && bytes.find("WAVE") == 8) return "wav";
    if (bytes.rfind("OggS", 0) == 0) return "ogg";
    if (bytes.rfind("fLaC", 0) == 0) return "flac";
    if (bytes.find("ftyp") == 4) return "m4a";
    if (bytes.rfind("ID3", 0) == 0 || (bytes.size() > 2 &&
        static_cast<unsigned char>(bytes[0]) == 0xff && (bytes[1] & 0xe0) == 0xe0)) return "mp3";
    return {};
}

// 每次显式调用使用独立的 MCP 会话。没有跨用户共享的凭证、会话头或工具描述。
class McpSession {
public:
    explicit McpSession(const McpConfig& config) : cfg_(config) {}

    Json rpc(int id, const std::string& method, const Json& params) {
        const bool init = method == "initialize";
        Json body{{kJsonrpc, "2.0"}, {kMethod, method}, {kParams, params}};
        if (id) body[kId] = id;
        std::vector<HttpHeader> headers{{"Content-Type", "application/json"},
                                        {"Accept", "application/json, text/event-stream"}};
        if (!authenticate(headers, cfg_.api_key_env)) return {};
        if (!session_.empty()) headers.push_back({"Mcp-Session-Id", session_});
        if (!init) headers.push_back({"MCP-Protocol-Version", version_});
        const auto response = http_request("POST", cfg_.url, headers, body.dump(), cfg_.timeout_ms,
            {512 * 1024, true, !id, init ? &session_ : nullptr});
        if (!response) return {};
        if (!id) return true;
        auto extract = [&](const std::string& raw) -> Json {
            const auto j = Json::parse(raw, nullptr, false);
            if (!j.is_object() || j.value(kJsonrpc, "") != "2.0" ||
                !j.contains(kId) || j[kId] != id || !j.contains(kResult)) return {};
            return j[kResult];
        };
        auto result = extract(*response);
        if (!result.is_null()) return result;
        std::istringstream events(*response);
        std::string line;
        while (std::getline(events, line)) {
            if (line.rfind("data:", 0) == 0) {
                result = extract(line.substr(5));
                if (!result.is_null()) return result;
            }
        }
        return {};
    }

    std::string run(const Json& args, const ToolContext& ctx, bool list) {
        if (ctx.group_id || ctx.role != SenderRole::kOwner) return "仅限主人私聊使用 MCP";
        auto cancelled = [&] { return ctx.expired && ctx.expired(); };
        auto permitted = [&](const auto& name) {
            return std::find(cfg_.tools.begin(), cfg_.tools.end(), name) != cfg_.tools.end();
        };
        const auto name = args.value(kName, "");
        if (!list && (!permitted(name) || !args.contains(kArguments) || !args[kArguments].is_object()))
            return "MCP 工具未授权或参数无效";
        auto init = rpc(1, "initialize", {{kProtocolVersion, version_}, {kCapabilities, Json::object()},
            {kClientInfo, {{kName, "Qlume"}, {kVersion, "1"}}}});
        if (!init.is_object() || init.value(kProtocolVersion, "") != version_ ||
            !init.contains(kCapabilities) || !init[kCapabilities].is_object() ||
            !init[kCapabilities].contains(kTools) || cancelled() ||
            rpc(0, "notifications/initialized", Json::object()).is_null()) return "MCP 握手失败";
        if (cancelled()) return "已取消";
        if (list) {
            const auto result = rpc(2, "tools/list", Json::object());
            if (!result.is_object() || !result.contains(kTools) || !result[kTools].is_array())
                return "无法获取 MCP 工具";
            Json items = Json::array();
            for (const auto& tool : result[kTools]) {
                if (tool.is_object() && permitted(tool.value(kName, "")) && tool.contains(kInputSchema)) {
                    items.push_back({{kName, tool[kName]}, {kDescription, tool.value(kDescription, "")},
                                     {kInputSchema, tool[kInputSchema]}});
                }
            }
            const auto text = items.dump();
            return text.size() <= 16000 ? text : "MCP 工具描述过长，请缩小白名单";
        }
        const auto result = rpc(2, "tools/call", {{kName, name}, {kArguments, args[kArguments]}});
        if (!result.is_object() || result.value(kIsError, false) || !result.contains(kContent))
            return "MCP 调用失败";
        std::string out;
        for (const auto& part : result[kContent]) {
            if (part.is_object()) out += part.value(kText, "") + "\n";
        }
        return out.empty() ? "MCP 没有文本结果" : truncate_utf8_tail(out, 8000);
    }

private:
    const McpConfig& cfg_;
    const std::string version_ = "2025-06-18";
    std::string session_;
};

}  // namespace

bool can_transcribe(const MediaConfig& cfg) {
    if (cfg.speech_provider == "off") return false;
    if (!use_volc(cfg))
        return !cfg.asr_model.empty() && (cfg.api_key_env.empty() || configured(cfg.api_key_env.c_str()));
    return enabled("ASR_ENABLED") && configured("VOLC_ASR_API_KEY");
}

bool can_synthesize(const MediaConfig& cfg) {
    if (cfg.speech_provider == "off") return false;
    if (!use_volc(cfg))
        return !cfg.tts_model.empty() && (cfg.api_key_env.empty() || configured(cfg.api_key_env.c_str()));
    return enabled("TTS_ENABLED") && (configured("VOLC_TTS_API_KEY") || configured("VOLC_ASR_API_KEY"));
}

std::optional<std::string> transcribe(const MediaConfig& cfg, const std::string& bytes) {
    const auto ext = audio_format(bytes);
    if (!can_transcribe(cfg) || ext.empty() || bytes.size() > 12 * 1024 * 1024)
        return std::nullopt;
    if (use_volc(cfg)) return volc_speech(cfg, "asr", bytes, 16000);
    std::string boundary = "----QlumeAudioPart";
    while (bytes.find(boundary) != std::string::npos && boundary.size() < 60) boundary += "a";
    if (bytes.find(boundary) != std::string::npos) return std::nullopt;
    const std::string body = "--" + boundary +
        "\r\nContent-Disposition: form-data; name=\"model\"\r\n\r\n" + cfg.asr_model +
        "\r\n--" + boundary + "\r\nContent-Disposition: form-data; name=\"file\"; filename=\"audio." +
        ext + "\"\r\nContent-Type: application/octet-stream\r\n\r\n" + bytes + "\r\n--" + boundary + "--\r\n";
    const auto raw = media_post(cfg, "/audio/transcriptions", body, 128 * 1024,
                                "multipart/form-data; boundary=" + boundary);
    if (!raw) return std::nullopt;
    const auto j = Json::parse(*raw, nullptr, false);
    if (!j.is_object() || !j.contains(kText) || !j[kText].is_string()) return std::nullopt;
    auto text = trim_whitespace(j[kText].get<std::string>());
    if (text.empty() || text.size() > 16000) return std::nullopt;
    return text;
}

std::optional<std::string> synthesize(const MediaConfig& cfg, const std::string& text) {
    if (!can_synthesize(cfg) || text.empty() || utf8_char_count(text) > 500) return std::nullopt;
    if (use_volc(cfg)) {
        const auto audio = volc_speech(cfg, "tts", text, 6 * 1024 * 1024 + 44);
        if (!audio || audio_format(*audio) != "wav") return std::nullopt;
        return "base64://" + base64_encode(*audio);
    }
    const Json body{{kModel, cfg.tts_model}, {kInput, text}, {kVoice, cfg.voice}, {kResponseFormat, "mp3"}};
    const auto bytes = media_post(cfg, "/audio/speech", body.dump(), 6 * 1024 * 1024);
    if (!bytes || audio_format(*bytes).empty()) return std::nullopt;
    return "base64://" + base64_encode(*bytes);
}

std::optional<std::string> generate_image(const MediaConfig& cfg, const std::string& prompt,
                                          std::size_t max_bytes) {
    if (cfg.image_model.empty() || prompt.empty() || prompt.size() > 4000 || !max_bytes) return std::nullopt;
    const Json body{{kModel, cfg.image_model}, {kPrompt, prompt}, {kResponseFormat, kB64Json}};
    const auto raw = media_post(cfg, "/images/generations", body.dump(), max_bytes * 2 + 4096);
    if (!raw) return std::nullopt;
    const auto j = Json::parse(*raw, nullptr, false);
    if (!j.is_object() || !j.contains(kData) || !j[kData].is_array() || j[kData].empty()) return std::nullopt;
    const auto& item = j[kData][0];
    if (!item.is_object() || !item.contains(kB64Json) || !item[kB64Json].is_string()) return std::nullopt;
    const auto data = item[kB64Json].get<std::string>();
    if (data.size() < 12 || data.size() % 4 ||
        data.find('=') < data.size() - 2 || (data[data.size() - 2] == '=' && data.back() != '=') ||
        data.size() / 4 * 3 -
        (ends_with(data, "==") ? 2 : ends_with(data, "=") ? 1 : 0) > max_bytes ||
        data.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/=")
            != std::string::npos ||
        (data.rfind("iVBORw0KGgo", 0) && data.rfind("/9j/", 0) && data.rfind("UklGR", 0)))
        return std::nullopt;
    return "base64://" + data;
}

std::vector<std::vector<float>> embed_texts(const AiConfig& cfg,
                                            const std::vector<std::string>& texts,
                                            const std::string& local_python) {
    if (texts.empty() || texts.size() > 33) return {};
    std::optional<std::string> raw;
    if (!local_python.empty()) {
        auto result = run_process(local_python, {"-X", "utf8", "scripts/local_embedding.py"},
                                  3500, 2 * 1024 * 1024, Json(texts).dump());
        if (!result.started || result.timed_out || result.output_truncated || result.exit_code)
            return {};
        raw = std::move(result.output);
    } else {
        if (cfg.model.empty()) return {};
        std::vector<HttpHeader> headers{{"Content-Type", "application/json"}};
        if (!authenticate(headers, cfg.api_key_env)) return {};
        const Json request{{kModel, cfg.model}, {kInput, texts}};
        raw = http_request("POST", cfg.api_base + "/embeddings", headers, request.dump(),
                           cfg.timeout_ms, {6 * 1024 * 1024, true});
    }
    if (!raw) return {};
    const auto j = Json::parse(*raw, nullptr, false);
    if (!j.is_object() || !j.contains(kData) || !j[kData].is_array() ||
        j[kData].size() != texts.size()) return {};
    std::vector<std::vector<float>> output(texts.size());
    std::size_t dimension = 0;
    for (const auto& item : j[kData]) {
        if (!item.is_object() || !item.contains(kIndex) || !item[kIndex].is_number_unsigned() ||
            !item.contains(kEmbedding) || !item[kEmbedding].is_array()) return {};
        auto index = item[kIndex].get<std::size_t>();
        if (index >= texts.size() || !output[index].empty()) return {};
        const auto& v = item[kEmbedding];
        if (!dimension) dimension = v.size();
        if (v.size() != dimension || v.empty() || v.size() > 4096) return {};
        double norm = 0;
        for (const auto& x : v) {
            if (!x.is_number()) return {};
            double value = x.get<double>();
            if (!std::isfinite(value) || std::abs(value) > 1e10) return {};
            output[index].push_back(static_cast<float>(value));
            norm += value * value;
        }
        if (norm < 1e-16) return {};
        for (auto& x : output[index]) x = static_cast<float>(x / std::sqrt(norm));
    }
    return output;
}

void register_mcp(ToolRegistry& tools, const McpConfig& cfg) {
    if (cfg.tools.empty() || cfg.url.empty()) return;
    for (bool list : {true, false}) {
        ToolSpec spec;
        spec.owner_only = true;
        spec.name = list ? "mcp_list" : "mcp_call";
        spec.description = list ? "查询已授权 MCP 工具和入参，调用前先看描述。"
                                : "仅按主人的明确要求调用白名单中的 MCP 工具。";
        spec.parameters = list ? Json{{"type", "object"}, {"properties", Json::object()}}
            : Json{{"type", "object"}, {"properties", {{kName, {{"type", "string"}, {"enum", cfg.tools}}},
                    {kArguments, {{"type", "object"}}}}}, {"required", {kName, kArguments}}};
        tools.register_tool(spec, [cfg, list](const Json& args, const ToolContext& ctx) {
            try {
                return McpSession(cfg).run(args, ctx, list);
            } catch (const Json::exception&) {
                return std::string("MCP 返回或参数格式错误");
            }
        });
    }
}

}  // namespace qlume
