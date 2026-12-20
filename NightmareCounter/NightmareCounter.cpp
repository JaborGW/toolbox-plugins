#include "NightmareCounter.h"

#include "Recorder.h"

#include <PluginGui.h>

#include <GWCA/Constants/AgentIDs.h>
#include <GWCA/Constants/Constants.h>
#include <GWCA/Constants/Maps.h>
#include <GWCA/GameContainers/GamePos.h>
#include <GWCA/GameEntities/Agent.h>
#include <GWCA/Managers/AgentMgr.h>
#include <GWCA/Managers/ChatMgr.h>
#include <GWCA/Managers/MapMgr.h>
#include <GWCA/Managers/PartyMgr.h>
#include <GWCA/Packets/StoC.h>
#include <GWCA/Utilities/Hook.h>
#include <GWCA/stdlib/StoCMgr.h>

#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <format>
#include <functional>
#include <iterator>
#include <map>
#include <mutex>
#include <span>
#include <string>

DLLAPI ToolboxPlugin* ToolboxPluginInstance()
{
    static NightmareCounter instance;
    return &instance;
}

namespace {
    using Clock = std::chrono::steady_clock;

    constexpr auto chat_sender = L"Nightmare Counter";
    constexpr auto far_west_message = L"No Dying Nightmare in the west yet: it may be at the far south-west spot.";
    constexpr auto settle_delay = std::chrono::milliseconds(3000);
    constexpr auto far_west_delay = std::chrono::milliseconds(3000);
    constexpr uint32_t npc_agent_kind = 0x20000000;
    // Seen in game on 2026-12-20: the chamber's nightmares and aatxes had models 50 above the ones GWCA names.
    constexpr uint32_t dying_nightmare_models[] = {GW::Constants::ModelID::UW::DyingNightmare, 2368};
    constexpr uint32_t bladed_aatxe_models[] = {GW::Constants::ModelID::UW::BladedAatxe, 2389};
    constexpr uint32_t south_skeleton_type = npc_agent_kind | GW::Constants::ModelID::UW::SkeletonOfDhuum2;
    constexpr uint32_t largest_hole = 2;
    constexpr int most_nightmares = 5;
    // The west nightmare stood west of this in every run recorded, the centre one east of it.
    constexpr float west_limit = -580.f;
    constexpr float checkpoint_radius = 500.f;
    constexpr GW::Vec2f west_checkpoints[] = {{-1150.f, 7050.f}, {-900.f, 8700.f}};

    enum class Reading { Waiting, Read, Unreadable };
    enum class NorthAatxe { Unseen, Alone, WithNightmare };
    enum class Verdict { Undecided, Viable, NotViable };

    struct SeenAgent {
        uint32_t agent_type = 0;
        float x = 0;
        float y = 0;
        uint32_t time = 0;
    };

    struct Count {
        int certain = 0;
        int possible = 0;
    };

    bool wait_for_north = true;
    bool viable_when_possible = false;
    int certain_minimum = 3;
    int possible_minimum = 4;
    bool warn_far_west = false;
    bool announce_to_team = false;

    std::mutex shared_mutex;
    std::string viable_command;
    std::string not_viable_command;
    std::string status;

    GW::HookEntry packet_entry;
    std::map<uint32_t, SeenAgent> agents_seen;
    bool run_seen_from_load = false;
    bool in_chamber = false;
    bool in_normal_mode = false;
    Clock::time_point loaded_at;
    Reading reading = Reading::Waiting;
    uint32_t created = 0;
    uint32_t east_group_start = 0;
    int hole = 0;
    NorthAatxe north_aatxe = NorthAatxe::Unseen;
    Verdict verdict = Verdict::Undecided;
    bool checkpoint_passed[std::size(west_checkpoints)] = {};
    bool west_round_done = false;
    Clock::time_point west_round_done_at;
    bool far_west_warned = false;

    bool IsOneOf(const uint32_t agent_type, const std::span<const uint32_t> models)
    {
        return std::ranges::contains(models, agent_type ^ npc_agent_kind);
    }

    void StartRun(const bool from_load)
    {
        agents_seen.clear();
        run_seen_from_load = from_load;
        in_chamber = false;
        reading = Reading::Waiting;
        created = 0;
        east_group_start = 0;
        hole = 0;
        north_aatxe = NorthAatxe::Unseen;
        verdict = Verdict::Undecided;
        std::ranges::fill(checkpoint_passed, false);
        west_round_done = false;
        far_west_warned = false;
    }

