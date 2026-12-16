#ifndef NDEBUG
#include "Recording.h"

#include "MovementRecord.h"
#include "ServerPosition.h"

#include <GamePatterns.h>

#include <GWCA/Constants/Constants.h>
#include <GWCA/Context/AgentContext.h>
#include <GWCA/GameContainers/Array.h>
#include <GWCA/GameEntities/Agent.h>
#include <GWCA/Managers/AgentMgr.h>
#include <GWCA/Managers/ChatMgr.h>
#include <GWCA/Managers/MapMgr.h>
#include <GWCA/Managers/StoCMgr.h>
#include <GWCA/Managers/UIMgr.h>
#include <GWCA/Packets/StoC.h>
#include <GWCA/Utilities/Hook.h>
#include <GWCA/Utilities/Hooker.h>

#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <format>
#include <initializer_list>
#include <mutex>
#include <span>
#include <thread>

namespace {
    enum class Kind : uint16_t {
        Session = 1,
        Templates,
        Frame,
        OwnAgent,
        OwnMovement,
        Agents,
        Movements,
        ServerPacket,
        ServerPacketHeader,
        ClientPacket,
        UiMessage,
        Mark,
        End,
        Estimate,
        Clocks,
        OwnPrediction,
    };

    struct RecordHeader {
        uint16_t kind;
        uint16_t reserved;
        uint32_t size;
    };

    struct FileHeader {
        char magic[8] = {'G', 'W', 'S', 'T', 'U', 'C', 'K', '\0'};
        uint32_t version = 1;
        uint32_t size = sizeof(FileHeader);
    };

    enum Capture : uint32_t {
        ServerPackets = 0x1,
        ClientPackets = 0x2,
    };

    struct SessionInfo {
        int64_t qpc_frequency;
        int64_t qpc_start;
        uint64_t utc_start;
        uint32_t process_id;
        uint32_t gw_build;
        uint32_t own_agent_bytes;
        uint32_t movement_bytes;
        uint32_t agent_state_bytes;
        uint32_t captures;
        char plugin_version[16];
    };
    static_assert(sizeof(SessionInfo) == 64);

    struct FrameInfo {
        int64_t qpc;
        uint32_t instance_time;
        uint32_t map_id;
        uint32_t instance_type;
        uint32_t controlled_agent_id;
        uint32_t target_id;
        uint32_t observing_id;
        uint32_t is_typing;
        uint32_t reserved;
    };
    static_assert(sizeof(FrameInfo) == 40);

    struct AgentState {
        uint32_t agent_id;
        uint32_t type;
        uint32_t type_map;
        uint32_t model_state;
        uint32_t effects;
        uint32_t login_number;
        uint32_t animation_code;
        uint32_t animation_id;
        uint16_t player_number;
        uint16_t agent_model_type;
        uint16_t weapon_type;
        uint16_t skill;
        uint8_t allegiance;
        uint8_t primary;
        uint8_t secondary;
        uint8_t level;
        float hp;
        float x;
        float y;
        float z;
        uint32_t plane;
        float move_x;
        float move_y;
        float rotation;
        float width;
        float height;
        float animation_speed;
        float weapon_attack_speed;
        float attack_speed_modifier;
    };
    static_assert(sizeof(AgentState) == 96);

    struct EndInfo {
        int64_t qpc;
        uint64_t utc_end;
        uint32_t server_packets;
        uint32_t client_packets;
        uint32_t marks;
        uint32_t reserved;
    };
    static_assert(sizeof(EndInfo) == 32);

    enum EstimateFlags : uint32_t {
        EstimateValid = 0x1,
        EstimateMoving = 0x2,
    };

    struct EstimateInfo {
        float server_x;
        float server_y;
        float offset;
        uint32_t flags;
    };
    static_assert(sizeof(EstimateInfo) == 16);

    struct HandlerEntry {
        const uint32_t* fields;
        uint32_t field_count;
        void* handler;
    };

    struct Codec {
        uint8_t h0000[0x2C];
        GW::Array<HandlerEntry> handlers;
    };

    struct StoCServer {
        uint8_t h0000[8];
        Codec* codec;
    };

    struct RecordedUiMessage {
        GW::UI::UIMessage message;
        uint32_t bytes;
    };

