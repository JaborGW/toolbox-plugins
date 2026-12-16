#include "ResyncPlugin.h"

#include "Resync.h"
#include "ServerPosition.h"

#include <PluginChat.h>
#include <PluginUtils.h>
#include <WorldRenderer.h>

#include <GWCA/Constants/Constants.h>
#include <GWCA/Managers/ChatMgr.h>
#include <GWCA/Managers/MapMgr.h>
#include <GWCA/Utilities/Hook.h>

#include <imgui.h>

#include <algorithm>
#include <string>

#ifndef NDEBUG
#include "Recording.h"

#include <GWCA/Managers/GameThreadMgr.h>

#include <Windows.h>
#include <shellapi.h>

#include <filesystem>
#include <format>
#endif

DLLAPI ToolboxPlugin* ToolboxPluginInstance()
{
    static ResyncPlugin instance;
    return &instance;
}

namespace {
    constexpr auto chat_sender = L"Resync";
    constexpr float marker_radius = 30.f;
    constexpr float small_gap = 40.f;
    constexpr float large_gap = 100.f;
    constexpr float default_show_distance = 100.f;
    constexpr float max_show_distance = 500.f;
    constexpr float default_automatic_distance = 150.f;
    constexpr float max_automatic_distance = 500.f;

    bool visible = true;
    float show_distance = default_show_distance;
    Resync::AutomaticSettings automatic{.enabled = false, .distance = default_automatic_distance};
    GW::HookEntry resync_command_entry;

    ImVec4 GapColor(const float gap)
    {
        if (gap < small_gap) {
            return {0.3f, 0.9f, 0.3f, 1.f};
        }
        return gap < large_gap ? ImVec4{1.f, 0.85f, 0.2f, 1.f} : ImVec4{1.f, 0.3f, 0.25f, 1.f};
    }

    void DrawServerPosition(IDirect3DDevice9* device)
    {
        WorldRenderer::Clear();
        const auto estimate = ServerPosition::Current();
        if (!estimate.valid || estimate.offset < show_distance || GW::Map::GetInstanceType() == GW::Constants::InstanceType::Loading) {
            WorldRenderer::ClearPolyline();
            return;
        }
        const auto color = ImGui::ColorConvertFloat4ToU32(GapColor(estimate.offset));
        WorldRenderer::AddCircle(estimate.server, marker_radius, color, false);
        if (estimate.offset > marker_radius) {
            const auto towards_client = marker_radius / estimate.offset;
            const GW::GamePos ring_edge{estimate.server.x + (estimate.client.x - estimate.server.x) * towards_client,
                estimate.server.y + (estimate.client.y - estimate.server.y) * towards_client, estimate.server.zplane};
            WorldRenderer::SetPolyline({estimate.client, ring_edge}, color);
        }
        else {
            WorldRenderer::ClearPolyline();
        }
        WorldRenderer::Draw(device);
    }

    void __cdecl OnResyncCommand(GW::HookStatus*, const wchar_t*, int, const LPWSTR*)
    {
        Resync::Request(Resync::Trigger::Manual);
    }

#ifndef NDEBUG
    bool show_debug_window = true;
    std::filesystem::path recordings_folder;
    std::string plugin_version;
    GW::HookEntry recorder_command_entry;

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