    // Ids are handed out in creation order: those missing between the east group and the south skeletons are hidden nightmares.
    void ReadChamber()
    {
        for (const auto& [agent_id, agent] : agents_seen) {
            created = agent.time && (!created || agent.time < created) ? agent.time : created;
        }
        uint32_t east_group_end = 0;
        uint32_t first_skeleton = 0;
        for (const auto& [agent_id, agent] : agents_seen) {
            if (!created || agent.time != created) {
                continue;
            }
            if (agent.agent_type == south_skeleton_type) {
                first_skeleton = agent_id;
                break;
            }
            east_group_end = agent_id;
        }
        const auto created_with_map = [](const uint32_t agent_id) {
            const auto found = agents_seen.find(agent_id);
            return found != agents_seen.end() && found->second.time == created;
        };
        const auto east_group_seen = east_group_end > 2 && created_with_map(east_group_end - 1) && created_with_map(east_group_end - 2);
        if (!first_skeleton || !east_group_seen || first_skeleton - east_group_end - 1 > largest_hole) {
            reading = Reading::Unreadable;
            return;
        }
        hole = static_cast<int>(first_skeleton - east_group_end - 1);
        east_group_start = east_group_end - 2;
        reading = Reading::Read;
    }

    // The west nightmare has been there in every run where the whole west was walked; the centre one in two of three.
    Count CountWith(const NorthAatxe north)
    {
        return {hole + 1 + (north == NorthAatxe::WithNightmare), hole + 2 + (north != NorthAatxe::Alone)};
    }

    bool IsViable(const Count count)
    {
        return viable_when_possible ? count.possible >= possible_minimum : count.certain >= certain_minimum;
    }

    void Decide() GWCA_GAME_THREAD
    {
        const auto north_pending = wait_for_north && north_aatxe == NorthAatxe::Unseen;
        const auto north_matters = IsViable(CountWith(NorthAatxe::Alone)) != IsViable(CountWith(NorthAatxe::WithNightmare));
        if (north_pending && north_matters) {
            return;
        }
        const auto count = CountWith(north_aatxe);
        const auto viable = IsViable(north_pending ? CountWith(NorthAatxe::Alone) : count);
        verdict = viable ? Verdict::Viable : Verdict::NotViable;
        const auto prediction = std::format(L"Prediction: {} to {} nightmares in chamber. {}", count.certain, count.possible, viable ? L"Viable run" : L"Not a viable run");
        if (announce_to_team) {
            GW::Chat::SendChat('#', prediction.c_str());
        }
        else {
            PluginChat::Write(chat_sender, prediction);
        }
        std::string command;
        {
            const std::lock_guard lock(shared_mutex);
            command = viable ? viable_command : not_viable_command;
        }
        command.erase(0, command.find_first_not_of("/ "));
        if (!command.empty()) {
            GW::Chat::SendChat('/', PluginUtils::StringToWString(command).c_str());
        }
    }

    void WarnAboutFarWest(const GW::AgentLiving& player) GWCA_GAME_THREAD
    {
        for (size_t i = 0; i < std::size(west_checkpoints); ++i) {
            checkpoint_passed[i] = checkpoint_passed[i] || GW::GetDistance(player.pos, west_checkpoints[i]) < checkpoint_radius;
        }
        if (!west_round_done && std::ranges::all_of(checkpoint_passed, std::identity{})) {
            west_round_done = true;
            west_round_done_at = Clock::now();
        }
        if (!west_round_done || Clock::now() - west_round_done_at < far_west_delay) {
            return;
        }
        far_west_warned = true;
        const auto west_nightmare_seen = std::ranges::any_of(agents_seen, [](const auto& entry) {
            const auto& [agent_id, agent] = entry;
            return IsOneOf(agent.agent_type, dying_nightmare_models) && agent.time == created && agent_id < east_group_start && agent.x < west_limit;
        });
        if (!west_nightmare_seen) {
            GW::Chat::SendChat('#', far_west_message);
        }
    }

    std::string StatusText()
    {
        if (!run_seen_from_load) {
            return "Loaded in the middle of a run: counting starts with the next entry into the Underworld.";
        }
        if (in_normal_mode) {
            return "Normal mode: the prediction only works in hard mode.";
        }
        if (!in_chamber) {
            return "Not in the Underworld.";
        }
        if (reading == Reading::Waiting) {
            return "Reading the chamber...";
        }
        if (reading == Reading::Unreadable) {
            return "Could not read this chamber: the east group or the south skeletons did not show up as expected.";
        }
        const auto count = CountWith(north_aatxe);
        const auto north = north_aatxe == NorthAatxe::WithNightmare ? "1" : north_aatxe == NorthAatxe::Alone ? "0" : "not seen yet (walk towards 900, 7900)";
        const auto outcome = verdict == Verdict::Viable ? "viable" : verdict == Verdict::NotViable ? "not viable" : "waiting for the north aatxe";
        return std::format("Predicted {} to {} nightmares: {}\nWith the two chamber aatxes: {}\nWest: 1\nCentre: 0 or 1\nWith the north aatxe: {}", count.certain, count.possible, outcome, hole,
            north);
    }
}

