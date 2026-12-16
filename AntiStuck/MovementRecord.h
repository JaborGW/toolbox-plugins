#pragma once

#include <GamePatterns.h>

#include <GWCA/Context/AgentContext.h>
#include <GWCA/GameContainers/Array.h>

#include <cstddef>
#include <cstdint>
#include <cstring>

// The engine keeps two records per agent: the server mirror in agent_movement and the client's prediction in agent_array1,
// each with its own clock; the server mirror's clock is not mapped by GWCA.
inline constexpr size_t server_mirror_clock_offset = 0x148;

inline const uint8_t* MovementRecord(const uint32_t agent_id, const size_t bytes)
{
    const auto context = GW::GetAgentContext();
    if (!context || agent_id >= context->agent_movement.size()) {
        return nullptr;
    }
    const auto movement = context->agent_movement[agent_id];
    return GamePatterns::IsReadable(movement, bytes) ? reinterpret_cast<const uint8_t*>(movement) : nullptr;
}

inline const uint8_t* PredictionRecord(const uint32_t agent_id, const size_t bytes)
{
    const auto context = GW::GetAgentContext();
    if (!context || agent_id >= context->agent_array1.size()) {
        return nullptr;
    }
    const auto prediction = context->agent_array1[agent_id];
    return GamePatterns::IsReadable(prediction, bytes) ? reinterpret_cast<const uint8_t*>(prediction) : nullptr;
}

struct EngineClocks {
    uint32_t server_mirror = 0;
    uint32_t prediction = 0;
};

inline EngineClocks ReadEngineClocks()
{
    const auto context = GW::GetAgentContext();
    if (!context) {
        return {};
    }
    EngineClocks clocks;
    std::memcpy(&clocks.server_mirror, reinterpret_cast<const uint8_t*>(context) + server_mirror_clock_offset, sizeof(clocks.server_mirror));
    clocks.prediction = context->instance_timer;
    return clocks;
}