    // AgentMovement is only mapped up to +0x80; the rest is recorded to find what the client knows about the server's position.
    constexpr size_t movement_bytes = 0x100;
    constexpr int64_t frames_per_second = 60;
    constexpr int64_t agent_snapshots_per_second = 20;
    constexpr int64_t movement_snapshots_per_second = 4;
    constexpr float movement_snapshot_range = GW::Constants::Range::Spirit;
    constexpr uint32_t max_client_packet = 0x1000;
    constexpr int32_t max_server_packet = 0x4000;
    constexpr size_t max_headers = 1024;
    constexpr uint32_t max_template_fields = 256;
    constexpr size_t flush_threshold = 1 << 20;
    constexpr int32_t unknown_packet_size = -1;

    constexpr RecordedUiMessage recorded_ui_messages[] = {
        {GW::UI::UIMessage::kKeyDown, sizeof(GW::UI::UIPacket::kKeyAction)},
        {GW::UI::UIMessage::kKeyUp, sizeof(GW::UI::UIPacket::kKeyAction)},
        {GW::UI::UIMessage::kMouseClick, sizeof(GW::UI::UIPacket::kMouseClick)},
        {GW::UI::UIMessage::kChangeTarget, sizeof(GW::UI::UIPacket::kChangeTarget)},
        {GW::UI::UIMessage::kSendChangeTarget, sizeof(GW::UI::UIPacket::kSendChangeTarget)},
        {GW::UI::UIMessage::kSendCallTarget, sizeof(GW::UI::UIPacket::kSendCallTarget)},
        {GW::UI::UIMessage::kSendWorldAction, sizeof(GW::UI::UIPacket::kSendWorldAction)},
    };

    using SendPacket_pt = void(__cdecl*)(uint32_t context, uint32_t size, void* packet);
    SendPacket_pt SendPacket_Func = nullptr;
    SendPacket_pt SendPacket_Ret = nullptr;
    bool client_hook_created = false;
    uintptr_t client_server_global = 0;
    uintptr_t server_global = 0;

    std::mutex write_mutex;
    std::condition_variable write_signal;
    std::vector<uint8_t> pending;
    std::FILE* file = nullptr;
    std::thread writer;
    bool accepting = false;
    bool stop_writer = false;

    std::atomic<bool> recording = false;
    std::atomic<bool> capturing_client_packets = false;
    std::atomic<uint64_t> written_bytes = 0;
    std::atomic<uint32_t> server_packets = 0;
    std::atomic<uint32_t> client_packets = 0;
    std::atomic<uint32_t> marks = 0;
    std::atomic<int64_t> start_qpc = 0;

    std::mutex file_name_mutex;
    std::wstring file_name;

    std::array<int32_t, max_headers> packet_sizes{};
    GW::HookEntry server_packet_entry;
    GW::HookEntry ui_message_entry;

    int64_t last_frame = 0;
    int64_t last_agent_snapshot = 0;
    int64_t last_movement_snapshot = 0;

    int64_t Frequency()
    {
        LARGE_INTEGER frequency;
        QueryPerformanceFrequency(&frequency);
        return frequency.QuadPart;
    }

    template <typename T>
    std::span<const uint8_t> Bytes(const T& value)
    {
        return {reinterpret_cast<const uint8_t*>(&value), sizeof(T)};
    }

    std::span<const uint8_t> Bytes(const void* data, const size_t size)
    {
        return {static_cast<const uint8_t*>(data), size};
    }

    void Put(std::span<const uint8_t> bytes)
    {
        pending.insert(pending.end(), bytes.begin(), bytes.end());
    }

    void Append(const Kind kind, const std::initializer_list<std::span<const uint8_t>> parts)
    {
        uint32_t size = 0;
        for (const auto& part : parts) {
            size += static_cast<uint32_t>(part.size());
        }
        const RecordHeader header{static_cast<uint16_t>(kind), 0, size};
        std::lock_guard lock(write_mutex);
        if (!accepting) {
            return;
        }
        Put(Bytes(header));
        for (const auto& part : parts) {
            Put(part);
        }
        written_bytes += sizeof(header) + size;
        if (pending.size() >= flush_threshold) {
            write_signal.notify_one();
        }
    }

    void WriterLoop()
    {
        std::vector<uint8_t> chunk;
        std::unique_lock lock(write_mutex);
        while (true) {
            write_signal.wait_for(lock, std::chrono::milliseconds(250), [] { return stop_writer || pending.size() >= flush_threshold; });
            const auto stopping = stop_writer;
            chunk.swap(pending);
            lock.unlock();
            if (!chunk.empty()) {
                std::fwrite(chunk.data(), 1, chunk.size(), file);
                chunk.clear();
            }
            lock.lock();
            if (stopping && pending.empty()) {
                return;
            }
        }
    }