void NightmareCounter::Update(float)
{
#ifndef NDEBUG
    Recorder::Update();
#endif
    const auto player = GW::Map::GetIsMapLoaded() && GW::Map::GetInstanceType() == GW::Constants::InstanceType::Explorable ? GW::Agents::GetControlledCharacter() : nullptr;
    const auto in_underworld = run_seen_from_load && player && GW::Map::GetMapID() == GW::Constants::MapID::The_Underworld;
    const auto was_in_chamber = in_chamber;
    in_normal_mode = in_underworld && !GW::PartyMgr::GetIsPartyInHardMode();
    in_chamber = in_underworld && !in_normal_mode;
    if (in_chamber && !was_in_chamber) {
        loaded_at = Clock::now();
    }
    if (in_chamber && reading == Reading::Waiting && Clock::now() - loaded_at >= settle_delay) {
        ReadChamber();
    }
    if (in_chamber && reading == Reading::Read) {
        if (verdict == Verdict::Undecided) {
            Decide();
        }
        if (warn_far_west && !far_west_warned) {
            WarnAboutFarWest(*player);
        }
    }
    auto description = StatusText();
    const std::lock_guard lock(shared_mutex);
    status = std::move(description);
}

void NightmareCounter::Draw(IDirect3DDevice9*)
{
    if (!GetVisiblePtr() || !*GetVisiblePtr()) {
        return;
    }
    ImGui::SetNextWindowSize(ImVec2(330, 130), ImGuiCond_FirstUseEver);
    if (ImGui::Begin(Name(), GetVisiblePtr(), GetWinFlags())) {
        std::string current;
        {
            const std::lock_guard lock(shared_mutex);
            current = status;
        }
        ImGui::TextWrapped("%s", current.c_str());
#ifndef NDEBUG
        Recorder::DrawWindowSection();
#endif
    }
    ImGui::End();
}

bool NightmareCounter::WndProc([[maybe_unused]] const UINT message, [[maybe_unused]] const WPARAM wparam, [[maybe_unused]] const LPARAM lparam)
{
#ifndef NDEBUG
    return Recorder::WndProc(message, wparam, lparam);
#else
    return false;
#endif
}

