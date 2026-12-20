#include "Recorder.h"

#ifndef NDEBUG

#include <GwcaContracts.h>
#include <PluginChat.h>

#include <GWCA/Constants/AgentIDs.h>
#include <GWCA/Constants/Constants.h>
#include <GWCA/Constants/Maps.h>
#include <GWCA/Context/AgentContext.h>
#include <GWCA/Context/WorldContext.h>
#include <GWCA/GameContainers/Array.h>
#include <GWCA/GameContainers/GamePos.h>
#include <GWCA/GameEntities/Agent.h>
#include <GWCA/GameEntities/NPC.h>
#include <GWCA/GameEntities/Player.h>
#include <GWCA/Managers/AgentMgr.h>
#include <GWCA/Managers/ChatMgr.h>
#include <GWCA/Managers/GameThreadMgr.h>
#include <GWCA/Managers/MapMgr.h>
#include <GWCA/Managers/MemoryMgr.h>
#include <GWCA/Packets/StoC.h>
#include <GWCA/Utilities/Hook.h>
#include <GWCA/stdlib/StoCMgr.h>

#include <Windows.h>

#include <imgui.h>

#include <PluginUtils.h>

#include <shellapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <format>
#include <iterator>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace {
    using Clock = std::chrono::steady_clock;

    constexpr int file_format_version = 1;
    constexpr uint32_t settle_delay_ms = 3000;
    constexpr uint32_t position_interval_ms = 250;
    constexpr uint32_t max_entries = 0x4000;
    constexpr uint32_t max_encoded_length = 32;
    constexpr uint32_t npc_agent_kind = 0x20000000;
    // Seen in game on 2026-12-20: the chamber's Dying Nightmares had model 2368, not GWCA's 2318.
    constexpr uint32_t dying_nightmare_models[] = {GW::Constants::ModelID::UW::DyingNightmare, 2368};
    constexpr auto capture_folder = L"AgentSnapshot";
    constexpr auto chat_sender = L"Nightmare Counter";

    enum class AutoStage { Off, AwaitingLoad, AwaitingSettle, Done };

    struct SeenAgent {
        uint32_t agent_type = 0;
        float x = 0;
        float y = 0;
        uint32_t time = 0;
    };

    struct Leg {
        bool walking = false;
        float x = 0;
        float y = 0;
        bool operator==(const Leg&) const = default;
    };

    struct Status {
        std::string file_name;
        std::vector<std::string> snapshots;
        size_t agents_seen = 0;
        std::vector<uint32_t> chamber_nightmare_ids;
        std::vector<uint32_t> other_nightmare_ids;
    };

    constexpr GW::Vec2f chamber[] = {{-2249.f, 4303.f}, {-3970.f, 5941.f}, {-1774.f, 12200.f}, {400.f, 12900.f}, {2000.f, 12900.f}, {2699.f, 12446.f}, {2092.f, 5843.f}};

    Recorder::Settings settings;

    std::wstring plugins_folder;
    GW::HookEntry packet_entry;
    GW::HookEntry command_entry;

    std::ofstream file;
    bool unflushed = false;
    std::vector<std::string> unwritten;
    Clock::time_point session_start;
    uint32_t snapshot_count = 0;
    AutoStage auto_stage = AutoStage::Off;
    uint32_t loaded_time = 0;
    uint32_t last_position_time = 0;
    std::map<uint32_t, SeenAgent> agents_seen;
    std::map<uint32_t, Leg> legs;

    std::atomic<bool> stopped_for_unload = false;
    std::mutex shared_mutex;
    Status status;
    std::vector<std::string> requested_labels;
    std::string hotkey_label;
    char label_buffer[64] = "";

    uint32_t SessionTime()
    {
        return static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - session_start).count());
    }

    void Write(const std::string& record) GWCA_GAME_THREAD
    {
        auto line = std::format(R"({{"ms":{},"t":{},{}}})", SessionTime(), GW::Map::GetInstanceTime(), record);
        if (file.is_open()) {
            file << line << '\n';
            unflushed = true;
        }
        else {
            unwritten.push_back(std::move(line));
        }
    }

    std::string Num(const float value)
    {
        return std::isfinite(value) ? std::format("{:.1f}", value) : "null";
    }

    bool IsReadable(const void* address, const size_t size)
    {
        MEMORY_BASIC_INFORMATION info;
        if (!address || !VirtualQuery(address, &info, sizeof(info)) || info.State != MEM_COMMIT || (info.Protect & (PAGE_NOACCESS | PAGE_GUARD))) {
            return false;
        }
        return static_cast<const uint8_t*>(address) + size <= static_cast<const uint8_t*>(info.BaseAddress) + info.RegionSize;
    }

    bool InChamber(const float x, const float y)
    {
        auto inside = false;
        for (size_t i = 0, previous = std::size(chamber) - 1; i < std::size(chamber); previous = i++) {
            const auto& a = chamber[i];
            const auto& b = chamber[previous];
            if ((a.y > y) != (b.y > y) && x < (b.x - a.x) * (y - a.y) / (b.y - a.y) + a.x) {
                inside = !inside;
            }
        }
        return inside;
    }

    template <typename T>
    bool IsZero(const T& value)
    {
        const auto bytes = reinterpret_cast<const uint8_t*>(&value);
        return std::all_of(bytes, bytes + sizeof(T), [](const uint8_t byte) { return byte == 0; });
    }

    std::string EncodedHex(const wchar_t* text)
    {
        std::string hex;
        for (uint32_t i = 0; i < max_encoded_length && IsReadable(text + i, sizeof(wchar_t)) && text[i]; ++i) {
            hex += std::format("{:04X}", static_cast<uint16_t>(text[i]));
        }
        return hex;
    }

    template <typename T>
    uint32_t EntryCount(const GW::Array<T>& array)
    {
        const auto count = array.m_buffer && array.valid() ? std::min(array.size(), max_entries) : 0u;
        return IsReadable(array.m_buffer, count * sizeof(T)) ? count : 0u;
    }

    template <typename T>
    std::string ArrayRecord(const uint32_t snap, const char* name, const GW::Array<T>& array)
    {
        return std::format(R"("type":"array","snap":{},"name":"{}","size":{},"capacity":{},"param":{},"entry_size":{})", snap, name, array.size(), array.capacity(),
            array.m_param, sizeof(T));
    }

    template <typename T>
    void WriteValues(const uint32_t snap, const char* name, const GW::Array<T*>& array, const bool values_are_pointers) GWCA_GAME_THREAD
    {
        std::string listed;
        for (uint32_t i = 0; i < EntryCount(array); ++i) {
            const auto value = reinterpret_cast<uintptr_t>(array.m_buffer[i]);
            if (values_are_pointers && !value) {
                continue;
            }
            listed += (listed.empty() ? "" : ",") + std::to_string(values_are_pointers ? i : value);
        }
        Write(ArrayRecord(snap, name, array) + std::format(R"(,"{}":[{}])", values_are_pointers ? "non_null" : "values", listed));
    }

    void WriteAgents(const uint32_t snap, const GW::AgentArray& agents) GWCA_GAME_THREAD
    {
        WriteValues(snap, "agents", agents, true);
        for (uint32_t i = 0; i < EntryCount(agents); ++i) {
            const auto agent = agents.m_buffer[i];
            if (!agent || !IsReadable(agent, sizeof(GW::Agent))) {
                continue;
            }
            auto record = std::format(R"("type":"agent","snap":{},"id":{},"agent_id":{},"agent_type":{},"x":{},"y":{},"plane":{},"z":{},"rotation":{},"timer":{},"timer2":{})",
                snap, i, agent->agent_id, agent->type, Num(agent->x), Num(agent->y), agent->plane, Num(agent->z), Num(agent->rotation_angle), agent->timer, agent->timer2);
            if (const auto living = agent->GetAsAgentLiving(); living && IsReadable(living, sizeof(GW::AgentLiving))) {
                agents_seen.try_emplace(i, SeenAgent{static_cast<uint32_t>(living->agent_model_type) << 16 | living->player_number, living->x, living->y});
                record += std::format(
                    R"(,"kind":"living","model":{},"model_type":{},"transmog":{},"allegiance":{},"level":{},"primary":{},"hp":{},"effects":{},"model_state":{},"type_map":{},"login_number":{},"animation":{})",
                    living->player_number, living->agent_model_type, living->transmog_npc_id, static_cast<uint32_t>(living->allegiance), living->level,
                    static_cast<uint32_t>(living->primary), Num(living->hp * 100.f), living->effects, living->model_state, living->type_map, living->login_number,
                    living->animation);
            }
            else if (const auto gadget = agent->GetAsAgentGadget(); gadget && IsReadable(gadget, sizeof(GW::AgentGadget))) {
                record += std::format(R"(,"kind":"gadget","gadget_id":{},"extra_type":{},"gadget_flags":{})", gadget->gadget_id, gadget->extra_type, gadget->gadget_flags);
            }
            else if (const auto item = agent->GetAsAgentItem(); item && IsReadable(item, sizeof(GW::AgentItem))) {
                record += std::format(R"(,"kind":"item","item_id":{},"owner":{})", item->item_id, item->owner);
            }
            Write(record);
        }
    }

    void WriteMovements(const uint32_t snap, const char* name, const GW::Array<GW::AgentMovement*>& movements) GWCA_GAME_THREAD
    {
        WriteValues(snap, name, movements, true);
        for (uint32_t i = 0; i < EntryCount(movements); ++i) {
            const auto movement = movements.m_buffer[i];
            if (!movement || !IsReadable(movement, sizeof(GW::AgentMovement))) {
                continue;
            }
            Write(std::format(
                R"("type":"movement","snap":{},"array":"{}","id":{},"agent_id":{},"agent_type":{},"agent_def":{},"flags":{},"world":{},"x":{},"y":{},"plane":{},"position_time":{},"stop_time":{},"max_speed":{},"speed_modifier":{},"dest_x":{},"dest_y":{},"target":{},"h0014":{})",
                snap, name, i, movement->agent_id, movement->agent_type, movement->agentDef, movement->flags, movement->world, Num(movement->position.x),
                Num(movement->position.y), movement->position.zplane, movement->position_time, movement->stop_time, Num(movement->max_speed),
                Num(movement->speed_modifier), Num(movement->destination.x), Num(movement->destination.y), movement->target_agent_id, movement->h0014));
        }
    }

    void WriteAgentContext(const uint32_t snap, const GW::AgentContext& context) GWCA_GAME_THREAD
    {
        WriteMovements(snap, "movement", context.agent_movement);
        WriteMovements(snap, "movement_drawn", context.agent_array1);
        WriteValues(snap, "async_movement", context.agent_async_movement, true);
        WriteValues(snap, "agent_context_h0000", context.h0000, false);
        WriteValues(snap, "agent_context_h0084", context.h0084, false);
        WriteValues(snap, "agent_context_h00F8", context.h00F8, false);

        Write(ArrayRecord(snap, "summary", context.agent_summary_info));
        for (uint32_t i = 0; i < EntryCount(context.agent_summary_info); ++i) {
            const auto& summary = context.agent_summary_info.m_buffer[i];
            if (IsZero(summary)) {
                continue;
            }
            auto record = std::format(R"("type":"summary","snap":{},"id":{},"notify_time":{},"callback":{},"has_sub":{})", snap, i, summary.notify_time,
                reinterpret_cast<uintptr_t>(summary.notify_callback), summary.extra_info_sub != nullptr);
            if (const auto sub = summary.extra_info_sub; IsReadable(sub, sizeof(*sub))) {
                record += std::format(R"(,"composite":{},"gadget_id":{},"h0000":{},"h0004":{},"h000C":{},"h0014":{},"gadget_name":"{}")", sub->composite_agent_id,
                    sub->gadget_id, sub->h0000, sub->h0004, sub->h000C, sub->h0014, EncodedHex(sub->gadget_name_enc));
            }
            Write(record);
        }
    }

    void WriteWorldContext(const uint32_t snap, const GW::WorldContext& world) GWCA_GAME_THREAD
    {
        Write(ArrayRecord(snap, "map_agents", world.map_agents));
        for (uint32_t i = 0; i < EntryCount(world.map_agents); ++i) {
            const auto& map_agent = world.map_agents.m_buffer[i];
            if (IsZero(map_agent)) {
                continue;
            }
            Write(std::format(
                R"("type":"map_agent","snap":{},"id":{},"energy":{},"max_energy":{},"energy_regen":{},"skill_timestamp":{},"health":{},"max_health":{},"health_regen":{},"health_timestamp":{},"effects":{})",
                snap, i, Num(map_agent.cur_energy), Num(map_agent.max_energy), Num(map_agent.energy_regen), map_agent.skill_timestamp, Num(map_agent.cur_health),
                Num(map_agent.max_health), Num(map_agent.health_regen), map_agent.health_timestamp, map_agent.effects));
        }

        Write(ArrayRecord(snap, "agent_infos", world.agent_infos));
        for (uint32_t i = 0; i < EntryCount(world.agent_infos); ++i) {
            const auto& info = world.agent_infos.m_buffer[i];
            if (IsZero(info)) {
                continue;
            }
            Write(std::format(R"("type":"agent_info","snap":{},"id":{},"appearance":{},"level":{},"name":"{}")", snap, i, info.appearance, info.level,
                EncodedHex(info.name_enc)));
        }

        Write(ArrayRecord(snap, "npcs", world.npcs));
        for (uint32_t i = 0; i < EntryCount(world.npcs); ++i) {
            const auto& npc = world.npcs.m_buffer[i];
            if (IsZero(npc)) {
                continue;
            }
            Write(std::format(R"("type":"npc","snap":{},"id":{},"model_file":{},"skin_file":{},"flags":{},"primary":{},"level":{},"files":{},"name":"{}")", snap, i,
                npc.model_file_id, npc.skin_file_id, npc.npc_flags, static_cast<uint32_t>(npc.primary), npc.default_level, npc.files_count, EncodedHex(npc.name_enc)));
        }

        Write(ArrayRecord(snap, "players", world.players));
        for (uint32_t i = 0; i < EntryCount(world.players); ++i) {
            const auto& player = world.players.m_buffer[i];
            if (!player.agent_id) {
                continue;
            }
            Write(std::format(R"("type":"player","snap":{},"id":{},"agent_id":{},"player_number":{},"primary":{},"secondary":{},"level":{})", snap, i, player.agent_id,
                player.player_number, player.primary, player.secondary, player.level));
        }
        WriteValues(snap, "world_context_h07DC", world.h07DC, false);
    }

    bool IsDyingNightmare(const uint32_t agent_type)
    {
        return std::ranges::contains(dying_nightmare_models, agent_type ^ npc_agent_kind);
    }

    size_t PublishStatus(const std::string* new_snapshot = nullptr)
    {
        std::vector<uint32_t> chamber_nightmare_ids;
        std::vector<uint32_t> other_nightmare_ids;
        for (const auto& [agent_id, agent] : agents_seen) {
            if (IsDyingNightmare(agent.agent_type)) {
                (InChamber(agent.x, agent.y) ? chamber_nightmare_ids : other_nightmare_ids).push_back(agent_id);
            }
        }
        const std::lock_guard lock(shared_mutex);
        status.agents_seen = agents_seen.size();
        status.chamber_nightmare_ids = std::move(chamber_nightmare_ids);
        status.other_nightmare_ids = std::move(other_nightmare_ids);
        if (new_snapshot) {
            status.snapshots.push_back(*new_snapshot);
        }
        return status.chamber_nightmare_ids.size();
    }

    void WriteLegChanges() GWCA_GAME_THREAD
    {
        const auto agents = GW::Agents::GetAgentArray();
        const auto context = GW::GetAgentContext();
        if (!agents || !context) {
            return;
        }
        for (uint32_t i = 0; i < std::min(EntryCount(*agents), EntryCount(context->agent_movement)); ++i) {
            const auto agent = agents->m_buffer[i];
            const auto movement = context->agent_movement.m_buffer[i];
            const auto living = agent && IsReadable(agent, sizeof(GW::AgentLiving)) ? agent->GetAsAgentLiving() : nullptr;
            if (!living || !living->IsNPC() || !IsReadable(movement, sizeof(GW::AgentMovement))) {
                continue;
            }
            const auto walking = std::isfinite(movement->destination.x) && std::isfinite(movement->destination.y);
            const Leg leg{walking, walking ? movement->destination.x : 0, walking ? movement->destination.y : 0};
            const auto [known, is_new] = legs.try_emplace(i, leg);
            if (!is_new && known->second == leg) {
                continue;
            }
            known->second = leg;
            Write(std::format(R"("type":"leg","id":{},"model":{},"x":{},"y":{},"dest_x":{},"dest_y":{},"corner_x":{},"corner_y":{},"stop_time":{},"speed":{},"hp":{})", i,
                living->player_number, Num(living->x), Num(living->y), Num(movement->destination.x), Num(movement->destination.y), Num(movement->segment_end.x),
                Num(movement->segment_end.y), movement->stop_time, Num(movement->max_speed * movement->speed_modifier), Num(living->hp * 100.f)));
        }
    }

    bool OpenFile() GWCA_GAME_THREAD
    {
        if (file.is_open()) {
            return true;
        }
        const auto folder = std::filesystem::path(plugins_folder) / capture_folder;
        std::error_code error;
        std::filesystem::create_directories(folder, error);
        SYSTEMTIME now;
        GetLocalTime(&now);
        const auto file_name = std::format("{:04}{:02}{:02}_{:02}{:02}{:02}_map{}.jsonl", now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond,
            static_cast<uint32_t>(GW::Map::GetMapID()));
        file.open(folder / file_name, std::ios::out | std::ios::trunc);
        if (!file.is_open()) {
            PluginChat::Write(chat_sender, L"Couldn't open the snapshot file.");
            return false;
        }
        for (const auto& line : unwritten) {
            file << line << '\n';
        }
        unwritten.clear();
        const std::lock_guard lock(shared_mutex);
        status.file_name = file_name;
        return true;
    }

    void Capture(std::string label, const char* trigger) GWCA_GAME_THREAD
    {
        const auto player = GW::Agents::GetControlledCharacter();
        const auto agents = GW::Agents::GetAgentArray();
        if (!player || !agents || !OpenFile()) {
            return;
        }
        std::erase_if(label, [](const char c) { return c == '"' || c == '\\' || static_cast<unsigned char>(c) < 0x20; });
        const auto snap = ++snapshot_count;
        const auto agent_context = GW::GetAgentContext();
        const auto world_context = GW::GetWorldContext();
        SYSTEMTIME now;
        GetLocalTime(&now);
        Write(std::format(
            R"("type":"snapshot","snap":{},"label":"{}","trigger":"{}","version":{},"local_time":"{:04}-{:02}-{:02} {:02}:{:02}:{:02}","map":{},"instance_type":{},"player_id":{},"x":{},"y":{},"plane":{},"server_timer":{},"instance_timer":{},"rand1":{},"rand2":{})",
            snap, label, trigger, file_format_version, now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond, static_cast<uint32_t>(GW::Map::GetMapID()),
            static_cast<int>(GW::Map::GetInstanceType()), player->agent_id, Num(player->x), Num(player->y), player->plane, agent_context ? agent_context->server_timer : 0,
            agent_context ? agent_context->instance_timer : 0, agent_context ? agent_context->rand1 : 0, agent_context ? agent_context->rand2 : 0));
        WriteAgents(snap, *agents);
        if (agent_context) {
            WriteAgentContext(snap, *agent_context);
        }
        if (world_context) {
            WriteWorldContext(snap, *world_context);
        }
        Write(std::format(R"("type":"snapshot_end","snap":{})", snap));

        const auto in_range = static_cast<size_t>(std::ranges::count_if(agents->m_buffer, agents->m_buffer + EntryCount(*agents), [](const GW::Agent* agent) { return agent != nullptr; }));
        const auto summary = std::format("#{} {}{} at {}:{:02}, {} agents in range", snap, trigger, label.empty() ? "" : " \"" + label + "\"", GW::Map::GetInstanceTime() / 60000,
            GW::Map::GetInstanceTime() / 1000 % 60, in_range);
        PublishStatus(&summary);
        PluginChat::Write(chat_sender, PluginUtils::StringToWString("Snapshot " + summary));
    }

    void StartSession(const AutoStage stage)
    {
        if (file.is_open()) {
            file.flush();
            file.close();
        }
        unflushed = false;
        unwritten.clear();
        session_start = Clock::now();
        snapshot_count = 0;
        last_position_time = 0;
        auto_stage = stage;
        agents_seen.clear();
        legs.clear();
        {
            const std::lock_guard lock(shared_mutex);
            status = {};
        }
    }

    void RequestCapture(std::string label)
    {
        const std::lock_guard lock(shared_mutex);
        requested_labels.push_back(std::move(label));
    }
}

