#include "StuckRecorder.h"

#include "MovementRecord.h"
#include "Recording.h"
#include "ServerPosition.h"

#include <GamePatterns.h>
#include <Hotkeys.h>
#include <PluginChat.h>
#include <PluginUtils.h>
#include <WorldRenderer.h>

#include <GWCA/Constants/Constants.h>
#include <GWCA/GameEntities/Agent.h>
#include <GWCA/Managers/AgentMgr.h>
#include <GWCA/Managers/ChatMgr.h>
#include <GWCA/Managers/GameThreadMgr.h>
#include <GWCA/Managers/MapMgr.h>
#include <GWCA/Managers/MemoryMgr.h>
#include <GWCA/Utilities/Hook.h>

#include <Windows.h>
#include <shellapi.h>

#include <imgui.h>

#include <atomic>
#include <cstring>
#include <filesystem>
#include <format>
#include <string>

DLLAPI ToolboxPlugin* ToolboxPluginInstance()
{
    static StuckRecorder instance;
    return &instance;
}

namespace {
    constexpr auto chat_sender = L"Stuck Recorder";

    constexpr float marker_radius = 40.f;
    constexpr float small_offset = 40.f;
    constexpr float large_offset = 100.f;

    Hotkeys::Hotkey toggle_hotkey;
    Hotkeys::Hotkey mark_hotkey;
    bool show_server_position = true;
    std::filesystem::path recordings_folder;
    std::string plugin_version;
    GW::HookEntry command_entry;

    ImVec4 OffsetColor(const float offset)
    {
        if (offset < small_offset) {
            return {0.3f, 0.9f, 0.3f, 1.f};
        }
        return offset < large_offset ? ImVec4{1.f, 0.85f, 0.2f, 1.f} : ImVec4{1.f, 0.3f, 0.25f, 1.f};
    }

    void DrawServerPosition(IDirect3DDevice9* device)
    {
        WorldRenderer::Clear();
        const auto estimate = ServerPosition::Current();
        if (!show_server_position || !estimate.valid || GW::Map::GetInstanceType() == GW::Constants::InstanceType::Loading) {
            WorldRenderer::ClearPolyline();
            return;
        }
        const auto color = ImGui::ColorConvertFloat4ToU32(OffsetColor(estimate.offset));
        WorldRenderer::AddCircle(estimate.server, marker_radius, color, false);
        WorldRenderer::SetPolyline({estimate.client, estimate.server}, color);
        WorldRenderer::Draw(device);
    }

    void DrawOffset()
    {
        const auto estimate = ServerPosition::Current();
        if (!estimate.valid) {
            ImGui::TextDisabled("Server position: unknown");
            return;
        }
        ImGui::TextColored(OffsetColor(estimate.offset), "Server position: %.0f units from you", estimate.offset);
    }

    std::wstring FormatDuration(const double seconds)
    {
        const auto whole = static_cast<int>(seconds);
        return std::format(L"{:02}:{:02}", whole / 60, whole % 60);
    }