void NightmareCounter::DrawPluginSettings()
{
    ImGui::TextWrapped("Predicts how many Dying Nightmares the Underworld chamber holds, a few seconds after you enter and before any of them has popped. Hard mode only.");
    ImGui::TextWrapped("Not every nightmare can be told in advance, so the prediction is a range such as \"3 to 4\": 3 are there for sure, a 4th may be.");
    ImGui::Separator();
    ImGui::TextUnformatted("Call a run viable when the chamber");
    if (ImGui::RadioButton("has for sure", !viable_when_possible)) {
        viable_when_possible = false;
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(90.f);
    ImGui::InputInt("nightmares or more##certain", &certain_minimum);
    PluginGui::ShowHelp("Looks at the lower number of the range.");
    if (ImGui::RadioButton("could have", viable_when_possible)) {
        viable_when_possible = true;
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(90.f);
    ImGui::InputInt("nightmares or more##possible", &possible_minimum);
    PluginGui::ShowHelp("Looks at the higher number of the range.");
    ImGui::Checkbox("Wait until the north aatxe is in view before judging the run", &wait_for_north);
    PluginGui::ShowHelp("The north aatxe shows whether it has a nightmare once it is in compass range, about 1000 units north of the spawn.\n"
                        "The plugin still judges at once when that nightmare could not change the outcome.");
    certain_minimum = std::clamp(certain_minimum, 1, most_nightmares);
    possible_minimum = std::clamp(possible_minimum, 1, most_nightmares);
    ImGui::Checkbox("Print the prediction to team chat", &announce_to_team);
    PluginGui::ShowHelp("Otherwise only you see it.");
    ImGui::Checkbox("Tell the team when the west nightmare has not shown up on the usual round", &warn_far_west);
    PluginGui::ShowHelp("Sent to team chat once you have walked the west side without a nightmare appearing there.\n"
                        "It then stands at the far south-west spot, around (-2200, 5650).");
    static std::string viable_edit;
    static std::string not_viable_edit;
    {
        const std::lock_guard lock(shared_mutex);
        viable_edit = viable_command;
        not_viable_edit = not_viable_command;
    }
    const auto viable_changed = ImGui::InputTextWithHint("Command when viable", "/command (empty: nothing)", &viable_edit);
    const auto not_viable_changed = ImGui::InputTextWithHint("Command when not viable", "/command (empty: nothing)", &not_viable_edit);
    if (viable_changed || not_viable_changed) {
        const std::lock_guard lock(shared_mutex);
        viable_command = viable_edit;
        not_viable_command = not_viable_edit;
    }
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("The range adds up: the nightmares with the two single chamber aatxes (known 3 seconds after loading), the west one (always there), "
                       "the one with the north aatxe (known once it is in view) and a centre one that is there in about two runs of three and cannot be told in advance.");
    ImGui::PopStyleColor();
#ifndef NDEBUG
    Recorder::DrawSettings();
#endif
}

bool NightmareCounter::HasEmptySettings() const
{
    const std::lock_guard lock(shared_mutex);
    const auto defaults = wait_for_north && !viable_when_possible && certain_minimum == 3 && possible_minimum == 4 && !warn_far_west && !announce_to_team && viable_command.empty() &&
                          not_viable_command.empty() && HasDefaultWindowSettings();
#ifndef NDEBUG
    return defaults && Recorder::GetSettings() == Recorder::Settings{};
#else
    return defaults;
#endif
}

void NightmareCounter::LoadSettings(const wchar_t* folder)
{
    SpeedrunPlugin::LoadSettings(folder);
    LoadSetting("waitForNorth", wait_for_north);
    LoadSetting("viableWhenPossible", viable_when_possible);
    LoadSetting("certainMinimum", certain_minimum);
    LoadSetting("possibleMinimum", possible_minimum);
    LoadSetting("warnFarWest", warn_far_west);
    LoadSetting("announceToTeam", announce_to_team);
    {
        const std::lock_guard lock(shared_mutex);
        LoadSetting("viableCommand", viable_command);
        LoadSetting("notViableCommand", not_viable_command);
    }
#ifndef NDEBUG
    Recorder::SetPluginsFolder(folder);
    LoadSetting("captureKey", Recorder::GetSettings().capture_hotkey.key);
    LoadSetting("captureMod", Recorder::GetSettings().capture_hotkey.modifier);
    LoadSetting("autoCapture", Recorder::GetSettings().auto_capture);
#endif
}

void NightmareCounter::SaveSettings(const wchar_t* folder)
{
    SaveSetting("waitForNorth", wait_for_north);
    SaveSetting("viableWhenPossible", viable_when_possible);
    SaveSetting("certainMinimum", certain_minimum);
    SaveSetting("possibleMinimum", possible_minimum);
    SaveSetting("warnFarWest", warn_far_west);
    SaveSetting("announceToTeam", announce_to_team);
    {
        const std::lock_guard lock(shared_mutex);
        SaveSetting("viableCommand", viable_command);
        SaveSetting("notViableCommand", not_viable_command);
    }
#ifndef NDEBUG
    SaveSetting("captureKey", Recorder::GetSettings().capture_hotkey.key);
    SaveSetting("captureMod", Recorder::GetSettings().capture_hotkey.modifier);
    SaveSetting("autoCapture", Recorder::GetSettings().auto_capture);
#endif
    SpeedrunPlugin::SaveSettings(folder);
}

void NightmareCounter::Initialize(ImGuiContext* ctx, const ImGuiAllocFns allocator_fns, const HMODULE toolbox_dll)
{
    SpeedrunPlugin::Initialize(ctx, allocator_fns, toolbox_dll);
    StartRun(false);
    using namespace GW::Packet::StoC;
    GW::StoC::RegisterPacketCallback<InstanceLoadFile>(&packet_entry, [](GW::HookStatus*, const InstanceLoadFile*) GWCA_GAME_THREAD {
        StartRun(true);
    });
    GW::StoC::RegisterPacketCallback<AgentAdd>(&packet_entry, [](GW::HookStatus*, const AgentAdd* packet) GWCA_GAME_THREAD {
        if (!agents_seen.try_emplace(packet->agent_id, SeenAgent{packet->agent_type, packet->position.x, packet->position.y, packet->time}).second) {
            return;
        }
        const auto on_north_stairs = packet->position.x > 300.f && packet->position.x < 2200.f && packet->position.y > 11500.f && packet->position.y < 13300.f;
        if (north_aatxe == NorthAatxe::Unseen && on_north_stairs && IsOneOf(packet->agent_type, bladed_aatxe_models)) {
            // A lone walker has never been given a position time; the group with a nightmare gets one when it is activated.
            north_aatxe = packet->time ? NorthAatxe::WithNightmare : NorthAatxe::Alone;
        }
    });
#ifndef NDEBUG
    Recorder::Initialize();
#endif
}

void NightmareCounter::SignalTerminate()
{
    GW::StoC::RemoveCallbacks(&packet_entry);
#ifndef NDEBUG
    Recorder::SignalTerminate();
#endif
    SpeedrunPlugin::SignalTerminate();
}

bool NightmareCounter::CanTerminate()
{
#ifndef NDEBUG
    if (!Recorder::CanTerminate()) {
        return false;
    }
#endif
    return SpeedrunPlugin::CanTerminate();
}
