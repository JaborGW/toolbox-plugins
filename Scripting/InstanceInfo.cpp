#include <GameIds.h>
#include <InstanceInfo.h>

#include <DecodedText.h>

#include <GWCA/GameEntities/Party.h>
#include <GWCA/GameEntities/Player.h>
#include <GWCA/GameEntities/NPC.h>

#include <GWCA/Context/WorldContext.h>

#include <GWCA/stdlib/StoCMgr.h>
#include <GWCA/stdlib/AgentMgr.h>
#include <GWCA/stdlib/ItemMgr.h>
#include <GWCA/Managers/PartyMgr.h>
#include <GWCA/stdlib/UIMgr.h>
#include <GWCA/Managers/MapMgr.h>

#include <GWCA/Packets/StoC.h>
#include <GWCA/Constants/ItemIDs.h>

#include <ScriptIO.h>
#include <enumUtils.h>

namespace {
    GW::HookEntry InstanceLoadFile_Entry;
    GW::HookEntry UseItem_Entry;
    GW::HookEntry FinishSkill_Entry;
    GW::HookEntry ManipulateMapObject_Entry;
    GW::HookEntry DungeonReward_Entry;
    GW::HookEntry CountdownStart_Entry;

    bool isTargetableMiniPet(uint32_t itemId) 
    {
        switch (itemId) 
        {
            case GameIds::ItemID::GuildLord:
            case GameIds::ItemID::HighPriestZhang:
            case GameIds::ItemID::GhostlyPriest:
            case GameIds::ItemID::RiftWarden:
                return true;
            default:
                return false;
        }
    }

    void removeTextInAngledBrackets(std::string& str)
    {
        while (true) 
        {
            const auto start = str.find_first_of('<');
            const auto end = str.find_first_of('>',start);

            if (start == std::string::npos || end == std::string::npos) break;
            str.erase(start, end+1);
        }
    }
}

void InstanceInfo::initialize()
{
    GW::StoC::RegisterPostPacketCallback<GW::Packet::StoC::InstanceLoadFile>(&InstanceLoadFile_Entry, [this](GW::HookStatus*, const GW::Packet::StoC::InstanceLoadFile*) {
        using namespace std::chrono_literals;

        this->storedTargets.clear();
        this->doorStatus.clear();
        instanceIsCompleted = false;

        mpStatus.poppedMinipetId = std::nullopt;
        mpStatus.lastPop = std::chrono::steady_clock::now() - 1h;

        ++instanceId;
    });
    
    GW::StoC::RegisterPacketCallback(&CountdownStart_Entry, GAME_SMSG_INSTANCE_COUNTDOWN, [this](GW::HookStatus*, GW::Packet::StoC::PacketBase*) {
        this->instanceIsCompleted = true;
    });
    GW::StoC::RegisterPacketCallback<GW::Packet::StoC::DungeonReward>(&DungeonReward_Entry, [this](GW::HookStatus*, GW::Packet::StoC::DungeonReward*) {
        this->instanceIsCompleted = true;
    });

    RegisterUIMessageCallback(&UseItem_Entry, GW::UI::UIMessage::kSendUseItem, [&](GW::HookStatus*, GW::UI::UIMessage, void* wparam, void*) {
        if (!wparam) return;

        const auto item = GW::Items::GetItemById((uint32_t)wparam);
        if (!item) return;

        const auto isGhostInTheBox = item->model_id == GW::Constants::ItemID::GhostInTheBox;
        if (!isGhostInTheBox && !isTargetableMiniPet(item->model_id)) return;

        if (mpStatus.poppedMinipetId && mpStatus.poppedMinipetId.value() == item->model_id) {
            mpStatus.poppedMinipetId = std::nullopt;
            return;
        }

        const auto now = std::chrono::steady_clock::now();
        if (std::chrono::duration_cast<std::chrono::milliseconds>(now - mpStatus.lastPop).count() < 10'010) {
            return;
        }
        mpStatus.lastPop = now;

        if (!isGhostInTheBox) {
            mpStatus.poppedMinipetId = item->model_id;
        }
    });
    GW::StoC::RegisterPacketCallback<GW::Packet::StoC::ManipulateMapObject>(&ManipulateMapObject_Entry, [this](GW::HookStatus*, const GW::Packet::StoC::ManipulateMapObject* packet) 
    {
        if (GW::Map::GetInstanceType() != GW::Constants::InstanceType::Explorable || packet->animation_stage != 2) return;

        if (packet->animation_type == 16)
        {
            doorStatus[(DoorID)packet->object_id] = DoorStatus::Open;
        }
        else if (packet->animation_type == 9 || packet->animation_type == 3)
        {
            doorStatus[(DoorID)packet->object_id] = DoorStatus::Closed;
        }
    });
}