Recorder::Settings& Recorder::GetSettings()
{
    return settings;
}

void Recorder::SetPluginsFolder(const wchar_t* folder)
{
    plugins_folder = folder;
}

void Recorder::Update()
{
    std::vector<std::string> labels;
    {
        const std::lock_guard lock(shared_mutex);
        labels.swap(requested_labels);
    }
    const auto player = GW::Map::GetIsMapLoaded() && GW::Map::GetInstanceType() != GW::Constants::InstanceType::Loading ? GW::Agents::GetControlledCharacter() : nullptr;
    if (!player) {
        if (!labels.empty()) {
            PluginChat::Write(chat_sender, L"Nothing to capture while the map is loading.");
        }
        return;
    }
    if (file.is_open() && SessionTime() - last_position_time >= position_interval_ms) {
        last_position_time = SessionTime();
        Write(std::format(R"("type":"pos","x":{},"y":{})", Num(player->x), Num(player->y)));
        WriteLegChanges();
    }
    for (auto& label : labels) {
        Capture(std::move(label), "manual");
    }
    if (auto_stage == AutoStage::AwaitingLoad) {
        const auto in_underworld = GW::Map::GetMapID() == GW::Constants::MapID::The_Underworld && GW::Map::GetInstanceType() == GW::Constants::InstanceType::Explorable;
        if (settings.auto_capture && in_underworld) {
            Capture({}, "auto_loaded");
            loaded_time = SessionTime();
            auto_stage = AutoStage::AwaitingSettle;
        }
        else {
            auto_stage = AutoStage::Done;
        }
    }
    else if (auto_stage == AutoStage::AwaitingSettle && SessionTime() - loaded_time >= settle_delay_ms) {
        Capture({}, "auto_settled");
        auto_stage = AutoStage::Done;
    }
    if (unflushed) {
        file.flush();
        unflushed = false;
    }
}

