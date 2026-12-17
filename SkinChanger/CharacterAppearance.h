#pragma once

#include <cstdint>
#include <map>
#include <string>

namespace CharacterAppearance {
    using Overrides = std::map<std::string, uint32_t>;

    void Initialize();
    void Terminate();
    [[nodiscard]] bool CanApplyImmediately();
    [[nodiscard]] std::string CurrentCharacterId();
    [[nodiscard]] std::map<std::string, Overrides> GetAll();
    void SetAll(std::map<std::string, Overrides> overrides);
    void Draw();
}
