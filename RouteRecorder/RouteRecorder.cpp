#include "RouteRecorder.h"

#include <GWCA/Constants/Constants.h>
#include <GWCA/Context/AgentContext.h>
#include <GWCA/GameContainers/Array.h>
#include <GWCA/GameContainers/GamePos.h>
#include <GWCA/GameEntities/Agent.h>
#include <GWCA/GameEntities/Skill.h>
#include <GWCA/Managers/AgentMgr.h>
#include <GWCA/Managers/ChatMgr.h>
#include <GWCA/Managers/EffectMgr.h>
#include <GWCA/Managers/GameThreadMgr.h>
#include <GWCA/Managers/MapMgr.h>
#include <GWCA/Managers/MemoryMgr.h>
#include <GWCA/Managers/UIMgr.h>
#include <GWCA/Utilities/Hook.h>

#include <Windows.h>

#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

DLLAPI ToolboxPlugin* ToolboxPluginInstance()
{
    static RouteRecorder instance;
    return &instance;
}

namespace {
    using Clock = std::chrono::steady_clock;

    constexpr int file_format_version = 2;
    // Past the mapped part of GWCA's AgentMovement; PathingVisualizer reads the movement destination here too.
    constexpr size_t movement_destination_offset = 34 * sizeof(float);

    struct Marker {
        uint32_t id = 0;
        uint32_t time = 0;
    };

    enum class MarkerEdit { Rename, Delete };

    struct PendingEdit {
        MarkerEdit kind = MarkerEdit::Rename;
        uint32_t id = 0;
        std::string name;
    };

    Hotkeys::Hotkey marker_hotkey;
    Hotkeys::Hotkey toggle_hotkey;
    int position_interval_ms = 50;
    int npc_interval_ms = 1000;

    std::wstring plugins_folder;
    GW::HookEntry skill_activated_entry;

    std::ofstream file;
    Clock::time_point recording_start;
    uint32_t last_position_time = 0;
    uint32_t last_npc_time = 0;
    uint32_t last_flush_time = 0;
    bool wrote_position = false;
    bool sampled_npcs = false;
    std::set<std::pair<uint32_t, GW::Constants::SkillID>> active_effects;
    struct NpcSnapshot {
        float x = 0;
        float y = 0;
        float dest_x = 0;
        float dest_y = 0;
        bool alive = true;

        bool ChangedFrom(const NpcSnapshot& other) const
        {
            constexpr float min_change = 1.f;
            return std::abs(x - other.x) >= min_change || std::abs(y - other.y) >= min_change || std::abs(dest_x - other.dest_x) >= min_change ||
                   std::abs(dest_y - other.dest_y) >= min_change || alive != other.alive;
        }
    };
    std::map<uint32_t, NpcSnapshot> npcs;
    uint32_t next_marker_id = 1;

    std::atomic<bool> recording = false;
    std::atomic<bool> stopped_for_unload = false;
    std::atomic<bool> toggle_requested = false;
    std::atomic<bool> marker_requested = false;
    std::mutex shared_mutex;
    std::vector<Marker> markers;
    std::vector<PendingEdit> pending_edits;
    std::string shared_file_name;
    std::map<uint32_t, std::string> edit_buffers;