    uint64_t UtcNow()
    {
        FILETIME now;
        GetSystemTimePreciseAsFileTime(&now);
        return static_cast<uint64_t>(now.dwHighDateTime) << 32 | now.dwLowDateTime;
    }

    uint32_t GameBuild()
    {
        const auto base = reinterpret_cast<const uint8_t*>(GetModuleHandleW(nullptr));
        const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
        return nt->FileHeader.TimeDateStamp;
    }

    std::wstring NewFileName()
    {
        SYSTEMTIME now;
        GetLocalTime(&now);
        return std::format(L"{:04}-{:02}-{:02}_{:02}-{:02}-{:02}_{}.gwrec", now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond, GetCurrentProcessId());
    }

    const GW::Array<HandlerEntry>* ServerHandlers()
    {
        if (!server_global) {
            return nullptr;
        }
        const auto server = *reinterpret_cast<StoCServer* const*>(server_global);
        if (!GamePatterns::IsReadable(server, sizeof(StoCServer)) || !GamePatterns::IsReadable(server->codec, sizeof(Codec))) {
            return nullptr;
        }
        const auto& handlers = server->codec->handlers;
        if (!handlers.size() || handlers.size() > max_headers || !GamePatterns::IsReadable(handlers.begin(), handlers.size() * sizeof(HandlerEntry))) {
            return nullptr;
        }
        return &handlers;
    }

    bool IsReadableTemplate(const HandlerEntry& entry)
    {
        return entry.fields && entry.field_count && entry.field_count <= max_template_fields && GamePatterns::IsReadable(entry.fields, entry.field_count * sizeof(uint32_t));
    }

    uint32_t Align(const uint32_t offset, const uint32_t alignment)
    {
        return (offset + alignment - 1) / alignment * alignment;
    }

    // Parsed packets have a fixed layout, as GWCA's packet structs show: scalars are dwords, text and lists take their maximum length.
    int32_t FieldsSize(const uint32_t* fields, const uint32_t count)
    {
        uint32_t offset = 0;
        for (uint32_t i = 0; i < count; ++i) {
            const auto type = fields[i] & 0xF;
            const auto element_size = 1u << (fields[i] >> 4 & 0x3);
            const auto length = fields[i] >> 8 & 0xFFFF;
            switch (type) {
                case 0:
                case 1:
                    offset = Align(offset, 4) + 4;
                    break;
                case 2:
                    offset = Align(offset, 4) + 8;
                    break;
                case 3:
                    offset = Align(offset, 4) + 12;
                    break;
                case 4:
                case 8:
                    offset = length == 1 || length == 2 || length == 4 ? Align(offset, 4) + 4 : offset + length;
                    break;
                case 5:
                case 9:
                    offset += length;
                    break;
                case 6:
                case 10:
                    break;
                case 7:
                    offset = Align(offset, 2) + length * 2;
                    break;
                case 11:
                    offset = Align(offset, 4) + 4 + length * element_size;
                    break;
                case 12: {
                    const auto nested = FieldsSize(fields + i + 1, count - i - 1);
                    return nested < 0 ? unknown_packet_size : static_cast<int32_t>(Align(offset, 4) + 4 + length * Align(static_cast<uint32_t>(nested), 4));
                }
                default:
                    return unknown_packet_size;
            }
        }
        return static_cast<int32_t>(offset);
    }

    int32_t PacketSize(const HandlerEntry& entry)
    {
        if (!IsReadableTemplate(entry)) {
            return unknown_packet_size;
        }
        const auto fields = FieldsSize(entry.fields + 1, entry.field_count - 1);
        if (fields < 0) {
            return unknown_packet_size;
        }
        const auto size = static_cast<int32_t>(sizeof(uint32_t) + Align(static_cast<uint32_t>(fields), 4));
        return size <= max_server_packet ? size : unknown_packet_size;
    }

    void __cdecl OnServerPacket(GW::HookStatus*, GW::Packet::StoC::PacketBase* packet, void*)
    {
        const auto now = Recording::Now();
        const auto header = packet->header;
        ++server_packets;
        const auto size = header < packet_sizes.size() ? packet_sizes[header] : unknown_packet_size;
        if (size > 0 && GamePatterns::IsReadable(packet, static_cast<size_t>(size))) {
            Append(Kind::ServerPacket, {Bytes(now), Bytes(packet, static_cast<size_t>(size))});
        }
        else {
            Append(Kind::ServerPacketHeader, {Bytes(now), Bytes(header)});
        }
    }

