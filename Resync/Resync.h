#pragma once

#include "ServerPosition.h"

#include <GwcaContracts.h>

#include <cstdint>
#include <optional>

namespace Resync {
    enum class Trigger : uint32_t {
        Manual,
        Automatic,
    };

    struct Result {
        Trigger trigger = Trigger::Manual;
        bool performed = false;
        float gap_before = 0;
        double waited_seconds = 0;
        int32_t server_clock_lead = 0;
        bool gave_up_waiting = false;
    };

    struct AutomaticSettings {
        bool enabled = false;
        float distance = 0;
    };

    inline constexpr float minimum_automatic_distance = 75.f;
    inline constexpr double automatic_hold_seconds = 0.25;
    inline constexpr double automatic_cooldown_seconds = 1.0;

    void Initialize();
    [[nodiscard]] bool IsAvailable();
    void Request(Trigger trigger);

    std::optional<Result> Update(const ServerPosition::Estimate& estimate, const AutomaticSettings& automatic) GWCA_GAME_THREAD;
}