    void __cdecl OnRecorderCommand(GW::HookStatus*, const wchar_t*, const int argc, const LPWSTR* argv)
    {
        const auto action = argc < 2 ? std::wstring() : PluginUtils::ToLower(std::wstring(argv[1]));
        if (action.empty()) {
            if (Recording::IsRecording()) {
                StopRecording();
            }
            else {
                StartRecording();
            }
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
        else {
            PluginChat::Write(chat_sender, L"Usage: /stuckrec [start|stop|mark [note]]. Without an argument it starts or stops a recording.");
        }
    }

    void MarkResync(const Resync::Result& result)
    {
        if (!result.performed) {
            return;
        }
        Recording::Mark(Recording::Now(), std::format("resync, gap before {:.0f}, waited {:.0f} ms, server clock lead {} ms{}{}", result.gap_before, result.waited_seconds * 1000,
            result.server_clock_lead, result.gave_up_waiting ? ", gave up waiting" : "", result.trigger == Resync::Trigger::Automatic ? ", automatic" : ""));
    }

    void DrawDebugWindow()
    {
        if (!show_debug_window) {
            return;
        }
        if (ImGui::Begin("Resync (debug)", &show_debug_window, ImGuiWindowFlags_AlwaysAutoResize)) {
            const auto estimate = ServerPosition::Current();
            if (estimate.valid) {
                ImGui::TextColored(GapColor(estimate.offset), "Server position: %.0f units from you", estimate.offset);
            }
            else {
                ImGui::TextDisabled("Server position: unknown");
            }
            if (ImGui::Button("Resync now")) {
                Resync::Request(Resync::Trigger::Manual);
            }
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
#endif

    void Report(const Resync::Result& result)
    {
#ifndef NDEBUG
        MarkResync(result);
#endif
        if (result.trigger == Resync::Trigger::Automatic || result.performed) {
            return;
        }
        PluginChat::Write(chat_sender, Resync::IsAvailable() ? L"Can't resync right now." : L"Resyncing isn't available in this game client.");
    }
}

bool* ResyncPlugin::GetVisiblePtr()
{
    return &visible;
}

void ResyncPlugin::Initialize(ImGuiContext* ctx, const ImGuiAllocFns allocator_fns, const HMODULE toolbox_dll)
{
    SpeedrunPlugin::Initialize(ctx, allocator_fns, toolbox_dll);
    Resync::Initialize();
    ServerPosition::Initialize();
    GW::Chat::CreateCommand(&resync_command_entry, L"resync", OnResyncCommand);
#ifndef NDEBUG
    plugin_version = Version();
    Recording::Initialize();
    GW::Chat::CreateCommand(&recorder_command_entry, L"stuckrec", OnRecorderCommand);
#endif
}

void ResyncPlugin::SignalTerminate()
{
    GW::Chat::DeleteCommand(&resync_command_entry, L"resync");
#ifndef NDEBUG
    GW::Chat::DeleteCommand(&recorder_command_entry, L"stuckrec");
    Recording::Terminate();
#endif
    ServerPosition::Terminate();
    SpeedrunPlugin::SignalTerminate();
}

void ResyncPlugin::Terminate()
{
    WorldRenderer::Terminate();
    SpeedrunPlugin::Terminate();
}

void ResyncPlugin::Update(float)
{
    ServerPosition::Update();
#ifndef NDEBUG
    Recording::Update();
#endif
    if (const auto result = Resync::Update(ServerPosition::Current(), automatic)) {
        Report(*result);
    }
}

void ResyncPlugin::Draw(IDirect3DDevice9* device)
{
    if (!visible) {
        return;
    }
    DrawServerPosition(device);
#ifndef NDEBUG
    DrawDebugWindow();
#endif
}

void ResyncPlugin::LoadSettings(const wchar_t* folder)
{
    SpeedrunPlugin::LoadSettings(folder);
    LoadSetting("visible", visible);
    LoadSetting("showDistance", show_distance);
    LoadSetting("autoResync", automatic.enabled);
    LoadSetting("autoResyncDistance", automatic.distance);
    show_distance = std::clamp(show_distance, 0.f, max_show_distance);
    automatic.distance = std::clamp(automatic.distance, Resync::minimum_automatic_distance, max_automatic_distance);
#ifndef NDEBUG
    recordings_folder = std::filesystem::path(folder) / L"StuckRecordings";
    LoadSetting("showDebugWindow", show_debug_window);
#endif
}

void ResyncPlugin::SaveSettings(const wchar_t* folder)
{
    SaveSetting("visible", visible);
    SaveSetting("showDistance", show_distance);
    SaveSetting("autoResync", automatic.enabled);
    SaveSetting("autoResyncDistance", automatic.distance);
#ifndef NDEBUG
    SaveSetting("showDebugWindow", show_debug_window);
#endif
    SpeedrunPlugin::SaveSettings(folder);
}

bool ResyncPlugin::HasEmptySettings() const
{
    return visible && show_distance == default_show_distance && !automatic.enabled && automatic.distance == default_automatic_distance;
}

void ResyncPlugin::DrawPluginSettings()
{
    ImGui::TextWrapped("When the game server has your character somewhere else than your screen shows, a ring marks where the server has you, with a line to your character.");
    ImGui::SetNextItemWidth(200.f);
    ImGui::SliderFloat("Show when at least this far away", &show_distance, 0.f, max_show_distance, "%.0f units", ImGuiSliderFlags_AlwaysClamp);
    ImGui::Separator();
    ImGui::TextWrapped("/resync moves your character to where the server has you. It only changes what your game client shows; nothing is sent to the server.");
    ImGui::TextDisabled("For a key, bind /resync with a GWToolbox chat hotkey or an SST script.");
    ImGui::Checkbox("Resync automatically", &automatic.enabled);
    ImGui::BeginDisabled(!automatic.enabled);
    ImGui::SetNextItemWidth(200.f);
    ImGui::SliderFloat("when at least this far away", &automatic.distance, Resync::minimum_automatic_distance, max_automatic_distance, "%.0f units", ImGuiSliderFlags_AlwaysClamp);
    ImGui::TextDisabled("Waits until the distance has lasted %.2f s; at most one resync per %.0f s.", Resync::automatic_hold_seconds, Resync::automatic_cooldown_seconds);
    ImGui::EndDisabled();
#ifndef NDEBUG
    ImGui::Separator();
    ImGui::TextDisabled("Debug build");
    ImGui::Checkbox("Show the debug window", &show_debug_window);
    ImGui::TextDisabled("Chat: /stuckrec [start|stop|mark [note]]. For a key, bind it with a GWToolbox chat hotkey.");
    ImGui::TextDisabled("Recordings go to %s", PluginUtils::WStringToString(recordings_folder.wstring()).c_str());
#endif
}

std::vector<std::wstring> ResyncPlugin::UnavailableFeatures() const
{
    std::vector<std::wstring> features;
    if (!Resync::IsAvailable()) {
        features.emplace_back(L"resync");
    }
#ifndef NDEBUG
    for (auto& feature : Recording::UnavailableFeatures()) {
        features.push_back(std::move(feature));
    }
#endif
    return features;
}