void InstanceInfo::terminate() 
{
    GW::StoC::RemovePostCallback<GW::Packet::StoC::InstanceLoadFile>(&InstanceLoadFile_Entry);
    GW::StoC::RemovePostCallback<GW::Packet::StoC::DungeonReward>(&DungeonReward_Entry);
    GW::StoC::RemovePostCallback<GW::Packet::StoC::ManipulateMapObject>(&ManipulateMapObject_Entry);
    GW::StoC::RemoveCallbacks(&CountdownStart_Entry);
    RemoveUIMessageCallback(&UseItem_Entry, GW::UI::UIMessage::kSendUseItem);
}

std::string InstanceInfo::getDecodedAgentName(GW::AgentID id)
{
    const auto world = GW::GetWorldContext();
    if (!world || id >= world->agent_infos.size()) return "";
    const wchar_t* encodedName = world->agent_infos[id].name_enc;

    if (!encodedName)
    {
        for (const auto& player : world->players)
        {
            if (player.agent_id == id) {
                encodedName = player.name_enc;
                break;
            }
        }
    }

    if (!encodedName) 
    {
        const auto agent = GW::Agents::GetAgentByID(id);
        const auto living = agent ? agent->GetAsAgentLiving() : nullptr;
        if (!living) return "";
        const auto npc = GW::Agents::GetNPCByID(living->player_number);
        encodedName = npc ? npc->name_enc : nullptr;
    }

    return DecodedText::Utf8(DecodedText::Get(encodedName));
}
std::string InstanceInfo::getDecodedItemName(uint32_t item_id)
{
    const auto item = GW::Items::GetItemById(item_id);
    if (!item) return "";
    auto decoded = DecodedText::Utf8(DecodedText::Get(item->single_item_name));
    removeTextInAngledBrackets(decoded);
    return decoded;
}

bool InstanceInfo::canPopAgent() const 
{
    const auto now = std::chrono::steady_clock::now();
    return std::chrono::duration_cast<std::chrono::milliseconds>(now - mpStatus.lastPop).count() >= 10'010;
}
bool InstanceInfo::hasMinipetPopped() const 
{
    return mpStatus.poppedMinipetId != std::nullopt;
}

void InstanceInfo::storeTarget(const GW::AgentLiving* agent, int storageId) 
{
    if (!agent)
    {
        auto it = storedTargets.find(storageId);
        if (it != storedTargets.end())
        {
            storedTargets.erase(it);
        }
        return;
    } 
    storedTargets[storageId] = agent->agent_id;
}
const GW::AgentLiving* InstanceInfo::retrieveTarget(int storageId) const
{
    const auto it = storedTargets.find(storageId);
    if (it == storedTargets.end()) return nullptr;
    const auto agent = GW::Agents::GetAgentByID(it->second);
    if (agent && agent->GetIsLivingType()) 
    {
        return agent->GetAsAgentLiving();
    }
    return nullptr;
}

bool InstanceInfo::isStoredTarget(const GW::AgentLiving& agent) const
{
    return std::ranges::any_of(storedTargets, [agent](const auto& element) {
        return element.second == agent.agent_id;
    });
}