    uint32_t RecordingTime()
    {
        return static_cast<uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - recording_start).count());
    }

    std::string Escape(const std::string& text)
    {
        std::string escaped;
        for (const auto c : text) {
            switch (c) {
                case '"':
                    escaped += "\\\"";
                    break;
                case '\\':
                    escaped += "\\\\";
                    break;
                default:
                    if (static_cast<unsigned char>(c) < 0x20) {
                        escaped += std::format("\\u{:04x}", static_cast<unsigned char>(c));
                    }
                    else {
                        escaped += c;
                    }
            }
        }
        return escaped;
    }

    void WriteRecord(const std::string& type, const std::string& fields)
    {
        if (file.is_open()) {
            file << std::format(R"({{"t":{},"rt":{},"type":"{}"{}}})", GW::Map::GetInstanceTime(), RecordingTime(), type, fields) << '\n';
        }
    }

    std::string Position(const GW::GamePos& pos)
    {
        return std::format(R"(,"x":{:.5f},"y":{:.5f},"plane":{})", pos.x, pos.y, pos.zplane);
    }

    void Stop()
    {
        if (file.is_open()) {
            WriteRecord("stop", "");
            file.flush();
            file.close();
        }
        recording = false;
        const std::lock_guard lock(shared_mutex);
        shared_file_name.clear();
    }

    void Start()
    {
        Stop();
        const auto folder = std::filesystem::path(plugins_folder) / L"RouteRecorder";
        std::error_code error;
        std::filesystem::create_directories(folder, error);
        SYSTEMTIME now;
        GetLocalTime(&now);
        const auto file_name = std::format("{:04}{:02}{:02}_{:02}{:02}{:02}.jsonl", now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond);
        file.open(folder / file_name, std::ios::out | std::ios::trunc);
        if (!file.is_open()) {
            PluginChat::Write(L"RouteRecorder", L"Couldn't open the recording file.");
            return;
        }
        recording_start = Clock::now();
        wrote_position = sampled_npcs = false;
        last_flush_time = 0;
        active_effects.clear();
        npcs.clear();
        next_marker_id = 1;
        const auto player = GW::Agents::GetControlledCharacter();
        WriteRecord("start", std::format(R"(,"version":{},"map":{},"primary":{},"secondary":{})", file_format_version, static_cast<uint32_t>(GW::Map::GetMapID()),
            player ? static_cast<int>(player->primary) : 0, player ? static_cast<int>(player->secondary) : 0));
        recording = true;
        const std::lock_guard lock(shared_mutex);
        shared_file_name = file_name;
        markers.clear();
        pending_edits.clear();
    }

    void RecordEffects(const GW::AgentLiving& player)
    {
        std::set<std::pair<uint32_t, GW::Constants::SkillID>> current;
        if (const auto effects = GW::Effects::GetPlayerEffects()) {
            for (const auto& effect : *effects) {
                current.emplace(effect.effect_id, effect.skill_id);
            }
        }
        for (const auto& [effect_id, skill_id] : current) {
            if (!active_effects.contains({effect_id, skill_id})) {
                WriteRecord("effect_start", std::format(R"(,"skill":{},"effect":{}{})", static_cast<uint32_t>(skill_id), effect_id, Position(player.pos)));
            }
        }
        for (const auto& [effect_id, skill_id] : active_effects) {
            if (!current.contains({effect_id, skill_id})) {
                WriteRecord("effect_end", std::format(R"(,"skill":{},"effect":{}{})", static_cast<uint32_t>(skill_id), effect_id, Position(player.pos)));
            }
        }
        active_effects = std::move(current);
    }

    bool ReadDestination(const uint32_t agent_id, float (&destination)[2])
    {
        const auto context = GW::GetAgentContext();
        if (!context || agent_id >= context->agent_movement.size() || !context->agent_movement[agent_id]) {
            return false;
        }
        std::memcpy(destination, reinterpret_cast<const uint8_t*>(context->agent_movement[agent_id]) + movement_destination_offset, sizeof(destination));
        return true;
    }

    void RecordNpcs(const GW::AgentLiving& player)
    {
        const auto agents = GW::Agents::GetAgentArray();
        if (!agents) {
            return;
        }
        std::map<uint32_t, NpcSnapshot> seen;
        for (const auto agent : *agents) {
            const auto living = agent ? agent->GetAsAgentLiving() : nullptr;
            if (!living || living->agent_id == player.agent_id || !living->IsNPC()) {
                continue;
            }
            float destination[2] = {};
            const auto has_destination = ReadDestination(living->agent_id, destination) && std::isfinite(destination[0]) && std::isfinite(destination[1]);
            const NpcSnapshot now{living->pos.x, living->pos.y, has_destination ? destination[0] : living->pos.x, has_destination ? destination[1] : living->pos.y,
                                  living->GetIsAlive()};
            seen.emplace(living->agent_id, now);
            const auto previous = npcs.find(living->agent_id);
            if (previous != npcs.end() && !previous->second.ChangedFrom(now)) {
                continue;
            }
            const auto destination_text = has_destination ? std::format(R"(,"dest_x":{:.1f},"dest_y":{:.1f})", destination[0], destination[1]) : std::string{};
            WriteRecord(previous == npcs.end() ? "npc_seen" : "npc",
                std::format(R"(,"id":{},"model":{},"allegiance":{}{},"vx":{:.1f},"vy":{:.1f},"alive":{},"dist":{:.0f}{})", living->agent_id, living->player_number,
                    static_cast<int>(living->allegiance), Position(living->pos), living->move_x, living->move_y, living->GetIsAlive(),
                    GW::GetDistance(living->pos, player.pos), destination_text));
        }
        for (const auto& [id, snapshot] : npcs) {
            if (!seen.contains(id)) {
                WriteRecord("npc_gone", std::format(R"(,"id":{})", id));
            }
        }
        npcs = std::move(seen);
    }

    void ApplyPendingEdits()
    {
        std::vector<PendingEdit> edits;
        {
            const std::lock_guard lock(shared_mutex);
            edits.swap(pending_edits);
        }
        for (const auto& edit : edits) {
            switch (edit.kind) {
                case MarkerEdit::Rename:
                    WriteRecord("marker_name", std::format(R"(,"id":{},"name":"{}")", edit.id, Escape(edit.name)));
                    break;
                case MarkerEdit::Delete:
                    WriteRecord("marker_delete", std::format(R"(,"id":{})", edit.id));
                    break;
            }
        }
    }

    std::string FormatTime(const uint32_t ms)
    {
        return std::format("{}:{:02}.{}", ms / 60000, ms / 1000 % 60, ms / 100 % 10);
    }

    void Toggle()
    {
        if (recording) {
            Stop();
        }
        else {
            Start();
        }
    }
}

