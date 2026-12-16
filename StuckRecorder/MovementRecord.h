#pragma once

#include <GamePatterns.h>

#include <GWCA/Context/AgentContext.h>
#include <GWCA/GameContainers/Array.h>

#include <cstddef>
#include <cstdint>

inline const uint8_t* MovementRecord(const uint32_t agent_id, const size_t bytes)
{
    const auto context = GW::GetAgentContext();
    if (!context || agent_id >= context->agent_movement.size()) {
        return nullptr;
    }
    const auto movement = context->agent_movement[agent_id];
    return GamePatterns::IsReadable(movement, bytes) ? reinterpret_cast<const uint8_t*>(movement) : nullptr;
}