    bool StartServerCapture()
    {
        const auto handlers = ServerHandlers();
        if (!handlers) {
            return false;
        }
        std::vector<uint8_t> templates;
        const auto put = [&templates](const std::span<const uint8_t> bytes) { templates.insert(templates.end(), bytes.begin(), bytes.end()); };
        packet_sizes.fill(unknown_packet_size);
        for (uint32_t header = 0; header < handlers->size(); ++header) {
            const auto& entry = handlers->at(header);
            const auto field_count = IsReadableTemplate(entry) ? entry.field_count : 0;
            put(Bytes(header));
            put(Bytes(field_count));
            if (field_count) {
                put(Bytes(entry.fields, field_count * sizeof(uint32_t)));
            }
            packet_sizes[header] = PacketSize(entry);
            GW::StoC::RegisterPacketCallback(&server_packet_entry, header, OnServerPacket, nullptr, -0x8000);
        }
        Append(Kind::Templates, {Bytes(templates.data(), templates.size())});
        return true;
    }

    void __cdecl OnSendPacket(const uint32_t context, const uint32_t size, void* packet)
    {
        GW::Hook::EnterHook();
        if (capturing_client_packets && packet && size >= sizeof(uint32_t) && size <= max_client_packet && context == *reinterpret_cast<const uint32_t*>(client_server_global)) {
            ++client_packets;
            Append(Kind::ClientPacket, {Bytes(Recording::Now()), Bytes(size), Bytes(packet, size)});
        }
        SendPacket_Ret(context, size, packet);
        GW::Hook::LeaveHook();
    }

