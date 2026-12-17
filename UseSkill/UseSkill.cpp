#include "UseSkill.h"

#include <GWCA/Constants/Constants.h>
#include <GWCA/GameEntities/Skill.h>
#include <GWCA/Managers/AgentMgr.h>
#include <GWCA/Managers/ChatMgr.h>
#include <GWCA/Managers/MapMgr.h>
#include <GWCA/Managers/MemoryMgr.h>
#include <GWCA/Managers/SkillbarMgr.h>
#include <GWCA/Managers/UIMgr.h>
#include <GWCA/Packets/StoC.h>
#include <GWCA/Utilities/Hook.h>
#include <GWCA/stdlib/StoCMgr.h>

#include <imgui.h>
#include <PluginUtils.h>
#include <Logger.h>

#include <Windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <vector>

DLLAPI ToolboxPlugin* ToolboxPluginInstance()
{
    static UseSkillPlugin instance;
    return &instance;
}

namespace {
    using Clock = std::chrono::steady_clock;

    GW::HookEntry send_chat_entry;
    GW::HookEntry instance_load_entry;
    std::vector<uint32_t> slots_by_priority;
    Clock::time_point last_use = Clock::now();
    float usage_delay = 1.f;

    std::vector<uint32_t> ParseSlots(const int argc, const LPWSTR* argv)
    {
        std::vector<uint32_t> slots;
        const auto add = [&slots](const unsigned int number) {
            if (number >= 1 && number <= 8 && !std::ranges::contains(slots, number - 1)) {
                slots.insert(slots.begin(), number - 1);
            }
        };
        for (auto i = argc - 1; i > 0; --i) {
            unsigned int number = 0;
            errno = 0;
            if (!PluginUtils::ParseUInt(argv[i], &number, 10) || number < 1) {
                Log::Error("Invalid argument '%ls', please use an integer value", argv[i]);
                continue;
            }
            for (; number >= 10; number /= 10) {
                add(number % 10);
            }
            add(number);
        }
        return slots;
    }

    GWCA_GAME_THREAD void __cdecl OnSendChat(GW::HookStatus* status, GW::UI::UIMessage, void* wparam, void*, void*)
    {
        const auto packet = static_cast<GW::UI::UIPacket::kSendChatMessage*>(wparam);
        if (status->blocked || !packet || !packet->message || !*packet->message || GW::Chat::GetChannel(*packet->message) != GW::Chat::CHANNEL_COMMAND) {
            return;
        }
        auto argc = 0;
        const auto argv = CommandLineToArgvW(packet->message + 1, &argc);
        if (!argv) {
            return;
        }
        if (argc > 0 && PluginUtils::ToLower(argv[0]) == L"useskill") {
            status->blocked = true;
            slots_by_priority.clear();
            const auto map_ready = GW::Map::GetInstanceType() != GW::Constants::InstanceType::Loading && !GW::Map::GetIsObserving() && GW::MemoryMgr::GetGWWindowHandle() == GetActiveWindow();
            const auto stop = argc < 2 || PluginUtils::ToLower(argv[1]) == L"stop" || PluginUtils::ToLower(argv[1]) == L"off";
            if (map_ready && !stop) {
                slots_by_priority = ParseSlots(argc, argv);
            }
        }
        LocalFree(argv);
    }
}

void UseSkillPlugin::Update(float)
{
    if (slots_by_priority.empty() || GW::Map::GetInstanceType() != GW::Constants::InstanceType::Explorable || GW::Map::GetIsObserving()) {
        return;
    }
    const auto now = Clock::now();
    if (std::chrono::duration<float>(now - last_use).count() <= usage_delay) {
        return;
    }
    const auto skillbar = GW::SkillbarMgr::GetPlayerSkillbar();
    if (!skillbar || !skillbar->IsValid()) {
        return;
    }
    for (const auto slot : slots_by_priority) {
        const auto& skill = skillbar->skills[slot];
        if (skill.skill_id == GW::Constants::SkillID::No_Skill) {
            continue;
        }
        const auto data = GW::SkillbarMgr::GetSkillConstantData(skill.skill_id);
        if (!data) {
            continue;
        }
        const auto ready = data->adrenaline == 0 ? skill.GetRecharge() == 0 : skill.adrenaline_a == data->adrenaline;
        if (!ready) {
            continue;
        }
        GW::SkillbarMgr::UseSkill(slot, GW::Agents::GetTargetId());
        usage_delay = std::max(data->activation + data->aftercast, .25f);
        last_use = now;
        return;
    }
}

void UseSkillPlugin::DrawPluginSettings()
{
    ImGui::TextWrapped("'/useskill <slots>' uses the skills in those slots on recharge, the first one listed first when several are ready, "
                       "e.g. '/useskill 5', '/useskill 1 2 3' or '/useskill 123'.");
    ImGui::TextWrapped("'/useskill', '/useskill stop' or '/useskill off' stops, and so does changing maps.");
    ImGui::TextDisabled("While this plugin is loaded, it handles /useskill instead of GWToolbox.");
}

void UseSkillPlugin::Initialize(ImGuiContext* ctx, const ImGuiAllocFns allocator_fns, const HMODULE toolbox_dll)
{
    SpeedrunPlugin::Initialize(ctx, allocator_fns, toolbox_dll);
    // Before GWCA's command dispatcher (altitude +1), which skips a blocked message, so toolbox's own /useskill stays quiet.
    GW::UI::RegisterUIMessageCallback(&send_chat_entry, GW::UI::UIMessage::kSendChatMessage, OnSendChat, nullptr, -0x8000);
    GW::StoC::RegisterPacketCallback<GW::Packet::StoC::InstanceLoadFile>(&instance_load_entry, [](GW::HookStatus*, const GW::Packet::StoC::InstanceLoadFile*) {
        slots_by_priority.clear();
    });
}

void UseSkillPlugin::SignalTerminate()
{
    GW::StoC::RemoveCallback<GW::Packet::StoC::InstanceLoadFile>(&instance_load_entry);
    GW::UI::RemoveUIMessageCallback(&send_chat_entry, GW::UI::UIMessage::kSendChatMessage);
    slots_by_priority.clear();
    SpeedrunPlugin::SignalTerminate();
}
