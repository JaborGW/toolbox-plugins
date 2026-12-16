#include "ServerPosition.h"

#include "MovementRecord.h"
#include "Recording.h"

#include <GWCA/Constants/Constants.h>
#include <GWCA/GameEntities/Agent.h>
#include <GWCA/Managers/AgentMgr.h>
#include <GWCA/Managers/MapMgr.h>
#include <GWCA/Managers/StoCMgr.h>
#include <GWCA/Packets/Opcodes.h>
#include <GWCA/Packets/StoC.h>
#include <GWCA/Utilities/Hook.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <optional>

namespace {
    struct Point {
        float x = 0;
        float y = 0;
        bool operator==(const Point&) const = default;
    };

    struct Segment {
        Point start;
        Point destination;
        int64_t since = 0;
    };

    // AgentMovement fields GWCA doesn't map, identified by comparing two clients' recordings of the same character.
    constexpr size_t base_speed_offset = 0x5C;
    constexpr size_t speed_factor_offset = 0x60;
    constexpr size_t position_at_update_offset = 0x68;
    constexpr size_t destination_offset = 0x88;
    constexpr size_t required_bytes = destination_offset + sizeof(Point);
    constexpr double update_follows_packet_within_seconds = 0.1;
    constexpr uint32_t movement_headers[] = {GAME_SMSG_AGENT_MOVE_TO_POINT, GAME_SMSG_AGENT_STOP_MOVING, GAME_SMSG_AGENT_UPDATE_POSITION};

    GW::HookEntry packet_entry;
    uint32_t tracked_agent = 0;
    GW::Constants::MapID tracked_map{};
    std::optional<Segment> segment;
    int64_t last_move = 0;
    int64_t last_stop = 0;
    int64_t last_teleport = 0;
    Point teleport_position;

    std::mutex estimate_mutex;
    ServerPosition::Estimate current;

    Point ReadPoint(const uint8_t* bytes)
    {
        Point point;
        std::memcpy(&point, bytes, sizeof(point));
        return point;
    }

    float ReadFloat(const uint8_t* bytes)
    {
        float value;
        std::memcpy(&value, bytes, sizeof(value));
        return value;
    }

    bool IsFinite(const Point& point)
    {
        return std::isfinite(point.x) && std::isfinite(point.y);
    }

    double SecondsBetween(const int64_t from, const int64_t to)
    {
        return Recording::SecondsSinceStart(to) - Recording::SecondsSinceStart(from);
    }

    void __cdecl OnMovementPacket(GW::HookStatus*, GW::Packet::StoC::PacketBase* packet, void*)
    {
        const auto fields = reinterpret_cast<const uint32_t*>(packet);
        if (fields[1] != GW::Agents::GetControlledCharacterId()) {
            return;
        }
        const auto now = Recording::Now();
        switch (packet->header) {
            case GAME_SMSG_AGENT_MOVE_TO_POINT:
                last_move = now;
                break;
            case GAME_SMSG_AGENT_STOP_MOVING:
                last_stop = now;
                break;
            case GAME_SMSG_AGENT_UPDATE_POSITION:
                last_teleport = now;
                teleport_position = ReadPoint(reinterpret_cast<const uint8_t*>(fields + 2));
                break;
            default:
                break;
        }
    }

    void Reset(const uint32_t agent_id, const GW::Constants::MapID map_id)
    {
        tracked_agent = agent_id;
        tracked_map = map_id;
        segment.reset();
        last_move = 0;
        last_stop = 0;
        last_teleport = 0;
    }

    float ServerSpeed(const uint8_t* movement, const GW::AgentLiving& own)
    {
        const auto speed = ReadFloat(movement + base_speed_offset) * ReadFloat(movement + speed_factor_offset);
        return std::isfinite(speed) && speed > 0 ? speed : std::hypot(own.move_x, own.move_y);
    }

    std::optional<Point> EstimateServerPoint(const uint8_t* movement, const GW::AgentLiving& own, const int64_t now, bool& moving)
    {
        const auto start = ReadPoint(movement + position_at_update_offset);
        const auto destination = ReadPoint(movement + destination_offset);
        if (!segment || segment->start != start || segment->destination != destination) {
            const auto follows_packet = last_move && SecondsBetween(last_move, now) <= update_follows_packet_within_seconds;
            segment = Segment{start, destination, follows_packet ? last_move : now};
        }
        moving = last_move > last_stop;
        if (last_teleport > std::max(last_move, last_stop)) {
            return teleport_position;
        }
        if (!IsFinite(start)) {
            return std::nullopt;
        }
        const auto dx = destination.x - start.x;
        const auto dy = destination.y - start.y;
        const auto length = std::hypot(dx, dy);
        if (!moving || !std::isfinite(length) || length < 1.f) {
            return start;
        }
        const auto travelled = std::min(ServerSpeed(movement, own) * static_cast<float>(SecondsBetween(segment->since, now)), length);
        return Point{start.x + dx / length * travelled, start.y + dy / length * travelled};
    }
}

namespace ServerPosition {
    void Initialize()
    {
        for (const auto header : movement_headers) {
            GW::StoC::RegisterPacketCallback(&packet_entry, header, OnMovementPacket, nullptr, -0x8000);
        }
    }

    void Terminate()
    {
        GW::StoC::RemoveCallbacks(&packet_entry);
    }

    void Update()
    {
        ServerPosition::Estimate estimate;
        const auto own = GW::Agents::GetControlledCharacter();
        const auto loading = GW::Map::GetInstanceType() == GW::Constants::InstanceType::Loading;
        const auto movement = own && !loading && !GW::Agents::IsObserving() ? MovementRecord(own->agent_id, required_bytes) : nullptr;
        if (movement) {
            if (own->agent_id != tracked_agent || GW::Map::GetMapID() != tracked_map) {
                Reset(own->agent_id, GW::Map::GetMapID());
            }
            bool moving = false;
            if (const auto server = EstimateServerPoint(movement, *own, Recording::Now(), moving); server && IsFinite(*server)) {
                estimate.server = GW::GamePos(server->x, server->y, own->pos.zplane);
                estimate.client = own->pos;
                estimate.offset = std::hypot(server->x - own->pos.x, server->y - own->pos.y);
                estimate.valid = true;
                estimate.moving = moving;
            }
        }
        std::lock_guard lock(estimate_mutex);
        current = estimate;
    }

    Estimate Current()
    {
        std::lock_guard lock(estimate_mutex);
        return current;
    }
}