    void __cdecl OnUiMessage(GW::HookStatus*, const GW::UI::UIMessage message_id, void* wparam, void*, void*)
    {
        const auto is_key = message_id == GW::UI::UIMessage::kKeyDown || message_id == GW::UI::UIMessage::kKeyUp;
        if (is_key && GW::Chat::GetIsTyping()) {
            return;
        }
        const auto found = std::ranges::find(recorded_ui_messages, message_id, &RecordedUiMessage::message);
        const auto bytes = found != std::end(recorded_ui_messages) && GamePatterns::IsReadable(wparam, found->bytes) ? found->bytes : 0;
        const auto now = Recording::Now();
        const auto message = static_cast<uint32_t>(message_id);
        const auto wparam_value = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(wparam));
        Append(Kind::UiMessage, {Bytes(now), Bytes(message), Bytes(wparam_value), Bytes(wparam, bytes)});
    }

    AgentState Describe(const GW::AgentLiving& agent)
    {
        return {
            .agent_id = agent.agent_id,
            .type = agent.type,
            .type_map = agent.type_map,
            .model_state = agent.model_state,
            .effects = agent.effects,
            .login_number = agent.login_number,
            .animation_code = agent.animation_code,
            .animation_id = agent.animation_id,
            .player_number = agent.player_number,
            .agent_model_type = agent.agent_model_type,
            .weapon_type = agent.weapon_type,
            .skill = agent.skill,
            .allegiance = static_cast<uint8_t>(agent.allegiance),
            .primary = static_cast<uint8_t>(agent.primary),
            .secondary = static_cast<uint8_t>(agent.secondary),
            .level = agent.level,
            .hp = agent.hp,
            .x = agent.pos.x,
            .y = agent.pos.y,
            .z = agent.z,
            .plane = agent.pos.zplane,
            .move_x = agent.move_x,
            .move_y = agent.move_y,
            .rotation = agent.rotation_angle,
            .width = agent.width1,
            .height = agent.height1,
            .animation_speed = agent.animation_length,
            .weapon_attack_speed = agent.weapon_attack_speed,
            .attack_speed_modifier = agent.attack_speed_modifier,
        };
    }

    void RecordAgents(const GW::AgentArray& agents)
    {
        std::vector<AgentState> states;
        states.reserve(agents.size());
        for (const auto agent : agents) {
            const auto living = agent ? agent->GetAsAgentLiving() : nullptr;
            if (living) {
                states.push_back(Describe(*living));
            }
        }
        const auto count = static_cast<uint32_t>(states.size());
        Append(Kind::Agents, {Bytes(count), Bytes(states.data(), states.size() * sizeof(AgentState))});
    }

    bool IsInMovementSnapshotRange(const GW::AgentLiving& agent, const GW::AgentLiving& own)
    {
        const auto dx = agent.pos.x - own.pos.x;
        const auto dy = agent.pos.y - own.pos.y;
        return dx * dx + dy * dy <= movement_snapshot_range * movement_snapshot_range;
    }

    void RecordMovements(const GW::AgentArray& agents, const GW::AgentLiving& own)
    {
        std::vector<uint8_t> records;
        uint32_t count = 0;
        for (const auto agent : agents) {
            const auto living = agent ? agent->GetAsAgentLiving() : nullptr;
            if (!living || living->agent_id == own.agent_id || !IsInMovementSnapshotRange(*living, own)) {
                continue;
            }
            const auto movement = MovementRecord(living->agent_id, movement_bytes);
            if (!movement) {
                continue;
            }
            const auto id = Bytes(living->agent_id);
            records.insert(records.end(), id.begin(), id.end());
            records.insert(records.end(), movement, movement + movement_bytes);
            ++count;
        }
        Append(Kind::Movements, {Bytes(count), Bytes(records.data(), records.size())});
    }

    bool IsDue(int64_t& last, const int64_t now, const int64_t per_second)
    {
        if (now - last < Frequency() / per_second) {
            return false;
        }
        last = now;
        return true;
    }

    void RecordFrame(const int64_t now)
    {
        const auto instance_type = GW::Map::GetInstanceType();
        const FrameInfo frame{
            .qpc = now,
            .instance_time = GW::Map::GetInstanceTime(),
            .map_id = static_cast<uint32_t>(GW::Map::GetMapID()),
            .instance_type = static_cast<uint32_t>(instance_type),
            .controlled_agent_id = GW::Agents::GetControlledCharacterId(),
            .target_id = GW::Agents::GetTargetId(),
            .observing_id = GW::Agents::GetObservingId(),
            .is_typing = GW::Chat::GetIsTyping(),
            .reserved = 0,
        };
        Append(Kind::Frame, {Bytes(frame)});
        if (instance_type == GW::Constants::InstanceType::Loading) {
            return;
        }
        const auto own = GW::Agents::GetControlledCharacter();
        if (!own) {
            return;
        }
        Append(Kind::OwnAgent, {Bytes(own->agent_id), Bytes(own, sizeof(GW::AgentLiving))});
        if (const auto movement = MovementRecord(own->agent_id, movement_bytes)) {
            Append(Kind::OwnMovement, {Bytes(own->agent_id), Bytes(movement, movement_bytes)});
        }
        const auto estimate = ServerPosition::Current();
        const EstimateInfo estimate_info{
            .server_x = estimate.server.x,
            .server_y = estimate.server.y,
            .offset = estimate.offset,
            .flags = (estimate.valid ? EstimateValid : 0u) | (estimate.moving ? EstimateMoving : 0u),
        };
        Append(Kind::Estimate, {Bytes(estimate_info)});
        const auto clocks = ReadEngineClocks();
        Append(Kind::Clocks, {Bytes(clocks.server_mirror), Bytes(clocks.prediction)});
        if (const auto prediction = PredictionRecord(own->agent_id, movement_bytes)) {
            Append(Kind::OwnPrediction, {Bytes(own->agent_id), Bytes(prediction, movement_bytes)});
        }
        const auto agents = GW::Agents::GetAgentArray();
        if (!agents) {
            return;
        }
        if (IsDue(last_agent_snapshot, now, agent_snapshots_per_second)) {
            RecordAgents(*agents);
        }
        if (IsDue(last_movement_snapshot, now, movement_snapshots_per_second)) {
            RecordMovements(*agents, *own);
        }
    }

    void OpenWriter(std::FILE* opened)
    {
        std::lock_guard lock(write_mutex);
        file = opened;
        pending.clear();
        pending.reserve(flush_threshold * 2);
        Put(Bytes(FileHeader{}));
        written_bytes = sizeof(FileHeader);
        accepting = true;
        stop_writer = false;
        writer = std::thread(WriterLoop);
    }

    void CloseWriter()
    {
        {
            std::lock_guard lock(write_mutex);
            accepting = false;
            stop_writer = true;
        }
        write_signal.notify_one();
        if (writer.joinable()) {
            writer.join();
        }
        std::fclose(file);
        file = nullptr;
    }
}

namespace Recording {
    void Initialize()
    {
        server_global = GamePatterns::FindStoCGameServer();
        client_server_global = GamePatterns::FindGameServerObject();
        SendPacket_Func = reinterpret_cast<SendPacket_pt>(GamePatterns::FindSendPacket());
        if (SendPacket_Func && client_server_global) {
            client_hook_created = GW::Hook::CreateHook(&SendPacket_Func, &OnSendPacket, &SendPacket_Ret) == 0;
        }
    }