void RouteRecorder::Update(float)
{
    if (toggle_requested.exchange(false)) {
        Toggle();
    }
    if (!recording) {
        marker_requested = false;
        return;
    }
    ApplyPendingEdits();
    const auto player = GW::Map::GetInstanceType() == GW::Constants::InstanceType::Loading ? nullptr : GW::Agents::GetControlledCharacter();
    if (!player) {
        return;
    }
    const auto time = GW::Map::GetInstanceTime();
    if (marker_requested.exchange(false)) {
        const auto id = next_marker_id++;
        WriteRecord("marker", std::format(R"(,"id":{}{})", id, Position(player->pos)));
        const std::lock_guard lock(shared_mutex);
        markers.push_back({id, time});
    }
    if (!wrote_position || time - last_position_time >= static_cast<uint32_t>(position_interval_ms)) {
        wrote_position = true;
        last_position_time = time;
        WriteRecord("pos", Position(player->pos));
    }
    RecordEffects(*player);
    if (!sampled_npcs || time - last_npc_time >= static_cast<uint32_t>(npc_interval_ms)) {
        sampled_npcs = true;
        last_npc_time = time;
        RecordNpcs(*player);
    }
    if (RecordingTime() - last_flush_time >= 1000) {
        last_flush_time = RecordingTime();
        file.flush();
    }
}

bool RouteRecorder::WndProc(const UINT message, const WPARAM wparam, const LPARAM lparam)
{
    if (GW::Chat::GetIsTyping() || GW::MemoryMgr::GetGWWindowHandle() != GetActiveWindow()) {
        return false;
    }
    if (Hotkeys::IsTriggered(toggle_hotkey, message, wparam, lparam)) {
        toggle_requested = true;
        return true;
    }
    if (recording && Hotkeys::IsTriggered(marker_hotkey, message, wparam, lparam)) {
        marker_requested = true;
        return true;
    }
    return false;
}

void RouteRecorder::Draw(IDirect3DDevice9*)
{
    if (!GetVisiblePtr() || !*GetVisiblePtr()) {
        return;
    }
    ImGui::SetNextWindowSize(ImVec2(300, 250), ImGuiCond_FirstUseEver);
    if (ImGui::Begin(Name(), GetVisiblePtr(), GetWinFlags())) {
        std::vector<Marker> current_markers;
        std::string current_file;
        {
            const std::lock_guard lock(shared_mutex);
            current_markers = markers;
            current_file = shared_file_name;
        }
        if (ImGui::Button(recording ? "Stop recording" : "Start recording")) {
            toggle_requested = true;
        }
        ImGui::SameLine();
        ImGui::TextDisabled("%s", current_file.empty() ? "(not recording)" : current_file.c_str());
        if (!marker_hotkey.key) {
            ImGui::TextDisabled("Set a marker hotkey in the plugin settings.");
        }
        std::erase_if(edit_buffers, [&current_markers](const auto& entry) {
            return std::ranges::none_of(current_markers, [&entry](const Marker& marker) { return marker.id == entry.first; });
        });
        for (auto it = current_markers.rbegin(); it != current_markers.rend(); ++it) {
            const auto id = it->id;
            ImGui::PushID(static_cast<int>(id));
            if (ImGui::SmallButton("x")) {
                const std::lock_guard lock(shared_mutex);
                pending_edits.push_back({MarkerEdit::Delete, id, {}});
                std::erase_if(markers, [id](const Marker& marker) { return marker.id == id; });
                ImGui::PopID();
                continue;
            }
            ImGui::SameLine();
            ImGui::Text("#%u %s", id, FormatTime(it->time).c_str());
            ImGui::SameLine();
            ImGui::SetNextItemWidth(-1);
            auto& buffer = edit_buffers[id];
            ImGui::InputTextWithHint("##name", "name", &buffer);
            if (ImGui::IsItemDeactivatedAfterEdit()) {
                const std::lock_guard lock(shared_mutex);
                pending_edits.push_back({MarkerEdit::Rename, id, buffer});
            }
            ImGui::PopID();
        }
    }
    ImGui::End();
}

