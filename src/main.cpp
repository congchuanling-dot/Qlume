#include <iostream>

#include "config.hpp"

int main(int argc, char* argv[]) {
    const bool check_only = argc > 1 && std::string{argv[1]} == "--check";

    const auto cfg = qlume::load_config("config/config.json");
    if (!cfg) {
        std::cerr << "无法加载配置 config/config.json（先复制 example 并填写）\n";
        return 1;
    }
    const auto err = qlume::validate_config(*cfg);
    if (!err.empty()) {
        std::cerr << "配置错误: " << err << '\n';
        return 1;
    }

    if (check_only) {
        std::cout << "config check OK\n";
        return 0;
    }

    std::cout << "Qlume 配置加载成功，模型=" << cfg->ai.model << '\n';
    return 0;
}