bool Recorder::WndProc(const UINT message, const WPARAM wparam, const LPARAM lparam)
{
    if (GW::Chat::GetIsTyping() || GW::MemoryMgr::GetGWWindowHandle() != GetActiveWindow() || !Hotkeys::IsTriggered(settings.capture_hotkey, message, wparam, lparam)) {
        return false;
    }
    const std::lock_guard lock(shared_mutex);
    requested_labels.push_back(hotkey_label);
    return true;
}

void Recorder::DrawWindowSection()
{
    if (!ImGui::CollapsingHeader("Recorder (debug build)")) {
        return;
    }
    ImGui::SetNextItemWidth(160.f);
    ImGui::InputTextWithHint("##label", "label (optional)", label_buffer, sizeof(label_buffer));
    ImGui::SameLine();
    if (ImGui::Button("Capture")) {
        RequestCapture(label_buffer);
    }
    Status current;
    {
        const std::lock_guard lock(shared_mutex);
        hotkey_label = label_buffer;
        current = status;
    }
    ImGui::TextDisabled("%s", current.file_name.empty() ? "(nothing captured in this instance yet)" : current.file_name.c_str());
    ImGui::Text("Agents seen in this instance: %zu", current.agents_seen);
    const auto draw_nightmares = [](const char* where, const std::vector<uint32_t>& nightmare_ids) {
        std::string ids;
        for (const auto id : nightmare_ids) {
            ids += (ids.empty() ? "" : ", ") + std::to_string(id);
        }
        ImGui::Text("Dying Nightmares %s: %zu%s%s", where, nightmare_ids.size(), ids.empty() ? "" : "  ids ", ids.c_str());
    };
    draw_nightmares("in the chamber", current.chamber_nightmare_ids);
    draw_nightmares("elsewhere (not counted)", current.other_nightmare_ids);
    for (const auto& snapshot : current.snapshots) {
        ImGui::BulletText("%s", snapshot.c_str());
    }
}

