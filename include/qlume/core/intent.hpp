#pragma once

#include <string>
#include <unordered_map>

namespace qlume {

// 只做本地判定。群聊自动接话还需要同人、同群和有效时间窗。
enum class Intervention { kNone, kStop, kReplace, kAppend };
bool simple_greeting(const std::string& text);
Intervention intervention(const std::string& text);
bool natural_followup(const std::string& text);

enum class ChatIntent { kChat, kDigest, kPlan, kDraw, kMcp, kReminder };
struct ChatRequest {
    ChatIntent intent = ChatIntent::kChat;
    std::string argument;
};
ChatRequest understand_request(const std::string& text, bool group);

enum class Route { kMain, kFast, kVision };
struct TurnPlan {
    Route route = Route::kMain;
    bool verify = false;
    bool small_talk = false;
    std::string guidance;
};
TurnPlan plan_turn(const std::string& text, bool images, bool group, bool has_history);

// 归一化的稀疏词项向量，混合字、双字、英文词和同义词。
using TextVector = std::unordered_map<std::string, double>;
TextVector vectorize(const std::string& text);
double cosine(const TextVector& a, const TextVector& b);

}  // namespace qlume