void RouteRecorder::DrawPluginSettings()
{
    ImGui::Text("Start/stop hotkey: ");
    ImGui::SameLine();
    ImGui::PushID("toggle");
    Hotkeys::DrawSelector(toggle_hotkey, 80.f);
    if (toggle_hotkey.key) {
        ImGui::SameLine();
        if (ImGui::Button("Clear")) {
            toggle_hotkey = {};
        }
    }
    ImGui::PopID();
    ImGui::Text("Marker hotkey: ");
    ImGui::SameLine();
    ImGui::PushID("marker");
    Hotkeys::DrawSelector(marker_hotkey, 80.f);
    if (marker_hotkey.key) {
        ImGui::SameLine();
        if (ImGui::Button("Clear")) {
            marker_hotkey = {};
        }
    }
    ImGui::PopID();
    ImGui::InputInt("Position interval (ms)", &position_interval_ms);
    position_interval_ms = std::clamp(position_interval_ms, 10, 1000);
    ImGui::InputInt("NPC interval (ms)", &npc_interval_ms);
    npc_interval_ms = std::clamp(npc_interval_ms, 100, 10000);
    ImGui::TextDisabled("Files: <plugins folder>/RouteRecorder/<date>_<time>.jsonl, one per recording.");
    ImGui::TextDisabled("Every NPC in range is logged when first seen and whenever its position, destination or alive state changes.");
}

bool RouteRecorder::HasEmptySettings() const
{
    return marker_hotkey.key == 0 && toggle_hotkey.key == 0 && position_interval_ms == 50 && npc_interval_ms == 1000;
}

void RouteRecorder::LoadSettings(const wchar_t* folder)
{
    SpeedrunPlugin::LoadSettings(folder);
    plugins_folder = folder;
    LoadSetting("markerKey", marker_hotkey.key);
    LoadSetting("markerMod", marker_hotkey.modifier);
    LoadSetting("toggleKey", toggle_hotkey.key);
    LoadSetting("toggleMod", toggle_hotkey.modifier);
    LoadSetting("positionIntervalMs", position_interval_ms);
    LoadSetting("npcIntervalMs", npc_interval_ms);
}

void RouteRecorder::SaveSettings(const wchar_t* folder)
{
    SaveSetting("markerKey", marker_hotkey.key);
    SaveSetting("markerMod", marker_hotkey.modifier);
    SaveSetting("toggleKey", toggle_hotkey.key);
    SaveSetting("toggleMod", toggle_hotkey.modifier);
    SaveSetting("positionIntervalMs", position_interval_ms);
    SaveSetting("npcIntervalMs", npc_interval_ms);
    SpeedrunPlugin::SaveSettings(folder);
}

void RouteRecorder::Initialize(ImGuiContext* ctx, const ImGuiAllocFns allocator_fns, const HMODULE toolbox_dll)
{
    SpeedrunPlugin::Initialize(ctx, allocator_fns, toolbox_dll);
    GW::UI::RegisterUIMessageCallback(&skill_activated_entry, GW::UI::UIMessage::kSkillActivated, [](GW::HookStatus*, GW::UI::UIMessage, void* wparam, void*) GWCA_GAME_THREAD {
        struct Payload {
            uint32_t agent_id;
            GW::Constants::SkillID skill_id;
        };
        const auto player = GW::Agents::GetControlledCharacter();
        if (!wparam || !player || !recording) {
            return;
        }
        const auto payload = *static_cast<const Payload*>(wparam);
        if (payload.agent_id != player->agent_id) {
            return;
        }
        WriteRecord("skill", std::format(R"(,"skill":{},"target":{}{})", static_cast<uint32_t>(payload.skill_id), GW::Agents::GetTargetId(), Position(player->pos)));
    });
}

void RouteRecorder::SignalTerminate()
{
    GW::UI::RemoveUIMessageCallback(&skill_activated_entry, GW::UI::UIMessage::kSkillActivated);
    stopped_for_unload = false;
    GW::GameThread::Enqueue([]() GWCA_SAFE_POINT {
        Stop();
        stopped_for_unload = true;
    });
    SpeedrunPlugin::SignalTerminate();
}

bool RouteRecorder::CanTerminate()
{
    return stopped_for_unload && SpeedrunPlugin::CanTerminate();
}