void Recorder::DrawSettings()
{
    if (!ImGui::TreeNodeEx("Recorder (debug build)", ImGuiTreeNodeFlags_SpanAvailWidth)) {
        return;
    }
    ImGui::Text("Capture hotkey: ");
    ImGui::SameLine();
    Hotkeys::DrawSelector(settings.capture_hotkey, 80.f);
    if (settings.capture_hotkey.key) {
        ImGui::SameLine();
        if (ImGui::Button("Clear")) {
            settings.capture_hotkey = {};
        }
    }
    ImGui::Checkbox("Capture automatically on entering the Underworld", &settings.auto_capture);
    ImGui::TextDisabled("Two automatic snapshots: once the map has loaded, and %.0f seconds later.", settle_delay_ms / 1000.f);
    ImGui::TextDisabled("Chat: /agentsnap [label]. Files: <plugins folder>/AgentSnapshot/<date>_<time>_map<id>.jsonl, one per instance.");
    ImGui::TextDisabled("Every agent the server adds or removes is logged from the load screen on, and written with the first snapshot.");
    ImGui::TextDisabled("Once a file is open, your position is logged four times a second, and every NPC's walk whenever its destination changes.");
    if (ImGui::Button("Open folder")) {
        const auto folder = std::filesystem::path(plugins_folder) / capture_folder;
        std::error_code error;
        std::filesystem::create_directories(folder, error);
        ShellExecuteW(nullptr, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    ImGui::TreePop();
}

void Recorder::Initialize()
{
    StartSession(AutoStage::Off);
    using namespace GW::Packet::StoC;
    GW::StoC::RegisterPacketCallback<InstanceLoadFile>(&packet_entry, [](GW::HookStatus*, const InstanceLoadFile* packet) GWCA_GAME_THREAD {
        StartSession(AutoStage::AwaitingLoad);
        Write(std::format(R"("type":"instance_load","map_file":{},"spawn_x":{},"spawn_y":{},"spawn_plane":{})", packet->map_fileID, Num(packet->spawn_point.x),
            Num(packet->spawn_point.y), packet->spawn_plane));
    });
    GW::StoC::RegisterPacketCallback<MapLoaded>(&packet_entry, [](GW::HookStatus*, const MapLoaded*) GWCA_GAME_THREAD {
        Write(R"("type":"map_loaded")");
    });
    GW::StoC::RegisterPacketCallback<AgentAdd>(&packet_entry, [](GW::HookStatus*, const AgentAdd* packet) GWCA_GAME_THREAD {
        Write(std::format(
            R"("type":"add","id":{},"agent_type":{},"spawn_type":{},"flags":{},"x":{},"y":{},"plane":{},"allegiance":{},"time":{},"speed":{},"dest_x":{},"dest_y":{})",
            packet->agent_id, packet->agent_type, packet->type, packet->flags, Num(packet->position.x), Num(packet->position.y), packet->plane, packet->allegiance_bits,
            packet->time, Num(packet->speed), Num(packet->destination.x), Num(packet->destination.y)));
        const auto [seen, is_new] = agents_seen.try_emplace(packet->agent_id);
        if (is_new || seen->second.agent_type != packet->agent_type) {
            seen->second = {packet->agent_type, packet->position.x, packet->position.y, packet->time};
            const auto chamber_nightmares = PublishStatus();
            if (IsDyingNightmare(packet->agent_type) && InChamber(packet->position.x, packet->position.y)) {
                PluginChat::Write(chat_sender, std::format(L"Dying Nightmare number {} of the chamber appeared (agent {}).", chamber_nightmares, packet->agent_id));
            }
        }
    });
    GW::StoC::RegisterPacketCallback<AgentRemove>(&packet_entry, [](GW::HookStatus*, const AgentRemove* packet) GWCA_GAME_THREAD {
        Write(std::format(R"("type":"remove","id":{})", packet->agent_id));
    });
    GW::StoC::RegisterPacketCallback<NpcGeneralStats>(&packet_entry, [](GW::HookStatus*, const NpcGeneralStats* packet) GWCA_GAME_THREAD {
        std::string name;
        for (const auto unit : packet->name) {
            name += unit ? std::format("{:04X}", static_cast<uint16_t>(unit)) : "";
        }
        Write(std::format(R"("type":"npc_stats","npc":{},"file":{},"flags":{},"profession":{},"level":{},"name":"{}")", packet->npc_id, packet->file_id, packet->flags,
            packet->profession, packet->level, name));
    });
    GW::Chat::CreateCommand(&command_entry, L"agentsnap", [](GW::HookStatus*, const wchar_t*, const int argc, const LPWSTR* argv) {
        std::wstring label;
        for (auto i = 1; i < argc; ++i) {
            label += (label.empty() ? L"" : L" ") + std::wstring(argv[i]);
        }
        RequestCapture(PluginUtils::WStringToString(label));
    });
}

void Recorder::SignalTerminate()
{
    GW::StoC::RemoveCallbacks(&packet_entry);
    GW::Chat::DeleteCommand(&command_entry, L"agentsnap");
    stopped_for_unload = false;
    GW::GameThread::Enqueue([]() GWCA_SAFE_POINT {
        StartSession(AutoStage::Off);
        stopped_for_unload = true;
    });
}

bool Recorder::CanTerminate()
{
    return stopped_for_unload;
}

#endif
