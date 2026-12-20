#include "qlume/util/json_utils.hpp"

namespace qlume {

namespace {

// 把以字符串形式携带的数字安全转成 int64（支持负值）
std::int64_t parse_i64(const std::string& s) {
    if (s.empty()) return 0;
    try {
        return std::stoll(s);
    } catch (...) {
        return 0;
    }
}

}  // namespace

std::int64_t json_to_i64(const nlohmann::json& v) {
    if (v.is_string()) return parse_i64(v.get<std::string>());
    if (v.is_number_integer()) return v.get<std::int64_t>();
    if (v.is_number_unsigned()) return static_cast<std::int64_t>(v.get<std::uint64_t>());
    return 0;
}

std::int64_t json_field_i64(const nlohmann::json& obj, const char* key) {
    if (!obj.is_object()) return 0;
    const auto it = obj.find(key);
    if (it == obj.end()) return 0;
    return json_to_i64(*it);
}

std::string json_field_str(const nlohmann::json& obj, const char* key) {
    if (!obj.is_object()) return {};
    const auto it = obj.find(key);
    if (it == obj.end() || !it->is_string()) return {};
    return it->get<std::string>();
}

std::string extract_json_object(const std::string& s) {
    const auto a = s.find('{');
    const auto b = s.rfind('}');
    if (a == std::string::npos || b == std::string::npos || b < a) return {};
    return s.substr(a, b - a + 1);
}

}  // namespace qlume