    std::wstring FormatSize(const uint64_t bytes)
    {
        return std::format(L"{:.1f} MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    }

    void StartRecording()
    {
        if (Recording::IsRecording()) {
            return;
        }
        const auto path = Recording::Start(recordings_folder, plugin_version);
        if (path.empty()) {
            PluginChat::Write(chat_sender, L"Could not create a recording file in " + recordings_folder.wstring());
            return;
        }
        PluginChat::Write(chat_sender, L"Recording to " + path.filename().wstring());
    }

    void StopRecording()
    {
        if (!Recording::IsRecording()) {
            return;
        }
        const auto stats = Recording::GetStats();
        Recording::Stop();
        PluginChat::Write(chat_sender, std::format(L"Saved {} ({}, {})", stats.file_name, FormatDuration(stats.seconds), FormatSize(Recording::GetStats().bytes)));
    }

    void ToggleRecording()
    {
        if (Recording::IsRecording()) {
            StopRecording();
        }
        else {
            StartRecording();
        }
    }

    void AddMark(const int64_t timestamp, const std::string& note)
    {
        const auto index = Recording::Mark(timestamp, note);
        if (index) {
            PluginChat::Write(chat_sender, std::format(L"Mark {} at {}", index, FormatDuration(Recording::SecondsSinceStart(timestamp))));
        }
        else {
            PluginChat::Write(chat_sender, L"Not recording, so no mark was set.");
        }
    }

    void OnGameThread(void (*task)())
    {
        GW::GameThread::Enqueue([](void* context) { reinterpret_cast<void (*)()>(context)(); }, reinterpret_cast<void*>(task));
    }

#ifndef NDEBUG
    using ResyncAll_pt = void(__cdecl*)();
    ResyncAll_pt resync_all = nullptr;
    Hotkeys::Hotkey resync_hotkey;
    std::atomic<int64_t> resync_requested = 0;
    constexpr double max_resync_wait_seconds = 0.5;
    constexpr size_t mirror_stop_time_offset = 0x48;

    void RequestResync()
    {
        resync_requested = Recording::Now();
    }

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

    void ProcessResyncRequest()
    {
        const int64_t requested = resync_requested;
        if (!requested) {
            return;
        }
        const auto own = GW::Agents::GetControlledCharacter();
        const auto before = ServerPosition::Current();
        if (!resync_all || !own || !before.valid) {
            resync_requested = 0;
            PluginChat::Write(chat_sender, resync_all ? L"Can't resync right now." : L"The game's resync function wasn't found in this client.");
            return;
        }
        const auto clocks = ReadEngineClocks();
        const auto waited = Recording::SecondsSinceStart(Recording::Now()) - Recording::SecondsSinceStart(requested);
        const auto would_stop = ResyncWouldStopPlayer(own->agent_id, clocks);
        if (would_stop && waited < max_resync_wait_seconds) {
            return;
        }
        resync_requested = 0;
        resync_all();
        const auto lead = static_cast<int32_t>(clocks.server_mirror - clocks.prediction);
        const auto index = Recording::Mark(Recording::Now(), std::format("resync, gap before {:.0f}, waited {:.0f} ms, server clock lead {} ms{}", before.offset, waited * 1000, lead, would_stop ? ", gave up waiting" : ""));
        PluginChat::Write(chat_sender, std::format(L"Resynced, gap before was {:.0f} units, waited {:.0f} ms{}{}", before.offset, waited * 1000, would_stop ? L" (gave up waiting, you may stop)" : L"", index ? std::format(L" (mark {})", index) : L""));
    }
#endif

    void __cdecl OnCommand(GW::HookStatus*, const wchar_t*, const int argc, const LPWSTR* argv)
    {
        const auto action = argc < 2 ? std::wstring() : PluginUtils::ToLower(std::wstring(argv[1]));
        if (action.empty()) {
            ToggleRecording();
        }
        else if (action == L"start") {
            StartRecording();
        }
        else if (action == L"stop") {
            StopRecording();
        }
        else if (action == L"mark") {
            std::wstring note;
            for (auto i = 2; i < argc; ++i) {
                note += (note.empty() ? L"" : L" ") + std::wstring(argv[i]);
            }
            AddMark(Recording::Now(), PluginUtils::WStringToString(note));
        }
#ifndef NDEBUG
        else if (action == L"sync") {
            RequestResync();
        }
#endif
        else {
            PluginChat::Write(chat_sender, L"Usage: /stuckrec [start|stop|mark [note]]. Without an argument it starts or stops a recording.");
        }
    }

    void DrawHotkey(const char* label, Hotkeys::Hotkey& hotkey)
    {
        ImGui::PushID(label);
        ImGui::Text("%s", label);
        ImGui::SameLine(140.f);
        Hotkeys::DrawSelector(hotkey, 120.f);
        if (hotkey.key) {
            ImGui::SameLine();
            if (ImGui::Button("Clear")) {
                hotkey = {};
            }
        }
        ImGui::PopID();
    }
}

void StuckRecorder::Initialize(ImGuiContext* ctx, const ImGuiAllocFns allocator_fns, const HMODULE toolbox_dll)
{
    SpeedrunPlugin::Initialize(ctx, allocator_fns, toolbox_dll);
    plugin_version = Version();
#ifndef NDEBUG
    resync_all = reinterpret_cast<ResyncAll_pt>(GamePatterns::FindResyncAll());
#endif
    Recording::Initialize();
    ServerPosition::Initialize();
    GW::Chat::CreateCommand(&command_entry, L"stuckrec", OnCommand);
}

void StuckRecorder::SignalTerminate()
{
    GW::Chat::DeleteCommand(&command_entry, L"stuckrec");
    Recording::Terminate();
    ServerPosition::Terminate();
    SpeedrunPlugin::SignalTerminate();
}

void StuckRecorder::Terminate()
{
    WorldRenderer::Terminate();
    SpeedrunPlugin::Terminate();
}

void StuckRecorder::Update(float)
{
    ServerPosition::Update();
    Recording::Update();
#ifndef NDEBUG
    ProcessResyncRequest();
#endif
}

void StuckRecorder::Draw(IDirect3DDevice9* device)
{
    if (!GetVisiblePtr() || !*GetVisiblePtr()) {
        return;
    }
    DrawServerPosition(device);
    if (ImGui::Begin(Name(), GetVisiblePtr(), GetWinFlags(ImGuiWindowFlags_AlwaysAutoResize))) {
        DrawOffset();
        ImGui::Checkbox("Show where the server has you", &show_server_position);
#ifndef NDEBUG
        if (ImGui::Button("Resync now (debug)")) {
            RequestResync();
        }
#endif
        ImGui::Separator();
        const auto stats = Recording::GetStats();
        if (stats.recording) {
            if (ImGui::Button(ICON_FA_STOP " Stop")) {
                OnGameThread(StopRecording);
            }
            ImGui::SameLine();
            if (ImGui::Button(ICON_FA_MAP_MARKER_ALT " Mark")) {
                AddMark(Recording::Now(), {});
            }
            ImGui::Text("Recording %s, %s, %u marks", PluginUtils::WStringToString(FormatDuration(stats.seconds)).c_str(),
                PluginUtils::WStringToString(FormatSize(stats.bytes)).c_str(), stats.marks);
            ImGui::TextDisabled("Server packets: %u, client packets: %u", stats.server_packets, stats.client_packets);
        }
        else if (ImGui::Button(ICON_FA_CIRCLE " Start recording")) {
            OnGameThread(StartRecording);
        }
        if (!stats.file_name.empty()) {
            ImGui::TextDisabled("%s%s", stats.recording ? "" : "Last: ", PluginUtils::WStringToString(stats.file_name).c_str());
        }
        if (ImGui::SmallButton("Open recordings folder")) {
            std::error_code error;
            std::filesystem::create_directories(recordings_folder, error);
            ShellExecuteW(nullptr, L"open", recordings_folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
    }
    ImGui::End();
}

bool StuckRecorder::WndProc(const UINT message, const WPARAM wparam, const LPARAM lparam)
{
    if (GW::Chat::GetIsTyping() || GW::MemoryMgr::GetGWWindowHandle() != GetActiveWindow()) {
        return false;
    }
    if (Hotkeys::IsTriggered(toggle_hotkey, message, wparam, lparam)) {
        OnGameThread(ToggleRecording);
        return true;
    }
    if (Hotkeys::IsTriggered(mark_hotkey, message, wparam, lparam)) {
        AddMark(Recording::Now(), {});
        return true;
    }
#ifndef NDEBUG
    if (Hotkeys::IsTriggered(resync_hotkey, message, wparam, lparam)) {
        RequestResync();
        return true;
    }
#endif
    return false;
}

void StuckRecorder::LoadSettings(const wchar_t* folder)
{
    SpeedrunPlugin::LoadSettings(folder);
    recordings_folder = std::filesystem::path(folder) / L"StuckRecordings";
    LoadSetting("toggleKey", toggle_hotkey.key);
    LoadSetting("toggleMod", toggle_hotkey.modifier);
    LoadSetting("markKey", mark_hotkey.key);
    LoadSetting("markMod", mark_hotkey.modifier);
    LoadSetting("showServerPosition", show_server_position);
#ifndef NDEBUG
    LoadSetting("resyncKey", resync_hotkey.key);
    LoadSetting("resyncMod", resync_hotkey.modifier);
#endif
}

void StuckRecorder::SaveSettings(const wchar_t* folder)
{
    SaveSetting("toggleKey", toggle_hotkey.key);
    SaveSetting("toggleMod", toggle_hotkey.modifier);
    SaveSetting("markKey", mark_hotkey.key);
    SaveSetting("markMod", mark_hotkey.modifier);
    SaveSetting("showServerPosition", show_server_position);
#ifndef NDEBUG
    SaveSetting("resyncKey", resync_hotkey.key);
    SaveSetting("resyncMod", resync_hotkey.modifier);
#endif
    SpeedrunPlugin::SaveSettings(folder);
}

bool StuckRecorder::HasEmptySettings() const
{
    return HasDefaultWindowSettings() && !toggle_hotkey.key && !mark_hotkey.key && show_server_position;
}

void StuckRecorder::DrawPluginSettings()
{
    ImGui::Checkbox("Show where the server has you (while the window is open)", &show_server_position);
    DrawHotkey("Start/stop recording", toggle_hotkey);
    DrawHotkey("Mark", mark_hotkey);
#ifndef NDEBUG
    DrawHotkey("Resync (debug)", resync_hotkey);
#endif
    ImGui::TextDisabled("Chat: /stuckrec [start|stop|mark [note]]");
    ImGui::TextDisabled("Recordings go to %s", PluginUtils::WStringToString(recordings_folder.wstring()).c_str());
}

std::vector<std::wstring> StuckRecorder::UnavailableFeatures() const
{
    auto features = Recording::UnavailableFeatures();
#ifndef NDEBUG
    if (!resync_all) {
        features.emplace_back(L"resync (debug)");
    }
#endif
    return features;
}