    void Terminate()
    {
        Stop();
        if (client_hook_created) {
            GW::Hook::DisableHooks(SendPacket_Func);
            GW::Hook::RemoveHook(SendPacket_Func);
            client_hook_created = false;
        }
    }

    void Update()
    {
        const auto now = Now();
        if (recording && IsDue(last_frame, now, frames_per_second)) {
            RecordFrame(now);
        }
    }

    std::filesystem::path Start(const std::filesystem::path& folder, const std::string_view plugin_version)
    {
        if (recording) {
            return {};
        }
        std::error_code error;
        std::filesystem::create_directories(folder, error);
        const auto name = NewFileName();
        const auto path = folder / name;
        const auto opened = _wfopen(path.c_str(), L"wb");
        if (!opened) {
            return {};
        }
        {
            std::lock_guard lock(file_name_mutex);
            file_name = name;
        }
        server_packets = 0;
        client_packets = 0;
        marks = 0;
        last_frame = 0;
        last_agent_snapshot = 0;
        last_movement_snapshot = 0;
        start_qpc = Now();
        OpenWriter(opened);

        const auto server_capture = ServerHandlers() != nullptr;
        SessionInfo session{
            .qpc_frequency = Frequency(),
            .qpc_start = start_qpc,
            .utc_start = UtcNow(),
            .process_id = GetCurrentProcessId(),
            .gw_build = GameBuild(),
            .own_agent_bytes = sizeof(GW::AgentLiving),
            .movement_bytes = movement_bytes,
            .agent_state_bytes = sizeof(AgentState),
            .captures = (server_capture ? ServerPackets : 0u) | (client_hook_created ? ClientPackets : 0u),
            .plugin_version = {},
        };
        std::memcpy(session.plugin_version, plugin_version.data(), std::min(plugin_version.size(), sizeof(session.plugin_version) - 1));
        Append(Kind::Session, {Bytes(session)});

        if (server_capture) {
            StartServerCapture();
        }
        for (const auto& recorded : recorded_ui_messages) {
            GW::UI::RegisterUIMessageCallback(&ui_message_entry, recorded.message, OnUiMessage, nullptr, -0x8000);
        }
        if (client_hook_created) {
            GW::Hook::EnableHooks(SendPacket_Func);
            capturing_client_packets = true;
        }
        recording = true;
        return path;
    }

    void Stop()
    {
        if (!recording) {
            return;
        }
        recording = false;
        capturing_client_packets = false;
        GW::StoC::RemoveCallbacks(&server_packet_entry);
        for (const auto& recorded : recorded_ui_messages) {
            GW::UI::RemoveUIMessageCallback(&ui_message_entry, recorded.message);
        }
        if (client_hook_created) {
            GW::Hook::DisableHooks(SendPacket_Func);
        }
        const EndInfo end{Now(), UtcNow(), server_packets, client_packets, marks, 0};
        Append(Kind::End, {Bytes(end)});
        CloseWriter();
    }

    uint32_t Mark(const int64_t timestamp, const std::string_view note)
    {
        if (!recording) {
            return 0;
        }
        const uint32_t index = ++marks;
        Append(Kind::Mark, {Bytes(timestamp), Bytes(index), Bytes(note.data(), note.size())});
        return index;
    }

    bool IsRecording()
    {
        return recording;
    }

    Stats GetStats()
    {
        Stats stats{
            .recording = recording,
            .seconds = recording ? SecondsSinceStart(Now()) : 0,
            .bytes = written_bytes,
            .marks = marks,
            .server_packets = server_packets,
            .client_packets = client_packets,
            .file_name = {},
        };
        std::lock_guard lock(file_name_mutex);
        stats.file_name = file_name;
        return stats;
    }

    int64_t Now()
    {
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        return now.QuadPart;
    }

    double SecondsSinceStart(const int64_t timestamp)
    {
        return static_cast<double>(timestamp - start_qpc) / static_cast<double>(Frequency());
    }

    std::vector<std::wstring> UnavailableFeatures()
    {
        std::vector<std::wstring> features;
        if (!server_global) {
            features.emplace_back(L"recording server packets");
        }
        if (!client_hook_created) {
            features.emplace_back(L"recording client packets");
        }
        return features;
    }
}
#endif
