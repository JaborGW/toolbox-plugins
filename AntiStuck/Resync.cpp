#include "Resync.h"

#include "MovementRecord.h"
#include "Timing.h"

#include <GamePatterns.h>

#include <GWCA/GameEntities/Agent.h>
#include <GWCA/Managers/AgentMgr.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstring>

namespace {
    using ResyncAll_pt = void(__cdecl*)();

    constexpr double max_wait_seconds = 0.5;
    constexpr size_t mirror_stop_time_offset = offsetof(GW::AgentMovement, stop_time);

    ResyncAll_pt resync_all = nullptr;
    std::atomic<int64_t> requested_at = 0;
    std::atomic<Resync::Trigger> requested_trigger = Resync::Trigger::Manual;
    int64_t above_since = 0;
    int64_t last_resync = 0;

    // Gw.exe's resync restarts the player's movement only when the client clock isn't behind the server mirror's clock.
    bool ResyncWouldStopPlayer(const uint32_t agent_id, const EngineClocks& clocks)
    {
        const auto mirror = MovementRecord(agent_id, mirror_stop_time_offset + sizeof(uint32_t));
        if (!mirror) {
            return false;
        }
        uint32_t stop_time;
        std::memcpy(&stop_time, mirror + mirror_stop_time_offset, sizeof(stop_time));
        const auto mirror_moving = stop_time && static_cast<int32_t>(stop_time - clocks.prediction) >= 0;
        return mirror_moving && static_cast<int32_t>(clocks.prediction - clocks.server_mirror) < 0;
    }

    void RequestAutomaticResync(const ServerPosition::Estimate& estimate, const Resync::AutomaticSettings& automatic, const int64_t now)
    {
        if (!automatic.enabled || !estimate.valid || estimate.offset < std::max(automatic.distance, Resync::minimum_automatic_distance)) {
            above_since = 0;
            return;
        }
        if (!above_since) {
            above_since = now;
        }
        const auto held = Timing::SecondsBetween(above_since, now) >= Resync::automatic_hold_seconds;
        const auto rested = !last_resync || Timing::SecondsBetween(last_resync, now) >= Resync::automatic_cooldown_seconds;
        if (held && rested && !requested_at) {
            Resync::Request(Resync::Trigger::Automatic);
        }
    }
}

namespace Resync {
    void Initialize()
    {
        resync_all = reinterpret_cast<ResyncAll_pt>(GamePatterns::FindResyncAll());
    }

    bool IsAvailable()
    {
        return resync_all != nullptr;
    }

    void Request(const Trigger trigger)
    {
        requested_trigger = trigger;
        requested_at = Timing::Now();
    }

    std::optional<Result> Update(const ServerPosition::Estimate& estimate, const AutomaticSettings& automatic)
    {
        const auto now = Timing::Now();
        RequestAutomaticResync(estimate, automatic, now);
        const int64_t requested = requested_at;
        if (!requested) {
            return std::nullopt;
        }
        Result result{.trigger = requested_trigger, .gap_before = estimate.offset};
        const auto own = GW::Agents::GetControlledCharacter();
        if (!resync_all || !own || !estimate.valid) {
            requested_at = 0;
            return result;
        }
        const auto clocks = ReadEngineClocks();
        result.waited_seconds = Timing::SecondsBetween(requested, now);
        result.gave_up_waiting = ResyncWouldStopPlayer(own->agent_id, clocks);
        if (result.gave_up_waiting && result.waited_seconds < max_wait_seconds) {
            return std::nullopt;
        }
        requested_at = 0;
        resync_all();
        last_resync = now;
        above_since = 0;
        result.performed = true;
        result.server_clock_lead = static_cast<int32_t>(clocks.server_mirror - clocks.prediction);
        return result;
    }
}
