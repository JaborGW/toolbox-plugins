#include <GamePatterns.h>

#include <GameIdInput.h>
#include <ActionImpls.h>

#include <ConditionIO.h>
#include <CharacteristicIO.h>
#include <ActionIO.h>
#include <InstanceInfo.h>
#include <QuestInfo.h>
#include <ScriptVariables.h>
#include <enumUtils.h>

#include <GWCA/stdlib/AgentMgr.h>
#include <GWCA/stdlib/SkillbarMgr.h>
#include <GWCA/stdlib/GameThreadMgr.h>
#include <GWCA/stdlib/ItemMgr.h>
#include <GWCA/stdlib/ChatMgr.h>
#include <GWCA/stdlib/StoCMgr.h>
#include <GWCA/Managers/MapMgr.h>
#include <GWCA/Managers/EffectMgr.h>
#include <GWCA/stdlib/UIMgr.h>
#include <GWCA/Managers/PartyMgr.h>
#include <GWCA/Managers/CameraMgr.h>
#include <GWCA/Managers/QuestMgr.h>

#include <GWCA/Packets/Opcodes.h>
#include <GWCA/Packets/StoC.h>

#include <GWCA/GameEntities/Agent.h>
#include <GWCA/GameEntities/Skill.h>
#include <GWCA/GameEntities/Party.h>
#include <GWCA/GameEntities/Quest.h>
#include <GWCA/GameEntities/Camera.h>
#include <GWCA/GameEntities/Pathing.h>

#include <GWCA/Utilities/Scanner.h>

#include <misc/cpp/imgui_stdlib.h>
#include <PluginGui.h>
#include <PluginChat.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <limits>
#include <span>
#include <vector>
#include <xmmintrin.h>
#include <numbers>
#include <optional>

namespace {
    const std::string missingContentToken = "/";
    const std::string endOfListToken = ">";
    constexpr float indent = 25.f;
    constexpr double eps = 1e-3;
    GW::HookEntry goToTargetActionHook;

    struct MoveTarget {
        float x;
        float y;
        uint32_t plane;
        uint32_t trapezoid;
    };

    // GWCA's Move hands the plane to the game as a float, which only plane 0 survives.
    GWCA_GAME_THREAD void moveOnPlane(const GW::GamePos& pos)
    {
        static const auto move = reinterpret_cast<void(__cdecl*)(MoveTarget*)>(GamePatterns::FindMoveTo());
        if (!move || pos.zplane == 0) {
            GW::Agents::Move(pos);
            return;
        }
        MoveTarget target{pos.x, pos.y, pos.zplane, 0};
        move(&target);
    }

    GW::Constants::Bag toGwcaBag(Bag bag)
    {
        switch (bag) {
            case Bag::Backpack:
                return GW::Constants::Bag::Backpack;
            case Bag::BeltPouch:
                return GW::Constants::Bag::Belt_Pouch;
            case Bag::Bag1:
                return GW::Constants::Bag::Bag_1;
            case Bag::Bag2:
                return GW::Constants::Bag::Bag_2;
            case Bag::EquipmentPack:
                return GW::Constants::Bag::Equipment_Pack;
            default:
                return GW::Constants::Bag::Backpack;
        }
    }
    bool isEquippable(GW::Constants::ItemType type) 
    {
        switch (type) {
            case GW::Constants::ItemType::Axe:
            case GW::Constants::ItemType::Boots:
            case GW::Constants::ItemType::Bow:
            case GW::Constants::ItemType::Chestpiece:
            case GW::Constants::ItemType::Offhand:
            case GW::Constants::ItemType::Gloves:
            case GW::Constants::ItemType::Hammer:
            case GW::Constants::ItemType::Headpiece:
            case GW::Constants::ItemType::Leggings:
            case GW::Constants::ItemType::Wand:
            case GW::Constants::ItemType::Shield:
            case GW::Constants::ItemType::Staff:
            case GW::Constants::ItemType::Sword:
            case GW::Constants::ItemType::Daggers:
            case GW::Constants::ItemType::Scythe:
            case GW::Constants::ItemType::Spear:
                return true;
            default:
                return false;
        }
    }
    GW::Item* FindMatchingItem(Bag bagId, uint8_t slot)
    {
        const auto* bag = GW::Items::GetBag(toGwcaBag(bagId));
        if (!bag) return nullptr;
        for (auto item : bag->items)
            if (item && item->slot == slot) return item;
        return nullptr;
    }
    GW::Item* FindMatchingItem(GW::Constants::Bag _bag_idx, uint32_t model_id, std::optional<uint32_t> modstruct = std::nullopt)
    {
        GW::Bag* bag = GW::Items::GetBag(_bag_idx);
        if (!bag) return nullptr;
        for (auto item : bag->items) {
            if (!item) continue;

            auto modStructFound = !modstruct.has_value();
            for (size_t i = 0; !modStructFound && i < item->mod_struct_size; i++)
                modStructFound = *modstruct == item->mod_struct[i].mod;
            
            if (modStructFound && item->model_id == model_id)
                return item;
        }
        return nullptr;
    }
    GW::Item* FindMatchingItem(uint32_t model_id, std::optional<uint32_t> modstruct = std::nullopt)
    {
        constexpr size_t bags_size = static_cast<size_t>(GW::Constants::Bag::Equipment_Pack) + 1;

        GW::Item* item = nullptr;
        for (size_t i = static_cast<size_t>(GW::Constants::Bag::Backpack); i < bags_size && !item; i++)
            item = FindMatchingItem(static_cast<GW::Constants::Bag>(i), model_id, modstruct);
        if (!item) 
            item = FindMatchingItem(GW::Constants::Bag::Equipped_Items, model_id, modstruct);
        return item;
    }
    std::optional<std::pair<GW::Constants::Bag, uint32_t>> findEmptyItemSlot()
    {
        using GW::Constants::Bag;
        for (const auto bagSlot : {Bag::Backpack, Bag::Belt_Pouch, Bag::Bag_1, Bag::Bag_2, Bag::Equipment_Pack})
        {
            const auto bag = GW::Items::GetBag(bagSlot);
            if (!bag) continue;

            for (uint32_t itemSlot = 0; itemSlot < bag->items.size(); ++itemSlot) 
            {
                if (!bag->items[itemSlot]) return std::pair{bagSlot, itemSlot};
            }
        }
        return std::nullopt;
    }
    GWCA_GAME_THREAD void SafeEquip(GW::Item* item)
    {
        GW::AgentLiving* p = GW::Agents::GetControlledCharacter();
        if (!item || !p || p->GetIsDead() || p->GetIsKnockedDown() || p->GetIsCasting()) return;
        if (p->skill) {
            GW::GameThread::Enqueue([]() GWCA_SAFE_POINT { GW::UI::Keypress(GW::UI::ControlAction_CancelAction); });
        }
        if (!p->GetIsIdle() && !p->GetIsMoving()) {
            GW::Agents::Move(p->pos);
        }
        GW::GameThread::Enqueue([itemId = item->item_id]() GWCA_SAFE_POINT {
            if (const auto current = GW::Items::GetItemById(itemId)) GW::Items::EquipItem(current);
        });
    }
    const GW::AgentLiving* findAgentWithId(uint32_t id)
    {
        const auto agents = GW::Agents::GetAgentArray();
        if (!agents) return nullptr;
        for (const auto* agent : *agents) {
            if (!agent) continue;
            if (const auto living = agent->GetAsAgentLiving(); living && living->player_number == id) return living;
        }
        return nullptr;
    }
    float angleToAgent(const GW::AgentLiving* player, const GW::AgentLiving* agent)
    {
        if (GW::GetSquareDistance(player->pos, agent->pos) < eps) return 0.f;
        constexpr auto radiansToDegree = 180.f / 3.141592741f;
        const auto angleBetweenNormalizedVectors = [](GW::Vec2f a, GW::Vec2f b) {
            return std::acos(a.x * b.x + a.y * b.y);
        };
        const auto forwards = GW::Normalize(GW::Vec2f{player->rotation_cos, player->rotation_sin});
        const auto toTarget = GW::Normalize(GW::Vec2f{agent->pos.x - player->pos.x, agent->pos.y - player->pos.y});
        return angleBetweenNormalizedVectors(forwards, toTarget) * radiansToDegree;
    }

    std::optional<std::pair<size_t, size_t>> getHeroWithSkill(GW::Constants::SkillID skillId, std::optional<GW::Constants::HeroID> heroId)
    {
        const auto heroSkillSlot = [&](GW::AgentID agentId) -> std::optional<size_t>
        {
            const auto skillBarArray = GW::SkillbarMgr::GetSkillbarArray();
            if (!skillBarArray) return {};
            const auto agentSkillBar = std::ranges::find_if(*skillBarArray, [&](const auto& skillbar){ return skillbar.agent_id == agentId; });
            if (agentSkillBar == skillBarArray->end()) return {};
            if (const auto skillBarSkill = agentSkillBar->GetSkillById(skillId); skillBarSkill && skillBarSkill->GetRecharge() == 0) 
                return skillBarSkill - &agentSkillBar->skills[0];
            return {};
        };

        const auto partyInfo = GW::PartyMgr::GetPartyInfo();
        if (!partyInfo) 
            return {};
        const auto& party_heros = partyInfo->heroes;
        if (!party_heros.valid()) 
            return {};

        const auto player = GW::Agents::GetControlledCharacter();
        if (!player) 
            return {};
        
        for (auto heroIt = party_heros.begin(); heroIt != party_heros.end(); ++heroIt)
        {
            if (heroIt->owner_player_id != player->login_number || (heroId && heroIt->hero_id != heroId.value())) continue;
            if (const auto skillSlot = heroSkillSlot(heroIt->agent_id)) 
                return std::pair{heroIt - party_heros.begin(), *skillSlot};
        }
        return {};
    }

    int GetHealthRegenPips(const GW::AgentLiving* agent)
    {
        if (!agent || agent->GetIsDead()) return 0;
        const float health_regen_per_second = agent->max_hp * agent->hp_pips;
        return (int)std::ceil(health_regen_per_second / 2.f); // 1 pip = 2 health per second
    }
}

/// ------------- MoveToAction -------------
MoveToAction::MoveToAction()
{
    if (auto player = GW::Agents::GetControlledCharacter()) 
    {
        pos = player->pos;
    }
}
MoveToAction::MoveToAction(InputStream& stream)
{
    stream >> pos.x >> pos.y >> accuracy >> moveBehaviour;
}
void MoveToAction::serialize(OutputStream& stream) const
{
    Action::serialize(stream);

    stream << pos.x << pos.y << accuracy << moveBehaviour;
}
void MoveToAction::initialAction()
{
    Action::initialAction();

    hasBegunWalking = false;

    GW::GameThread::Enqueue([pos = this->pos]() GWCA_SAFE_POINT -> void {
        GW::Agents::Move(pos);
    });
}
ActionStatus MoveToAction::isComplete() const
{
    if (moveBehaviour == MoveToBehaviour::ImmediateFinish) return ActionStatus::Complete;

    const auto player = GW::Agents::GetControlledCharacter();
    if (!player) return ActionStatus::Error;

    const auto distance = GW::GetDistance(player->pos, pos);

    if (distance > GW::Constants::Range::Compass) 
    {
        return ActionStatus::Error; // We probably teled
    }

    if (!player->GetIsMoving() && distance > accuracy + eps) 
    {
        if (moveBehaviour == MoveToBehaviour::RepeatIfIdle) 
        {
            constexpr auto radius = 5;
            float px = pos.x + float(rand() % radius - radius / 2) / radius;
            float py = pos.y + float(rand() % radius - radius / 2) / radius;

            const auto now = std::chrono::steady_clock::now();
            const auto elapsedTime = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - lastMovePacketTime).count();
            if (elapsedTime > 50) {
                lastMovePacketTime = now;
                GW::GameThread::Enqueue([pos = GW::GamePos{px, py, pos.zplane}]() GWCA_SAFE_POINT {
                    GW::Agents::Move(pos);
                });
            }
        }
        else if (hasBegunWalking)
        {
            return ActionStatus::Complete;
        }
    }

    hasBegunWalking |= player->GetIsMoving();

    return distance < accuracy + eps ? ActionStatus::Complete : ActionStatus::Running;
}
void MoveToAction::drawSettings(){
    ImGui::PushID(drawId());

    ImGui::Text("Move to:");
    ImGui::PushItemWidth(90);
    ImGui::SameLine();
    ImGui::InputFloat("x", &pos.x, 0.0f, 0.0f);
    ImGui::SameLine();
    ImGui::InputFloat("y", &pos.y, 0.0f, 0.0f);
    ImGui::SameLine();
    ImGui::InputFloat("Accuracy", &accuracy, 0.0f, 0.0f);
    ImGui::SameLine();
    drawEnumButton(moveBehaviour, {.last = MoveToBehaviour::ImmediateFinish, .width = 310.f});
    ImGui::PopItemWidth();

    ImGui::PopID();
}
/// ------------- MoveToTargetPositionAction -------------
MoveToTargetPositionAction::MoveToTargetPositionAction(InputStream& stream)
{
    stream >> targetDistance >> moveBehaviour >> accuracy;
}
void MoveToTargetPositionAction::serialize(OutputStream& stream) const
{
    Action::serialize(stream);

    stream << targetDistance << moveBehaviour << accuracy;
}
void MoveToTargetPositionAction::initialAction()
{
    Action::initialAction();

    hasBegunWalking = false;
    const auto player = GW::Agents::GetControlledCharacter();
    const auto target = GW::Agents::GetTargetAsAgentLiving();
    hasTarget = target;
    if (!player || !hasTarget) return;

    pos = target->pos;
    if (targetDistance > 0.f) {
        const auto direction = GW::Normalize(pos - player->pos);
        pos = pos - direction * targetDistance;
    }
    GW::GameThread::Enqueue([pos = this->pos]() GWCA_SAFE_POINT -> void {
        GW::Agents::Move(pos);
    });
}
ActionStatus MoveToTargetPositionAction::isComplete() const
{
    if (!hasTarget) return ActionStatus::Error;
    if (moveBehaviour == MoveToBehaviour::ImmediateFinish) return ActionStatus::Complete;

    const auto player = GW::Agents::GetControlledCharacter();
    if (!player) return ActionStatus::Error;

    const auto distance = GW::GetDistance(player->pos, pos);

    if (distance > GW::Constants::Range::Compass) {
        return ActionStatus::Error; // We probably teled
    }

    if (!player->GetIsMoving() && distance > accuracy + eps) {
        if (moveBehaviour == MoveToBehaviour::RepeatIfIdle) {
            constexpr auto radius = 5;
            float px = pos.x + float(rand() % radius - radius / 2) / radius;
            float py = pos.y + float(rand() % radius - radius / 2) / radius;

            const auto now = std::chrono::steady_clock::now();
            const auto elapsedTime = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - lastMovePacketTime).count();
            if (elapsedTime > 50) {
                lastMovePacketTime = now;
                GW::GameThread::Enqueue([pos = GW::GamePos{px, py, pos.zplane}]() GWCA_SAFE_POINT {
                    GW::Agents::Move(pos);
                });
            }
        }
        else if (hasBegunWalking) {
            return ActionStatus::Complete;
        }
    }

    hasBegunWalking |= player->GetIsMoving();

    return distance < accuracy + eps ? ActionStatus::Complete : ActionStatus::Running;
}
void MoveToTargetPositionAction::drawSettings()
{
    ImGui::PushID(drawId());

    ImGui::Text("Move to distance from current target");
    ImGui::SameLine();
    ImGui::PushItemWidth(90.f);
    ImGui::InputFloat("Distance", &targetDistance, 0.0f, 0.0f);
    if (moveBehaviour != MoveToBehaviour::ImmediateFinish) {
        ImGui::SameLine();
        ImGui::InputFloat("Accuracy", &accuracy, 0.0f, 0.0f);
    }
    ImGui::SameLine();
    drawEnumButton(moveBehaviour, {.last = MoveToBehaviour::ImmediateFinish, .width = 310.f});
    ImGui::PopItemWidth();

    ImGui::PopID();
}

/// ------------- MoveInchwiseAction -------------
namespace {
    std::optional<GW::Vec2f> InchwiseOffset(const GW::AgentLiving& player, float forward, float right, ReferenceFrame refFrame) GWCA_GAME_THREAD
    {
        if (refFrame == ReferenceFrame::Player) {
            constexpr auto pi = 3.141592741f;

            const auto forwardsVec = GW::Normalize(GW::Vec2f{player.rotation_cos, player.rotation_sin});
            const auto rightVec = GW::Vec2f{std::cos(player.rotation_angle + pi / 2), std::sin(player.rotation_angle + pi / 2)};

            return forward * forwardsVec + right * rightVec;
        }
        const auto camera = GW::CameraMgr::GetCamera();
        if (!camera) return std::nullopt;

        const auto view = camera->look_at_target - camera->position;
        const auto horizontalView = GW::Vec2f{view.x, view.y};
        if (GW::GetNorm(horizontalView) < 1e-3f) return std::nullopt;

        const auto forwardsVec = GW::Normalize(horizontalView);
        const auto rightVec = GW::Vec2f{forwardsVec.y, -forwardsVec.x};

        return forward * forwardsVec + right * rightVec;
    }
}
MoveInchwiseAction::MoveInchwiseAction(InputStream& stream)
{
    stream >> forward >> right >> refFrame;
}
void MoveInchwiseAction::serialize(OutputStream& stream) const
{
    Action::serialize(stream);

    stream << forward << right << refFrame;
}
void MoveInchwiseAction::initialAction()
{
    Action::initialAction();

    stepPending = false;
    stepSentTime = {};
    axisError = 0.f;
    remainingSteps = static_cast<int>(std::lround(std::hypot(forward, right)));
}
ActionStatus MoveInchwiseAction::isComplete() const
{
    const auto player = GW::Agents::GetControlledCharacter();
    if (!player) return ActionStatus::Error;

    if (stepPending) {
        constexpr auto reachedDistance = 0.1f;
        constexpr auto stepTimeout = std::chrono::milliseconds{100};

        const auto reached = GW::GetDistance(player->pos, stepTarget) < reachedDistance;
        const auto settledElsewhere = !player->GetIsMoving() && GW::GetDistance(player->pos, stepStart) > 0.01f;
        const auto timedOut = std::chrono::steady_clock::now() - stepSentTime >= stepTimeout;
        if (!reached && !settledElsewhere && !timedOut) return ActionStatus::Running;
        stepPending = false;
    }
    if (remainingSteps <= 0) return ActionStatus::Complete;

    // Shorter gaps trip a server-side rate limit, after which steps no longer pass through entities for a while.
    constexpr auto minStepInterval = std::chrono::milliseconds{85};
    if (player->GetIsMoving() || std::chrono::steady_clock::now() - stepSentTime < minStepInterval) return ActionStatus::Running;

    stepSentTime = std::chrono::steady_clock::now();
    --remainingSteps;

    const auto offset = InchwiseOffset(*player, forward, right, refFrame);
    const auto manhattanLength = offset ? std::abs(offset->x) + std::abs(offset->y) : 0.f;
    if (manhattanLength < 1e-3f) return ActionStatus::Running;

    axisError += std::abs(offset->x) / manhattanLength;
    const auto stepAlongX = axisError >= 0.5f;
    if (stepAlongX) axisError -= 1.f;

    stepStart = player->pos;
    stepTarget = stepAlongX ? GW::GamePos{stepStart.x + (offset->x < 0 ? -1.f : 1.f), stepStart.y, stepStart.zplane}
                            : GW::GamePos{stepStart.x, stepStart.y + (offset->y < 0 ? -1.f : 1.f), stepStart.zplane};
    stepPending = true;

    GW::GameThread::Enqueue([target = stepTarget]() GWCA_SAFE_POINT { GW::Agents::Move(target); });
    return ActionStatus::Running;
}
void MoveInchwiseAction::drawSettings()
{
    ImGui::PushID(drawId());

    ImGui::Text("Move inchwise:");
    ImGui::SameLine();
    ImGui::PushItemWidth(90.f);
    ImGui::InputFloat("Forwards", &forward, 0.0f, 0.0f);
    ImGui::SameLine();
    ImGui::InputFloat("Right", &right, 0.0f, 0.0f);
    ImGui::SameLine();
    ImGui::Text("based on");
    ImGui::SameLine();
    drawEnumButton(refFrame, {.last = ReferenceFrame::Camera, .width = 180.f});
    ImGui::PopItemWidth();
    ImGui::SameLine();
    PluginGui::ShowHelp("Walks the distance in single 1-inch steps, each exactly north, east, south or west, mixed to follow the chosen direction. Each step follows the current camera (or character) direction. A distance of 1 takes the cardinal direction closest to it. A blocked step still counts towards the distance.");

    ImGui::PopID();
}

/// ------------- CastAction -------------
CastAction::CastAction(InputStream& stream)
{
    stream >> id;
}
void CastAction::serialize(OutputStream& stream) const
{
    Action::serialize(stream);

    stream << id;
}
void CastAction::initialAction()
{
    Action::initialAction();

    startTime = std::chrono::steady_clock::now();
    hasBegunCasting = false;
    hasSkillReady = false;

    const auto skillbar = GW::SkillbarMgr::GetPlayerSkillbar();
    if (!skillbar) return;
    const auto skills = std::span<GW::SkillbarSkill>{skillbar->skills};
    const auto skillIt = std::ranges::find_if(skills, [&](const auto& s) { return s.skill_id == id && s.GetRecharge() == 0; });
    if (skillIt == skills.end()) {
        hasSkillReady = false;
        return;
    }
    hasSkillReady = true;

    const auto target = GW::Agents::GetTargetAsAgentLiving();
    GW::GameThread::Enqueue([slot = skillIt - skills.begin(), targetId = target ? target->agent_id : 0]() GWCA_SAFE_POINT -> void {
        GW::SkillbarMgr::UseSkill(slot, targetId);
    });
}
ActionStatus CastAction::isComplete() const
{
    if (!hasSkillReady || id == GW::Constants::SkillID::No_Skill) return ActionStatus::Error;

    const auto player = GW::Agents::GetControlledCharacter();
    if (!player) return ActionStatus::Error;

    const auto skillData = GW::SkillbarMgr::GetSkillConstantData(id);
    if (!skillData) return ActionStatus::Error;
    if (skillData->activation == 0.f) return ActionStatus::Complete;

    hasBegunCasting |= (static_cast<GW::Constants::SkillID>(player->skill) == id);

    const auto elapsedTime = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - startTime).count();
    if (elapsedTime > 2000 * (skillData->activation + skillData->aftercast)) return ActionStatus::Complete;

    return (hasBegunCasting && static_cast<GW::Constants::SkillID>(player->skill) != id) ? ActionStatus::Complete : ActionStatus::Running;
}
void CastAction::drawSettings()
{
    ImGui::PushID(drawId());

    ImGui::Text("Use skill");
    ImGui::SameLine();
    drawSkillIDSelector(id);

    ImGui::PopID();
}

/// ------------- CastBySlotAction -------------
CastBySlotAction::CastBySlotAction(InputStream& stream)
{
    stream >> slot;
}
void CastBySlotAction::serialize(OutputStream& stream) const
{
    Action::serialize(stream);

    stream << slot;
}
void CastBySlotAction::initialAction()
{
    Action::initialAction();
    hasBegunCasting = false;
    startTime = std::chrono::steady_clock::now();

    const auto bar = GW::SkillbarMgr::GetPlayerSkillbar();
    if (!bar || !bar->IsValid()) return;

    hasSkillReady = bar->skills[slot - 1].GetRecharge() == 0;
    id = bar->skills[slot - 1].skill_id;
    if (!hasSkillReady) return;

    const auto target = GW::Agents::GetTargetAsAgentLiving();
    GW::GameThread::Enqueue([skillSlot = slot - 1, targetId = target ? target->agent_id : 0]() GWCA_SAFE_POINT -> void {
        GW::SkillbarMgr::UseSkill(skillSlot, targetId);
    });
}
ActionStatus CastBySlotAction::isComplete() const
{
    if (!hasSkillReady || id == GW::Constants::SkillID::No_Skill) return ActionStatus::Error;

    const auto player = GW::Agents::GetControlledCharacter();
    if (!player) return ActionStatus::Error;

    const auto skillData = GW::SkillbarMgr::GetSkillConstantData(id);
    if (!skillData) return ActionStatus::Error;
    if (skillData->activation == 0.f) return ActionStatus::Complete;

    hasBegunCasting |= (static_cast<GW::Constants::SkillID>(player->skill) == id);

    const auto elapsedTime = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - startTime).count();
    if (elapsedTime > 2000 * (skillData->activation+skillData->aftercast)) return ActionStatus::Complete;

    return (hasBegunCasting && static_cast<GW::Constants::SkillID>(player->skill) != id) ? ActionStatus::Complete : ActionStatus::Running;
}
void CastBySlotAction::drawSettings()
{
    ImGui::PushID(drawId());

    ImGui::Text("Use skill");
    ImGui::PushItemWidth(40.f);
    ImGui::SameLine();
    ImGui::InputInt("Slot", reinterpret_cast<int*>(&slot), 0);
    if (slot < 1) slot = 1;
    if (slot > 8) slot = 8;
    ImGui::PopItemWidth();
    
    ImGui::PopID();
}

/// ------------- ChangeTargetAction -------------
ChangeTargetAction::ChangeTargetAction()
{
    // Adds an empty entry to save a click when creating a new condition
    characteristics.push_back(nullptr);
}
ChangeTargetAction::ChangeTargetAction(InputStream& stream)
{
    stream >> sorting >> preferNonHexed >> requireSameModelIdAsTarget >> rotateThroughTargets;

    while (stream) {
        std::string token;
        stream >> token;
        if (token == "X") {
            if (auto characteristic = readCharacteristic(stream))
                characteristics.push_back(std::move(characteristic));
            else
                break;
            stream.proceedPastSeparator(3);
        }
        else if (token == missingContentToken) {
            characteristics.push_back(nullptr);
            stream.proceedPastSeparator(3);
        }
        else {
            break;
        }
    }
}
void ChangeTargetAction::serialize(OutputStream& stream) const
{
    Action::serialize(stream);

    stream << sorting << preferNonHexed << requireSameModelIdAsTarget << rotateThroughTargets;

    for (const auto& c : characteristics) {
        if (c) c->serialize(stream);
        else stream << missingContentToken;

        stream.writeSeparator(3);
    }
}
void ChangeTargetAction::initialAction()
{
    Action::initialAction();

    const auto player = GW::Agents::GetControlledCharacter();
    const auto currentTarget = GW::Agents::GetTargetAsAgentLiving();
    const auto agents = GW::Agents::GetAgentArray();
    if (!player || !agents) return;

    if (rotateThroughTargets && recentlyTargetedEnemies.empty() && currentTarget)
    {
        recentlyTargetedEnemies.insert(currentTarget->agent_id);
    }

    const GW::AgentLiving* currentBestTarget = nullptr;

    const auto isNewBest = [&](const GW::AgentLiving* agent) 
    {
        if(!currentBestTarget)
            return true;
        if (preferNonHexed && !agent->GetIsHexed() && currentBestTarget->GetIsHexed()) 
            return true;
        if (preferNonHexed && agent->GetIsHexed() && !currentBestTarget->GetIsHexed()) 
            return false;

        if (rotateThroughTargets)
        {
            const auto currentBestIsStored = recentlyTargetedEnemies.contains(currentBestTarget->agent_id);
            const auto currentBestIsCurrentTarget = currentTarget && currentBestTarget->agent_id == currentTarget->agent_id;
            const auto agentIsStored = recentlyTargetedEnemies.contains(agent->agent_id);
            const auto agentIsCurrentTarget = currentTarget && agent->agent_id == currentTarget->agent_id;

            if (agentIsStored && !currentBestIsStored) return false;
            if (agentIsCurrentTarget && !currentBestIsCurrentTarget) return false;
            if (!agentIsStored && currentBestIsStored) return true;
            if (!agentIsCurrentTarget && currentBestIsCurrentTarget) return true;
        }

        switch (sorting) {
            case Sorting::ClosestToPlayer:
                return GW::GetSquareDistance(player->pos, agent->pos) < GW::GetSquareDistance(player->pos, currentBestTarget->pos);
            case Sorting::FurthestFromPlayer:
                return GW::GetSquareDistance(player->pos, agent->pos) > GW::GetSquareDistance(player->pos, currentBestTarget->pos);
            case Sorting::ClosestToTarget:
                return currentTarget
                    ? GW::GetSquareDistance(currentTarget->pos, agent->pos) < GW::GetSquareDistance(currentTarget->pos, currentBestTarget->pos) 
                    : GW::GetSquareDistance(player->pos, agent->pos) < GW::GetSquareDistance(player->pos, currentBestTarget->pos);
            case Sorting::FurthestFromTarget:
                return currentTarget 
                    ? GW::GetSquareDistance(currentTarget->pos, agent->pos) > GW::GetSquareDistance(currentTarget->pos, currentBestTarget->pos) 
                    : GW::GetSquareDistance(player->pos, agent->pos) < GW::GetSquareDistance(player->pos, currentBestTarget->pos);
            case Sorting::LowestHp:
                return agent->hp < currentBestTarget->hp;
            case Sorting::HighestHp:
                return agent->hp > currentBestTarget->hp;
            case Sorting::ModelID:
                return agent->player_number < currentBestTarget->player_number;
            default:
                return false;
        }
    };

    const auto testAgent = [&](const GW::Agent* agent) 
    {
        if (!agent || !agent->GetIsLivingType()) return;

        const auto living = agent->GetAsAgentLiving();
        if (currentTarget && requireSameModelIdAsTarget && living->player_number != currentTarget->player_number) return;
        if (!std::ranges::all_of(characteristics, [&living](const auto& c){ return !c || c->check(*living);} )) return;
        if (isNewBest(living)) currentBestTarget = living;
    };

    for (const auto* agent : *agents) 
    {
        testAgent(agent);
        if (currentBestTarget && sorting == Sorting::AgentId && !rotateThroughTargets) break;
    }

    if (!currentBestTarget) 
        return;

    if (rotateThroughTargets)
    {
        if (recentlyTargetedEnemies.contains(currentBestTarget->agent_id))
        {
            recentlyTargetedEnemies.clear();
        }
        recentlyTargetedEnemies.insert(currentBestTarget->agent_id);
    }

    GW::GameThread::Enqueue([id = currentBestTarget->agent_id]() GWCA_SAFE_POINT { GW::Agents::ChangeTarget(id); });
}
void ChangeTargetAction::drawSettings()
{
    ImGui::PushID(drawId());

    ImGui::Text("Select target with characteristics");

    int rowToDelete = -1;
    for (int i = 0; i < int(characteristics.size()); ++i) {
        ImGui::PushID(i);

        ImGui::Bullet();
        if (ImGui::Button("X")) {
            if (characteristics[i])
                characteristics[i] = nullptr;
            else
                rowToDelete = i;
        }

        ImGui::SameLine();
        if (characteristics[i])
            characteristics[i]->drawSettings();
        else
            characteristics[i] = drawCharacteristicSelector(120.f);

        ImGui::PopID();
    }
    if (rowToDelete != -1) characteristics.erase(characteristics.begin() + rowToDelete);

    ImGui::Bullet();
    if (ImGui::Button("+")) characteristics.push_back(nullptr);
    
    ImGui::Text("Sorting:");
    ImGui::SameLine();
    drawEnumButton(sorting, {.last = Sorting::ModelID, .id = 20, .width = 150.f});

    ImGui::SameLine();
    ImGui::Checkbox("Rotate", &rotateThroughTargets);

    ImGui::SameLine();
    ImGui::Checkbox("Require same model as target", &requireSameModelIdAsTarget);

    ImGui::SameLine();
    ImGui::Checkbox("Prefer non-hexed", &preferNonHexed);

    ImGui::PopID();
}

/// ------------- UseItemAction -------------
UseItemAction::UseItemAction(InputStream& stream)
{
    stream >> id;
}
void UseItemAction::serialize(OutputStream& stream) const
{
    Action::serialize(stream);

    stream << id;
}
void UseItemAction::initialAction()
{
    Action::initialAction();

    const auto item = FindMatchingItem(id);
    if (!item) return;

    GW::GameThread::Enqueue([itemId = item->item_id]() GWCA_SAFE_POINT -> void {
        if (const auto current = GW::Items::GetItemById(itemId)) GW::Items::UseItem(current);
    });
}
void UseItemAction::drawSettings()
{
    const auto item = FindMatchingItem(id);
    const auto itemName = item ? InstanceInfo::getInstance().getDecodedItemName(item->item_id) : "";

    ImGui::PushID(drawId());

    ImGui::Text("Use item:");
    ImGui::SameLine();
    ImGui::Text("%s", itemName.c_str());
    ImGui::PushItemWidth(90.f);
    ImGui::SameLine();
    GameIdInput::Draw("model ID", id);
    ImGui::PopItemWidth();

    ImGui::PopID();
}

/// ------------- EquipItemAction -------------
EquipItemAction::EquipItemAction(InputStream& stream)
{
    stream >> id >> modstruct >> hasModstruct;
}
void EquipItemAction::serialize(OutputStream& stream) const
{
    Action::serialize(stream);

    stream << id << modstruct << hasModstruct;
}
void EquipItemAction::initialAction()
{
    Action::initialAction();

    const auto item = FindMatchingItem(id, hasModstruct ? std::optional{modstruct} : std::nullopt);
    if (!item) return;

    GW::GameThread::Enqueue([itemId = item->item_id]() GWCA_SAFE_POINT { SafeEquip(GW::Items::GetItemById(itemId)); });
}
void EquipItemAction::drawSettings()
{
    const auto item = FindMatchingItem(id, hasModstruct ? std::optional{modstruct} : std::nullopt);
    const auto itemName = item ? InstanceInfo::getInstance().getDecodedItemName(item->item_id) : "";
    ImGui::PushID(drawId());

    ImGui::Text("Equip item:");
    ImGui::SameLine();
    ImGui::Text("%s", itemName.c_str());
    ImGui::PushItemWidth(90.f);
    ImGui::SameLine();
    GameIdInput::Draw("model ID", id);
    ImGui::PopItemWidth();
    ImGui::SameLine();
    if (hasModstruct)
    {
        ImGui::PushItemWidth(100.f);
        ImGui::Text("0x");
        ImGui::SameLine();
        ImGui::InputInt("Modstruct", &modstruct, 0, 0, ImGuiInputTextFlags_CharsHexadecimal);
        ImGui::SameLine();
        if (ImGui::Button("X"))
        {
            hasModstruct = false;
            modstruct = 0;
        }
        ImGui::PopItemWidth();
    }
    else 
    {
        if (ImGui::Button("Add modstruct")) 
        {
            hasModstruct = true;
        }
    }

    ImGui::PopID();
}

/// ------------- EquipItemBySlotAction -------------
EquipItemBySlotAction::EquipItemBySlotAction(InputStream& stream)
{
    stream >> bag >> slot;
}
void EquipItemBySlotAction::serialize(OutputStream& stream) const
{
    Action::serialize(stream);

    stream << bag << slot;    
}
void EquipItemBySlotAction::initialAction()
{
    Action::initialAction();

    const auto item = FindMatchingItem(bag, (uint8_t)slot);
    if (!item) return;

    GW::GameThread::Enqueue([itemId = item->item_id]() GWCA_SAFE_POINT {
        SafeEquip(GW::Items::GetItemById(itemId));
    });
}
void EquipItemBySlotAction::drawSettings()
{
    const auto item = FindMatchingItem(bag, (uint8_t)slot);
    const auto itemName = item ? InstanceInfo::getInstance().getDecodedItemName(item->item_id) : "";
    ImGui::PushID(drawId());

    ImGui::Text("Equip item by slot:");
    ImGui::SameLine();
    ImGui::Text("%s", itemName.c_str());
    ImGui::SameLine();
    drawEnumButton(bag, {.last = Bag::EquipmentPack, .width = 120.f});
    ImGui::SameLine();
    ImGui::PushItemWidth(80.f);
    ImGui::InputInt("Slot", &slot, 0);
    ImGui::PopItemWidth();

    ImGui::PopID();
}

/// ------------- UnequipItemAction -------------
UnequipItemAction::UnequipItemAction(InputStream& stream)
{
    stream >> slot;
}
void UnequipItemAction::serialize(OutputStream& stream) const
{
    Action::serialize(stream);

    stream << slot;
}
void UnequipItemAction::initialAction()
{
    Action::initialAction();

    const auto equippedItemsBag = GW::Items::GetBag(GW::Constants::Bag::Equipped_Items);
    if (!equippedItemsBag || equippedItemsBag->items.size() < (uint32_t)slot + 1) return;
    const auto equippedItem = equippedItemsBag->items[(uint32_t)slot];
    if (!equippedItem) return;

    const auto emptySlot = findEmptyItemSlot();
    if (!emptySlot) return;

    GW::GameThread::Enqueue([itemId = equippedItem->item_id, bag = emptySlot->first, itemSlot = emptySlot->second]() GWCA_SAFE_POINT {
        if (const auto current = GW::Items::GetItemById(itemId)) GW::Items::MoveItem(current, bag, itemSlot);
    });
}
void UnequipItemAction::drawSettings()
{
    ImGui::PushID(drawId());

    ImGui::Text("Unequip item in slot");
    ImGui::SameLine();
    drawEnumButton(slot, {.last = EquippedItemSlot::Hands, .width = 90.f});

    ImGui::PopID();
}

/// ------------- SendDialogAction -------------
SendDialogAction::SendDialogAction(InputStream& stream)
{
    stream >> id;
}
void SendDialogAction::serialize(OutputStream& stream) const
{
    Action::serialize(stream);

    stream << id;
}
void SendDialogAction::initialAction()
{
    Action::initialAction();

    GW::GameThread::Enqueue([id = this->id]() GWCA_SAFE_POINT -> void {
        GW::Agents::SendDialog(id);
    });
}
void SendDialogAction::drawSettings()
{
    ImGui::PushID(drawId());

    ImGui::Text("Send Dialog:");
    ImGui::PushItemWidth(90.f);
    ImGui::SameLine();
    GameIdInput::Draw("ID", id, GameIdInput::Format::Hex);
    ImGui::PopItemWidth();

    ImGui::PopID();
}

/// ------------- GoToTargetAction -------------
GoToTargetAction::GoToTargetAction(InputStream& stream) : GoToTargetAction()
{
    stream >> finishCondition;
}
void GoToTargetAction::serialize(OutputStream& stream) const
{
    Action::serialize(stream);

    stream << finishCondition;
}
void GoToTargetAction::initialAction()
{
    Action::initialAction();
    
    const auto target = GW::Agents::GetTargetAsAgentLiving();
    targetId = target ? target->agent_id : 0;
    if (!target || target->allegiance == GW::Constants::Allegiance::Enemy) return;

    dialogHasPoppedUp = false;
    ++goToTargetActionsRunning;
    
    GW::UI::RegisterUIMessageCallback(&goToTargetActionHook, GW::UI::UIMessage::kDialogBody, [this, id = target->agent_id](GW::HookStatus*, GW::UI::UIMessage, void* wparam, void*) {
        const auto packet = static_cast<GW::UI::DialogBodyInfo*>(wparam);
        if (packet->agent_id == id)
            dialogHasPoppedUp = true;
    });
    
    GW::GameThread::Enqueue([id = targetId]() GWCA_SAFE_POINT {
        if (const auto agent = GW::Agents::GetAgentByID(id)) GW::Agents::InteractAgent(agent);
    });
}
void GoToTargetAction::finalAction()
{
    Action::finalAction();
    --goToTargetActionsRunning;
    if (goToTargetActionsRunning < 1) 
    {
        GW::UI::RemoveUIMessageCallback(&goToTargetActionHook, GW::UI::UIMessage::kDialogBody);
    }
}
ActionStatus GoToTargetAction::isComplete() const
{
    switch (finishCondition)
    {
        case GoToTargetFinishCondition::StoppedMovingNextToTarget: 
        {
            const auto agent = GW::Agents::GetAgentByID(targetId);
            const auto target = agent ? agent->GetAsAgentLiving() : nullptr;
            if (!target || target->allegiance == GW::Constants::Allegiance::Enemy) return ActionStatus::Error;

            const auto player = GW::Agents::GetControlledCharacter();
            if (!player) return ActionStatus::Error;

            const auto distance = GW::GetDistance(player->pos, target->pos);
            const auto isMoving = player->GetIsMoving();

            constexpr auto dialogDistance = 101.f;
            return ((!isMoving && distance < dialogDistance) || distance > GW::Constants::Range::Compass) ? ActionStatus::Complete : ActionStatus::Running;
        }
        case GoToTargetFinishCondition::DialogOpen:
            return dialogHasPoppedUp ? ActionStatus::Complete : ActionStatus::Running;
        default:
            return ActionStatus::Complete;
    }
}
void GoToTargetAction::drawSettings()
{
    ImGui::PushID(drawId());

    ImGui::Text("Talk with NPC. Finish action");
    ImGui::SameLine();
    drawEnumButton(finishCondition, {.last = GoToTargetFinishCondition::DialogOpen, .width = 250.f});

    ImGui::PopID();
}

/// ------------- WaitAction -------------
WaitAction::WaitAction(InputStream& stream)
{
    stream >> waitTime;
}
void WaitAction::serialize(OutputStream& stream) const
{
    Action::serialize(stream);

    stream << waitTime;
}
void WaitAction::initialAction()
{
    Action::initialAction();

    startTime = std::chrono::steady_clock::now();
}
ActionStatus WaitAction::isComplete() const
{
    const auto now = std::chrono::steady_clock::now();
    const auto elapsedTime = std::chrono::duration_cast<std::chrono::milliseconds>(now - startTime).count();
    return (elapsedTime > waitTime) ? ActionStatus::Complete : ActionStatus::Running;
}
void WaitAction::drawSettings()
{
    ImGui::PushID(drawId());

    ImGui::Text("Wait for:");
    ImGui::PushItemWidth(90.f);
    ImGui::SameLine();
    ImGui::InputInt("ms", &waitTime, 0);
    ImGui::PopItemWidth();

    ImGui::PopID();
}

/// ------------- SendChatAction -------------
SendChatAction::SendChatAction(InputStream& stream)
{
    stream >> channel;
    message = readStringWithSpaces(stream);
}
void SendChatAction::serialize(OutputStream& stream) const
{
    Action::serialize(stream);

    stream << channel;
    writeStringWithSpaces(stream, message);
}
namespace {
    std::string evaluateVariables(std::string_view string) 
    {
        const auto variables = ScriptVariableManager::getInstance().list();

        auto result = std::string{string};

        for (const auto& [name, value] : variables) {
            while (true) 
            {
                const auto index = result.find("$" + name);
                if (index == std::string::npos) break;
                result.replace(index, name.size() + 1, std::to_string(value.value));
            }
        }

        return result;
    }
}
void SendChatAction::initialAction()
{
    Action::initialAction();

    if (channel == Channel::Log) 
    {
        logMessage(message);
        return;
    }

    const auto channelId = [&]() -> char {
        switch (channel) {
            case Channel::All:
                return '!';
            case Channel::Guild:
                return '@';
            case Channel::Team:
                return '#';
            case Channel::Trade:
                return '$';
            case Channel::Alliance:
                return '%';
            case Channel::Whisper:
                return '"';
            case Channel::Emote:
                return '/';
            default:
                return '#';
        }
    }();

    GW::GameThread::Enqueue([channelId, message = evaluateVariables(this->message)]() GWCA_SAFE_POINT { GW::Chat::SendChat(channelId, message.c_str()); });
}

void SendChatAction::drawSettings()
{
    ImGui::PushID(drawId());

    ImGui::Text("Send Chat Message:");
    ImGui::SameLine();
    drawEnumButton(channel, {.last = Channel::Log});
    ImGui::PushItemWidth(300.f);
    ImGui::SameLine();
    ImGui::InputText("", &message);
    ImGui::PopItemWidth();
    PluginGui::ShowHelp("$VARIABLENAME will get replaced with the current value of a variable.");

    ImGui::PopID();
}

ActionBehaviourFlags SendChatAction::behaviour() const
{
    if (channel == Channel::All || channel == Channel::Trade)
    {
        return ActionBehaviourFlag::ImmediateFinish;
    }
    return ActionBehaviourFlag::ImmediateFinish | ActionBehaviourFlag::CanBeRunInOutpost;
}

/// ------------- CancelAction -------------
void CancelAction::initialAction()
{
    Action::initialAction();
    GW::GameThread::Enqueue([]() GWCA_SAFE_POINT { GW::UI::Keypress(GW::UI::ControlAction_CancelAction); });
}

void CancelAction::drawSettings()
{
    ImGui::PushID(drawId());

    ImGui::Text("Cancel Action");

    ImGui::PopID();
}

/// ------------- DropBuffAction -------------
DropBuffAction::DropBuffAction(InputStream& stream)
{
    stream >> id;
}
void DropBuffAction::serialize(OutputStream& stream) const
{
    Action::serialize(stream);

    stream << id;
}
void DropBuffAction::initialAction()
{
    Action::initialAction();

    const auto buff = GW::Effects::GetPlayerBuffBySkillId(id);
    if (!buff) return;

    GW::GameThread::Enqueue([buffId = buff->buff_id]() GWCA_SAFE_POINT -> void {
        GW::Effects::DropBuff(buffId);
    });
}
void DropBuffAction::drawSettings()
{
    ImGui::PushID(drawId());

    ImGui::Text("Drop buff");
    ImGui::PushItemWidth(90.f);
    ImGui::SameLine();
    drawSkillIDSelector(id);
    ImGui::PopItemWidth();

    ImGui::PopID();
}

/// ------------- ConditionedAction -------------
ConditionedAction::ConditionedAction(InputStream& stream)
{
    std::string read;
    const auto readCond = [&](auto& condition) 
    {
        stream >> read;
        if (read == missingContentToken)
            condition = nullptr;
        else if (read == "C")
            condition = readCondition(stream);
        else
            throw std::runtime_error("Invalid string");

        stream.proceedPastSeparator(2);
    };
    const auto readActionSequence = [&](auto& sequence) {
        size_t size;
        stream >> size;
        for (size_t i = 0; i < size; ++i) {
            if (stream.isAtSeparator() || !(stream >> read)) continue;

            if (read == missingContentToken)
                sequence.push_back(nullptr);
            else if (read == "A")
                sequence.push_back(readAction(stream));
            else
                throw std::runtime_error("Invalid string");

            stream.proceedPastSeparator(2);
        }
    };
    
    try 
    {
        readCond(cond);
        readActionSequence(actionsIf);
        readActionSequence(actionsElse);

        size_t actionsElseIfSize;
        stream >> actionsElseIfSize;

        for (size_t i = 0; i < actionsElseIfSize; ++i) {
            actionsElseIf.push_back({});
            readCond(actionsElseIf.back().first);
            readActionSequence(actionsElseIf.back().second);
        }
    }
    catch(...)
    {
    }
}
void ConditionedAction::serialize(OutputStream& stream) const
{
    Action::serialize(stream);

    const auto writeCondition = [&](const auto& condition) 
    {
        if (condition)
            condition->serialize(stream);
        else
            stream << missingContentToken;
        stream.writeSeparator(2);
    };
    const auto writeActionSequence = [&](const auto& sequence) 
    {
        stream << sequence.size();
        for (const auto& action : sequence) 
        {
            if (action)
                action->serialize(stream);
            else
                stream << missingContentToken;
            stream.writeSeparator(2);
        }
    };

    writeCondition(cond);
    writeActionSequence(actionsIf);
    writeActionSequence(actionsElse);

    stream << actionsElseIf.size();
    for (const auto& [condEI, actionsEI] : actionsElseIf) 
    {
        writeCondition(condEI);
        writeActionSequence(actionsEI);
    }
}
void ConditionedAction::initialAction()
{
    Action::initialAction();

    currentlyExecutedActions = {};

    bool foundActions = false;
    if (cond && cond->check())
    {
        foundActions = true;
        currentlyExecutedActions = actionsIf;
    }
    else
    {
        for (const auto& [condEI, actionsEI] : actionsElseIf)
        {
            if (condEI && condEI->check()) 
            {
                foundActions = true;
                currentlyExecutedActions = actionsEI;
                break;
            }
        }
    }
    if (!foundActions)
    {
        currentlyExecutedActions = actionsElse;
    }

    while (!currentlyExecutedActions.empty())
    {
        auto& front = currentlyExecutedActions.front();
        if (!front) 
            currentlyExecutedActions.erase(currentlyExecutedActions.begin(), currentlyExecutedActions.begin() + 1);
        else if (front->behaviour().test(ActionBehaviourFlag::ImmediateFinish))
        {
            front->initialAction();
            front->finalAction();
            currentlyExecutedActions.erase(currentlyExecutedActions.begin(), currentlyExecutedActions.begin() + 1);
        }
        else 
        {
            front->initialAction();
            break;
        }
    }
}
ActionStatus ConditionedAction::isComplete() const
{
    if (currentlyExecutedActions.empty()) return ActionStatus::Complete;
    const auto first = currentlyExecutedActions.front();

    const auto finishFirstAction = [&]() GWCA_GAME_THREAD
    {
        currentlyExecutedActions.erase(currentlyExecutedActions.begin());

        if (!currentlyExecutedActions.empty()) 
        {
            if (const auto second = currentlyExecutedActions.front()) second->initialAction();
        }
        return currentlyExecutedActions.empty() ? ActionStatus::Complete : ActionStatus::Running;
    };

    if (first)
    {
        const auto status = first->isComplete();
        switch (status)
        {
            case ActionStatus::Running:
                return ActionStatus::Running;
            case ActionStatus::Complete:
                return finishFirstAction();
            default:
                currentlyExecutedActions.clear();
                return ActionStatus::Error;
        }
    }
    else
    {
        return finishFirstAction();
    }
}
void ConditionedAction::drawSettings() 
{
    const auto drawActionsSelector = [](auto& actions) 
    {
        ImGui::Indent(indent);

        std::optional<int> rowToDelete;
        std::optional<std::pair<int, int>> rowsToSwap;

        for (int i = 0; i < int(actions.size()); ++i) 
        {
            ImGui::PushID(i);

            ImGui::Bullet();
            if (ImGui::Button("X", ImVec2(20, 0))) 
            {
                if (actions[i])
                    actions[i] = nullptr;
                else
                    rowToDelete = i;
            }
            ImGui::SameLine();
            if (ImGui::Button("^", ImVec2(20, 0)) && i > 0) 
                rowsToSwap = {i - 1, i};
            ImGui::SameLine();
            if (ImGui::Button("v", ImVec2(20, 0)) && i + 1 < int(actions.size())) rowsToSwap = {i, i + 1};

            ImGui::SameLine();
            if (actions[i])
                actions[i]->drawSettings();
            else
                actions[i] = drawActionSelector(100.f);

            ImGui::PopID();
        }
        if (rowToDelete) actions.erase(actions.begin() + *rowToDelete);
        if (rowsToSwap) std::swap(*(actions.begin() + rowsToSwap->first), *(actions.begin() + rowsToSwap->second));

        ImGui::Bullet();
        if (ImGui::Button("Add row")) 
        {
            actions.push_back(nullptr);
        }

        ImGui::Unindent(indent);
    };

    ImGui::PushID(drawId());

    ImGui::PushID(0);
    if (cond) 
    {
        if (ImGui::Button("Remove")) 
            cond = nullptr;
        else 
        {
            ImGui::SameLine();
            cond->drawSettings();
        }
    }
    else    
        cond = drawConditionSelector(120.f);
    drawActionsSelector(actionsIf);
    ImGui::PopID();

    ImGui::Indent(indent);

    int elseIfIndex = 0;
    std::optional<int> elseIfToDelete;
    std::optional<std::pair<int, int>> elseIfToSwap;

    for (auto& [condEI, actionsEI] : actionsElseIf) {
        ImGui::PushID(1 + elseIfIndex);
        if (ImGui::Button("X", ImVec2(20, 0))) elseIfToDelete = elseIfIndex;
        ImGui::SameLine();
        if (ImGui::Button("^", ImVec2(20, 0)) && elseIfIndex > 0) elseIfToSwap = {elseIfIndex - 1, elseIfIndex};
        ImGui::SameLine();
        if (ImGui::Button("v", ImVec2(20, 0)) && elseIfIndex + 1 < int(actionsElseIf.size())) elseIfToSwap = {elseIfIndex, elseIfIndex + 1};
        ImGui::SameLine();
        if (condEI) 
        {
            if (ImGui::Button("Remove")) 
                condEI = nullptr;
            else 
            {
                ImGui::SameLine();
                ImGui::Text("Else");
                ImGui::SameLine();
                condEI->drawSettings();
            }
        }
        else 
        {
            ImGui::Text("Else If");
            ImGui::SameLine();
            condEI = drawConditionSelector(120.f);
        }
        
        drawActionsSelector(actionsEI);
        ImGui::PopID();

        ++elseIfIndex;
    }
    if (elseIfToDelete) actionsElseIf.erase(actionsElseIf.begin() + elseIfToDelete.value());
    if (elseIfToSwap) std::swap(*(actionsElseIf.begin() + elseIfToSwap->first), *(actionsElseIf.begin() + elseIfToSwap->second));
    
    if (!actionsElse.empty())
    {
        ImGui::PushID(1 + actionsElseIf.size());
        if (ImGui::Button("X")) actionsElse.clear();
        ImGui::SameLine();
        ImGui::Text("Else");

        drawActionsSelector(actionsElse);
        ImGui::PopID();
    }

    if (ImGui::Button("Add else if"))
        actionsElseIf.push_back({nullptr, {}});
    
    if (actionsElse.empty())
    {
        ImGui::SameLine();
        if (ImGui::Button("Add else"))
            actionsElse.push_back(nullptr);
    }
    
    ImGui::Unindent(indent);

    ImGui::PopID();
}
ActionBehaviourFlags ConditionedAction::behaviour() const
{
    ActionBehaviourFlags flags = ActionBehaviourFlag::All;
    for (const auto& action : actionsIf) 
    {
        if (action) flags &= action->behaviour();
    }
    for (const auto& action : actionsElse) 
    {
        if (action) flags &= action->behaviour();
    }
    return flags;
}

/// ------------- RepopMinipetAction -------------
RepopMinipetAction::RepopMinipetAction(InputStream& stream)
{
    stream >> itemModelId >> agentModelId;
}
void RepopMinipetAction::serialize(OutputStream& stream) const
{
    Action::serialize(stream);

    stream << itemModelId << agentModelId;
}
void RepopMinipetAction::initialAction()
{
    Action::initialAction();

    agentHasSpawned = false;
    hasUsedItem = false;

    GW::StoC::RegisterPostPacketCallback<GW::Packet::StoC::AgentAdd>(&hook,
        [&](GW::HookStatus*, const GW::Packet::StoC::AgentAdd* packet) {
            const auto agent = GW::Agents::GetAgentByID(packet->agent_id);
            if (!agent || !agent->GetIsLivingType()) return;
            if (agent->GetAsAgentLiving()->player_number == agentModelId) agentHasSpawned = true;
        });
}
void RepopMinipetAction::finalAction()
{
    Action::finalAction();
    GW::StoC::RemoveCallback<GW::Packet::StoC::AgentAdd>(&hook);
}

ActionStatus RepopMinipetAction::isComplete() const
{
    if (!hasUsedItem) {
        const auto& instanceInfo = InstanceInfo::getInstance();
        if (!instanceInfo.canPopAgent()) return ActionStatus::Running;

        const auto item = FindMatchingItem(itemModelId);
        if (!item) return ActionStatus::Error;
        const auto needsToUnpop = instanceInfo.hasMinipetPopped();
        GW::GameThread::Enqueue([needsToUnpop, itemId = item->item_id]() GWCA_SAFE_POINT -> void {
            const auto current = GW::Items::GetItemById(itemId);
            if (!current) return;
            if (needsToUnpop) GW::Items::UseItem(current);
            GW::Items::UseItem(current);
        });
        hasUsedItem = true;
    }

    return (hasUsedItem && agentHasSpawned) ? ActionStatus::Complete : ActionStatus::Running;
}

void RepopMinipetAction::drawSettings()
{
    const auto item = FindMatchingItem(itemModelId);
    const auto itemName = item ? InstanceInfo::getInstance().getDecodedItemName(item->item_id) : "";

    ImGui::PushID(drawId());

    ImGui::Text("(Unpop and) repop minipet as soon as its available:");
    ImGui::PushItemWidth(90.f);
    ImGui::SameLine();
    ImGui::Text("%s", itemName.c_str());
    ImGui::SameLine();
    GameIdInput::Draw("Item model ID", itemModelId);
    ImGui::SameLine();
    drawModelIDSelector(agentModelId, "Agent model ID");
    ImGui::PopItemWidth();

    ImGui::PopID();
}

typedef void(__cdecl* Ping_pt)(GW::CallTargetType callType, GW::AgentID id);
constexpr auto CallTargetHardMode = static_cast<GW::CallTargetType>(0x4);
Ping_pt PingFunction()
{
    static const auto function = reinterpret_cast<Ping_pt>(GamePatterns::FindPing());
    return function;
}

bool IsPingAvailable()
{
    return PingFunction() != nullptr;
}

GWCA_GAME_THREAD void SendPing(const GW::CallTargetType callType, const GW::AgentID id)
{
    if (const auto ping = PingFunction()) ping(callType, id);
}

/// ------------- PingHardModeAction -------------
void PingHardModeAction::initialAction()
{
    Action::initialAction();

    if (!GW::Effects::GetPlayerEffectBySkillId(GW::Constants::SkillID::Hard_mode)) return;

    const auto player = GW::Agents::GetControlledCharacter();
    if (!player) return;

    if (!IsPingAvailable()) {
        return;
    }

    GW::GameThread::Enqueue([pingId = player->agent_id]() GWCA_SAFE_POINT {
        SendPing(CallTargetHardMode, pingId);
    });
}
void PingHardModeAction::drawSettings()
{
    ImGui::PushID(drawId());

    ImGui::Text("Ping hard mode");

    ImGui::PopID();
}

/// ------------- PingTargetAction -------------
void PingTargetAction::initialAction()
{
    Action::initialAction();

    const auto currentTarget = GW::Agents::GetTargetAsAgentLiving();
    if (!currentTarget) return;

    if (!IsPingAvailable()) {
        return;
    }

    if (const auto currentInstanceId = InstanceInfo::getInstance().getInstanceId(); currentInstanceId != instanceId) {
        instanceId = currentInstanceId;
        pingedTargets.clear();
    }

    if (onlyOncePerInstance && pingedTargets.contains(currentTarget->agent_id)) return;
    pingedTargets.insert(currentTarget->agent_id);
    
    GW::GameThread::Enqueue([id = currentTarget->agent_id]() GWCA_SAFE_POINT 
    {
        SendPing(GW::CallTargetType::AttackingOrTargetting, id);
    });
}
void PingTargetAction::drawSettings()
{
    ImGui::PushID(drawId());

    ImGui::Text("Ping current target");
    ImGui::SameLine();
    ImGui::Checkbox("Ping same agent only once per instance", &onlyOncePerInstance);

    ImGui::PopID();
}

/// ------------- AutoAttackTargetAction -------------
void AutoAttackTargetAction::initialAction()
{
    Action::initialAction();

    const auto currentTarget = GW::Agents::GetTargetAsAgentLiving();
    if (!currentTarget || currentTarget->allegiance != GW::Constants::Allegiance::Enemy) return;
    
    GW::GameThread::Enqueue([id = currentTarget->agent_id]() GWCA_SAFE_POINT {
        if (const auto agent = GW::Agents::GetAgentByID(id)) GW::Agents::InteractAgent(agent);
    });
}
void AutoAttackTargetAction::drawSettings()
{
    ImGui::PushID(drawId());

    ImGui::Text("Auto-attack current target");

    ImGui::PopID();
}

/// ------------- ChangeWeaponSetAction -------------
ChangeWeaponSetAction::ChangeWeaponSetAction(InputStream& stream)
{
    stream >> id;
}
void ChangeWeaponSetAction::serialize(OutputStream& stream) const
{
    Action::serialize(stream);

    stream << id;
}
void ChangeWeaponSetAction::initialAction()
{
    Action::initialAction();

    GW::UI::Keypress((GW::UI::ControlAction)((uint32_t)GW::UI::ControlAction_ActivateWeaponSet1 + id - 1));
}

void ChangeWeaponSetAction::drawSettings()
{
    ImGui::PushID(drawId());

    ImGui::Text("Switch to weapon set:");
    ImGui::PushItemWidth(90.f);
    ImGui::SameLine();
    ImGui::InputInt("Slot", &id, 0);
    if (id < 1) id = 1;
    if (id > 4) id = 4;
    ImGui::PopItemWidth();

    ImGui::PopID();
}

/// ------------- StoreTargetAction -------------
StoreTargetAction::StoreTargetAction(InputStream& stream)
{
    stream >> id;
}
void StoreTargetAction::serialize(OutputStream& stream) const
{
    Action::serialize(stream);

    stream << id;
}
void StoreTargetAction::initialAction()
{
    Action::initialAction();
    InstanceInfo::getInstance().storeTarget(GW::Agents::GetTargetAsAgentLiving(), id);
}

void StoreTargetAction::drawSettings()
{
    ImGui::PushID(drawId());
    ImGui::PushItemWidth(100.f);

    ImGui::Text("Store current target as");
    ImGui::SameLine();
    ImGui::InputInt("ID", &id, 0);

    ImGui::PopItemWidth();
    ImGui::PopID();
}

/// ------------- RestoreTargetAction -------------
RestoreTargetAction::RestoreTargetAction(InputStream& stream)
{
    stream >> id;
}
void RestoreTargetAction::serialize(OutputStream& stream) const
{
    Action::serialize(stream);

    stream << id;
}
void RestoreTargetAction::initialAction()
{
    Action::initialAction();
    const auto agent = InstanceInfo::getInstance().retrieveTarget(id);
    if (!agent) return;

    GW::GameThread::Enqueue([id = agent->agent_id]() GWCA_SAFE_POINT { GW::Agents::ChangeTarget(id); });
}

void RestoreTargetAction::drawSettings()
{
    ImGui::PushID(drawId());
    ImGui::PushItemWidth(100.f);

    ImGui::Text("Restore target");
    ImGui::SameLine();
    ImGui::InputInt("ID", &id, 0);

    ImGui::PopItemWidth();
    ImGui::PopID();
}

/// ------------- StopScriptAction -------------
void StopScriptAction::drawSettings()
{
    ImGui::PushID(drawId());

    ImGui::Text("Stop script");

    ImGui::PopID();
}

/// ------------- EnterCriticalSectionAction -------------
void EnterCriticalSectionAction::drawSettings()
{
    ImGui::PushID(drawId());

    ImGui::Text("Disallow other scripts to start in parallel");

    ImGui::PopID();
}

/// ------------- LeaveCriticalSectionAction -------------
void LeaveCriticalSectionAction::drawSettings()
{
    ImGui::PushID(drawId());

    ImGui::Text("Allow other scripts to start in parallel");

    ImGui::PopID();
}

/// ------------- LogOutAction -------------
void LogOutAction::initialAction()
{
    Action::initialAction();

    auto packet = GW::UI::UIPacket::kLogout{.unknown = 0, .character_select = 0};
    SendUIMessage(GW::UI::UIMessage::kLogout, &packet);
}

void LogOutAction::drawSettings()
{
    ImGui::PushID(drawId());

    ImGui::Text("Log out");

    ImGui::PopID();
}

/// ------------- UseHeroSkillAction -------------
UseHeroSkillAction::UseHeroSkillAction(InputStream& stream)
{
    stream >> hero >> skill;
}
void UseHeroSkillAction::serialize(OutputStream& stream) const
{
    Action::serialize(stream);

    stream << hero << skill;
}
void UseHeroSkillAction::initialAction()
{
    Action::initialAction();

    const auto heroAndSkillSlot = getHeroWithSkill(skill, hero != GW::Constants::HeroID::NoHero ? std::optional{hero} : std::nullopt);
    if (!heroAndSkillSlot) return;
    const auto& [heroSlot, skillSlot] = heroAndSkillSlot.value();

    const auto controlKey = [&] {
        switch (heroSlot)
        {
            case 0:
                return GW::UI::ControlAction_Hero1Skill1 + skillSlot;
            case 1:
                return GW::UI::ControlAction_Hero2Skill1 + skillSlot;
            case 2:
                return GW::UI::ControlAction_Hero3Skill1 + skillSlot;
            case 3:
                return GW::UI::ControlAction_Hero4Skill1 + skillSlot;
            case 4:
                return GW::UI::ControlAction_Hero5Skill1 + skillSlot;
            case 5:
                return GW::UI::ControlAction_Hero6Skill1 + skillSlot;
            default:
                return GW::UI::ControlAction_Hero7Skill1 + skillSlot;
        }
    }();

    GW::GameThread::Enqueue([controlKey = static_cast<GW::UI::ControlAction>(controlKey)]() GWCA_SAFE_POINT { GW::UI::Keypress(controlKey); });
}

void UseHeroSkillAction::drawSettings()
{
    ImGui::PushID(drawId());

    ImGui::Text("Use skill");
    ImGui::SameLine();
    drawSkillIDSelector(skill);
    ImGui::SameLine();
    ImGui::Text("on hero");
    ImGui::SameLine();
    drawEnumButton(hero, {.last = GW::Constants::HeroID::GhostOfAlthea, .width = 130.f});

    ImGui::PopID();
}

/// ------------- ClearTargetAction -------------
void ClearTargetAction::initialAction()
{
    Action::initialAction();
    GW::GameThread::Enqueue([]() GWCA_SAFE_POINT {
        GW::UI::Keypress(GW::UI::ControlAction_ClearTarget);
    });
}

void ClearTargetAction::drawSettings()
{
    ImGui::PushID(drawId());

    ImGui::Text("Clear Target");

    ImGui::PopID();
}

/// ------------- WaitUntilAction -------------
WaitUntilAction::WaitUntilAction(InputStream& stream)
{
    std::string read;
    stream >> read;
    if (read == missingContentToken)
        condition = nullptr;
    else if (read == "C")
        condition = readCondition(stream);
}
void WaitUntilAction::serialize(OutputStream& stream) const
{
    Action::serialize(stream);

    if (condition)
        condition->serialize(stream);
    else
        stream << missingContentToken;
}

void WaitUntilAction::drawSettings()
{
    ImGui::PushID(drawId());

    ImGui::Text("Wait until is fulfilled: ");
    ImGui::SameLine();
    if (condition)
        condition->drawSettings();
    else
        condition = drawConditionSelector(120.f);

    ImGui::PopID();
}
ActionStatus WaitUntilAction::isComplete() const 
{
    if (!condition || condition->check()) 
        return ActionStatus::Complete;
    return ActionStatus::Running;
}

/// ------------- GWKeyAction -------------
GWKeyAction::GWKeyAction(InputStream& stream)
{
    stream >> action;
}
void GWKeyAction::serialize(OutputStream& stream) const
{
    Action::serialize(stream);

    stream << action;
}
void GWKeyAction::initialAction()
{
    Action::initialAction();
    GW::GameThread::Enqueue([action = this->action]() GWCA_SAFE_POINT { GW::UI::Keypress(action); });
}

void GWKeyAction::drawSettings()
{
    ImGui::PushID(drawId());
    ImGui::Text("Guild Wars Key");
    ImGui::SameLine();
    drawEnumButton(action, {.first = GW::UI::ControlAction_Interact, .last = GW::UI::ControlAction_OpenHeroCommander7, .width = 400.f});
    ImGui::PopID();
}

/// ------------- SetVariableAction -------------
SetVariableAction::SetVariableAction(InputStream& stream)
{
    name = readStringWithSpaces(stream);
    stream >> value >> preserveThroughInstanceLoad;
}
void SetVariableAction::serialize(OutputStream& stream) const
{
    Action::serialize(stream);

    writeStringWithSpaces(stream, name);
    stream << value << preserveThroughInstanceLoad;
}
void SetVariableAction::initialAction()
{
    Action::initialAction();
    ScriptVariableManager::getInstance().set(name, {value, preserveThroughInstanceLoad});
}

void SetVariableAction::drawSettings()
{
    ImGui::PushID(drawId());
    
    ImGui::PushItemWidth(200.f);
    ImGui::Text("Set variable");
    ImGui::SameLine();
    ImGui::InputText("Name", &name);

    ImGui::PopItemWidth();

    ImGui::SameLine();
    ImGui::PushItemWidth(100.f);
    ImGui::InputInt("Value", &value, 0);
    ImGui::PopItemWidth();

    ImGui::SameLine();
    ImGui::Checkbox("Preserve through instance load", &preserveThroughInstanceLoad);
    
    ImGui::PopID();
}

/// ------------- IncrementVariableAction -------------
IncrementVariableAction::IncrementVariableAction(InputStream& stream)
{
    name = readStringWithSpaces(stream);
}
void IncrementVariableAction::serialize(OutputStream& stream) const
{
    Action::serialize(stream);

    writeStringWithSpaces(stream, name);
}
void IncrementVariableAction::initialAction()
{
    Action::initialAction();

    auto& scriptManager = ScriptVariableManager::getInstance();
    if (auto value = scriptManager.get(name))
    {
        value->value += 1;
        scriptManager.set(name, *value);
    } 
}

void IncrementVariableAction::drawSettings()
{
    ImGui::PushID(drawId());

    ImGui::PushItemWidth(200.f);
    ImGui::Text("Increment variable");
    ImGui::SameLine();
    ImGui::InputText("Name", &name);

    ImGui::PopItemWidth();

    ImGui::PopID();
}

/// ------------- DecrementVariableAction -------------
DecrementVariableAction::DecrementVariableAction(InputStream& stream)
{
    name = readStringWithSpaces(stream);
}
void DecrementVariableAction::serialize(OutputStream& stream) const
{
    Action::serialize(stream);

    writeStringWithSpaces(stream, name);
}
void DecrementVariableAction::initialAction()
{
    Action::initialAction();

    auto& scriptManager = ScriptVariableManager::getInstance();
    if (auto value = scriptManager.get(name)) {
        value->value -= 1;
        scriptManager.set(name, *value);
    }
}

void DecrementVariableAction::drawSettings()
{
    ImGui::PushID(drawId());

    ImGui::PushItemWidth(200.f);
    ImGui::Text("Decrement variable");
    ImGui::SameLine();
    ImGui::InputText("Name", &name);

    ImGui::PopItemWidth();

    ImGui::PopID();
}

/// ------------- AbandonQuestAction -------------
AbandonQuestAction::AbandonQuestAction(InputStream& stream)
{
    name = readStringWithSpaces(stream);
}
void AbandonQuestAction::serialize(OutputStream& stream) const
{
    Action::serialize(stream);

    writeStringWithSpaces(stream, name);
}
void AbandonQuestAction::initialAction()
{
    Action::initialAction();

    const auto questLog = GW::QuestMgr::GetQuestLog();
    if (!questLog || name.empty()) return;

    if (const auto quest = QuestInfo::getInstance().getQuest(name))
    {
        if (const auto questEntry = GW::QuestMgr::GetQuest(quest->id))
            GW::QuestMgr::AbandonQuest(questEntry);
    }
}

void AbandonQuestAction::drawSettings()
{
    ImGui::PushID(drawId());

    ImGui::PushItemWidth(200.f);
    ImGui::Text("Abandon quest");
    ImGui::SameLine();
    ImGui::InputText("Name", &name);

    ImGui::PopItemWidth();

    ImGui::PopID();
}

/// ------------- MoveItemToSlotAction -------------
MoveItemToSlotAction::MoveItemToSlotAction(InputStream& stream)
{
    stream >> id >> modstruct >> hasModstruct >> bagId >> slot;
}
void MoveItemToSlotAction::serialize(OutputStream& stream) const
{
    Action::serialize(stream);

    stream << id << modstruct << hasModstruct << bagId << slot;
}
void MoveItemToSlotAction::initialAction()
{
    Action::initialAction();

    const auto item = FindMatchingItem(id, hasModstruct ? std::optional{modstruct} : std::nullopt);
    const auto bag = GW::Items::GetBag(toGwcaBag(bagId));

    if (!item || !bag || slot < 0) 
    {
        return;
    }
    if (item->bag->bag_id() == toGwcaBag(bagId) && item->slot == slot) 
    {
        return;
    }
    if (bag->bag_id() == GW::Constants::Bag::Equipment_Pack && !isEquippable(item->type)) 
    {
        return;
    }

    GW::GameThread::Enqueue([itemId = item->item_id, bagId = bag->bag_id(), slot = this->slot]() GWCA_SAFE_POINT {
        if (const auto current = GW::Items::GetItemById(itemId)) GW::Items::MoveItem(current, bagId, slot);
    });
    
}

void MoveItemToSlotAction::drawSettings()
{
    const auto item = FindMatchingItem(id, hasModstruct ? std::optional{modstruct} : std::nullopt);
    const auto itemName = item ? InstanceInfo::getInstance().getDecodedItemName(item->item_id) : "";
    ImGui::PushID(drawId());

    ImGui::Text("Move item to slot:");
    ImGui::SameLine();
    ImGui::Text("%s", itemName.c_str());
    ImGui::PushItemWidth(90.f);
    ImGui::SameLine();
    GameIdInput::Draw("model ID", id);
    ImGui::PopItemWidth();
    ImGui::SameLine();
    if (hasModstruct) {
        ImGui::PushItemWidth(100.f);
        ImGui::Text("0x");
        ImGui::SameLine();
        ImGui::InputInt("Modstruct", &modstruct, 0, 0, ImGuiInputTextFlags_CharsHexadecimal);
        ImGui::SameLine();
        if (ImGui::Button("X")) {
            hasModstruct = false;
            modstruct = 0;
        }
        ImGui::PopItemWidth();
    }
    else {
        if (ImGui::Button("Add modstruct")) {
            hasModstruct = true;
        }
    }
    ImGui::SameLine();
    drawEnumButton(bagId, {.last = Bag::EquipmentPack, .width = 120.f});
    ImGui::SameLine();
    ImGui::PushItemWidth(50.f);
    ImGui::InputInt("Slot", &slot, 0);
    ImGui::PopItemWidth();

    ImGui::PopID();
}

/// ------------- KeyboardMoveAction -------------
KeyboardMoveAction::KeyboardMoveAction()
{
    if (const auto player = GW::Agents::GetControlledCharacter()) 
    {
        targetPosition = player->pos;
    }
}
KeyboardMoveAction::KeyboardMoveAction(InputStream& stream)
{
    stream >> targetPosition.x >> targetPosition.y >> movementDirection;
}
void KeyboardMoveAction::serialize(OutputStream& stream) const
{
    Action::serialize(stream);

    stream << targetPosition.x << targetPosition.y << movementDirection;
}

typedef void(__cdecl* SideWalk_pt)(float* position, float* direction, float distance, int flag1, int flag2, uint32_t unknown);
SideWalk_pt SideWalkFunction()
{
    static const auto function = reinterpret_cast<SideWalk_pt>(GamePatterns::FindFunction(GamePatterns::SideWalk));
    return function;
}

bool IsKeyboardMoveAvailable()
{
    return SideWalkFunction() != nullptr;
}

GWCA_GAME_THREAD void SendSideWalk(float* position, float* direction, const float distance, const int forwardsFlag, const int sideWaysFlag, const uint32_t unknown)
{
    if (const auto sideWalk = SideWalkFunction()) sideWalk(position, direction, distance, forwardsFlag, sideWaysFlag, unknown);
}
void KeyboardMoveAction::initialAction()
{
    Action::initialAction();

    const auto player = GW::Agents::GetControlledCharacter();
    if (!player || GW::GetDistance(player->pos, targetPosition) < 5.f) return;

    if (!IsKeyboardMoveAvailable()) 
    {
        return;
    }
    startedWalking = false;

    GW::GameThread::Enqueue([playerPos = player->pos, direction = targetPosition - player->pos, movementDirection = movementDirection]() GWCA_SAFE_POINT mutable {
        auto normalizedDirection = GW::Normalize(direction);
        const int forwardsFlag = movementDirection == MovementDirection::Backwards ? -1 : 0;
        const int sideWaysFlag = movementDirection == MovementDirection::Right ? 1 : (movementDirection == MovementDirection::Left ? -1 : 0);
        SendSideWalk(reinterpret_cast<float*>(&playerPos), reinterpret_cast<float*>(&normalizedDirection), std::min(GW::GetNorm(direction), 1000.f), forwardsFlag, sideWaysFlag, 1);
    });
}

ActionStatus KeyboardMoveAction::isComplete() const
{
    const auto player = GW::Agents::GetControlledCharacter();
    if (!player) return ActionStatus::Complete;

    const auto isMoving = player->GetIsMoving();
    startedWalking |= isMoving;

    if (GW::GetDistance(player->pos, targetPosition) < 5.f || (!isMoving && startedWalking)) 
    {
        if (IsKeyboardMoveAvailable()) GW::GameThread::Enqueue([playerPos = player->pos, direction = targetPosition - player->pos, movementDirection = movementDirection]() GWCA_SAFE_POINT mutable {
            auto normalizedDirection = GW::Normalize(direction);
            const int forwardsFlag = movementDirection == MovementDirection::Backwards ? -1 : 0;
            const int sideWaysFlag = movementDirection == MovementDirection::Right ? 1 : (movementDirection == MovementDirection::Left ? -1 : 0);
            SendSideWalk(reinterpret_cast<float*>(&playerPos), reinterpret_cast<float*>(&normalizedDirection), std::min(GW::GetNorm(direction), 1000.f), forwardsFlag, sideWaysFlag, 1);
        });
        return ActionStatus::Complete;
    }
    return ActionStatus::Running;
}

void KeyboardMoveAction::drawSettings()
{
    ImGui::PushID(drawId());
    ImGui::PushItemWidth(90);

    ImGui::Text("Keyboard move");

    ImGui::SameLine();
    drawEnumButton(movementDirection, {.last = MovementDirection::Backwards, .width = 150.f});

    ImGui::SameLine();
    ImGui::Text("to");
    ImGui::SameLine();
    ImGui::InputFloat("x", &targetPosition.x, 0.0f, 0.0f);
    ImGui::SameLine();
    ImGui::InputFloat("y", &targetPosition.y, 0.0f, 0.0f);

    ImGui::SameLine();
    PluginGui::ShowHelp("Beta: No pathfinding, only walks in a straight line. Walks a maximum of 1000 inches.");

    ImGui::PopItemWidth();
    ImGui::PopID();
}

/// ------------- RandomAction -------------
RandomAction::RandomAction(InputStream& stream)
{
    std::string read;
    const auto readActionSequence = [&](auto& sequence) {
        size_t size;
        stream >> size;
        for (size_t i = 0; i < size; ++i) {
            if (stream.isAtSeparator() || !(stream >> read)) continue;

            if (read == missingContentToken)
                sequence.push_back(nullptr);
            else if (read == "A")
                sequence.push_back(readAction(stream));
            else
                throw std::runtime_error("Invalid string");

            stream.proceedPastSeparator(2);
        }
    };

    try {
        readActionSequence(actions);
    } catch (...) {}
}

void RandomAction::serialize(OutputStream& stream) const
{
    Action::serialize(stream);

    const auto writeActionSequence = [&](const auto& sequence) {
        stream << sequence.size();
        for (const auto& action : sequence) {
            if (action)
                action->serialize(stream);
            else
                stream << missingContentToken;
            stream.writeSeparator(2);
        }
    };

    writeActionSequence(actions);
}

void RandomAction::initialAction()
{
    Action::initialAction();
    if (actions.empty()) 
    {
        currentAction = nullptr;
        return;
    }

    currentAction = actions[rand() % actions.size()];
    if (currentAction) 
    {
        currentAction->initialAction();
    }
}

ActionStatus RandomAction::isComplete() const
{
    if (!currentAction) return ActionStatus::Complete;

    switch (const auto status = currentAction->isComplete()) 
    {
        case ActionStatus::Running:
            return ActionStatus::Running;
        default:
            currentAction = nullptr;
            return status;
    }
}
void RandomAction::drawSettings()
{
    const auto drawActionsSelector = [](auto& actions) {
        ImGui::Indent(indent);

        std::optional<int> rowToDelete;
        std::optional<std::pair<int, int>> rowsToSwap;

        for (int i = 0; i < int(actions.size()); ++i) {
            ImGui::PushID(i);

            ImGui::Bullet();
            if (ImGui::Button("X", ImVec2(20, 0))) {
                if (actions[i])
                    actions[i] = nullptr;
                else
                    rowToDelete = i;
            }
            ImGui::SameLine();
            if (ImGui::Button("^", ImVec2(20, 0)) && i > 0) rowsToSwap = {i - 1, i};
            ImGui::SameLine();
            if (ImGui::Button("v", ImVec2(20, 0)) && i + 1 < int(actions.size())) rowsToSwap = {i, i + 1};

            ImGui::SameLine();
            if (actions[i])
                actions[i]->drawSettings();
            else
                actions[i] = drawActionSelector(100.f);

            ImGui::PopID();
        }
        if (rowToDelete) actions.erase(actions.begin() + *rowToDelete);
        if (rowsToSwap) std::swap(*(actions.begin() + rowsToSwap->first), *(actions.begin() + rowsToSwap->second));

        ImGui::Bullet();
        if (ImGui::Button("Add row")) {
            actions.push_back(nullptr);
        }

        ImGui::Unindent(indent);
    };

    ImGui::Text("Do one of the foillowing at random:");
    ImGui::PushID(drawId());
    drawActionsSelector(actions);
    ImGui::PopID();
}

ActionBehaviourFlags RandomAction::behaviour() const
{
    ActionBehaviourFlags flags = ActionBehaviourFlag::All;
    for (const auto& action : actions) 
    {
        if (action) 
            flags &= action->behaviour();
    }
    return flags;
}

/// ------------- AddHeroAction -------------
AddHeroAction::AddHeroAction(InputStream& stream)
{
    stream >> heroId;
}

void AddHeroAction::serialize(OutputStream& stream) const
{
    Action::serialize(stream);

    stream << heroId;
}

void AddHeroAction::initialAction()
{
    Action::initialAction();

    if (GW::Map::GetInstanceType() != GW::Constants::InstanceType::Outpost) return;

    if (heroId != GW::Constants::HeroID::NoHero) 
    {
        GW::GameThread::Enqueue([heroId = this->heroId]() GWCA_SAFE_POINT { GW::PartyMgr::AddHero(heroId); });
    }
}

void AddHeroAction::drawSettings()
{
    ImGui::PushID(drawId());
    
    ImGui::Text("Add");
    ImGui::SameLine();
    drawEnumButton(heroId, {.last = GW::Constants::HeroID::GhostOfAlthea, .width = 130.f});
    ImGui::SameLine();
    ImGui::Text("to the party");

    ImGui::PopID();
}

/// ------------- KickHeroAction -------------
KickHeroAction::KickHeroAction(InputStream& stream)
{
    stream >> heroId;
}

void KickHeroAction::serialize(OutputStream& stream) const
{
    Action::serialize(stream);

    stream << heroId;
}

void KickHeroAction::initialAction()
{
    Action::initialAction();

    if (GW::Map::GetInstanceType() != GW::Constants::InstanceType::Outpost) return;

    if (heroId != GW::Constants::HeroID::NoHero) 
    {
        GW::GameThread::Enqueue([heroId = this->heroId]() GWCA_SAFE_POINT { GW::PartyMgr::KickHero(heroId); });
    }
    else 
    {
        GW::GameThread::Enqueue([heroId = this->heroId]() GWCA_SAFE_POINT { GW::PartyMgr::KickAllHeroes(); });
    }
}

void KickHeroAction::drawSettings()
{
    ImGui::PushID(drawId());

    ImGui::Text("Kick");
    ImGui::SameLine();
    drawEnumButton(heroId, {.last = GW::Constants::HeroID::GhostOfAlthea, .width = 130.f, .renamedEntries = {{GW::Constants::HeroID::NoHero, "All heroes"}}});
    ImGui::SameLine();
    ImGui::Text("from the party");

    ImGui::PopID();
}

/// ------------- LoadSkillbarAction -------------
LoadSkillbarAction::LoadSkillbarAction(InputStream& stream)
{
    stream >> heroId >> build;
}

void LoadSkillbarAction::serialize(OutputStream& stream) const
{
    Action::serialize(stream);

    stream << heroId << build;
}

void LoadSkillbarAction::initialAction()
{
    const auto getHeroIndex = [](GW::Constants::HeroID heroId) -> std::optional<size_t>
    {
        const auto partyInfo = GW::PartyMgr::GetPartyInfo();
        if (!partyInfo || !partyInfo->heroes.valid()) return std::nullopt;
        const auto player = GW::Agents::GetControlledCharacter();
        if (!player) return std::nullopt;
        
        const auto it = std::ranges::find_if(partyInfo->heroes, [&](const GW::HeroPartyMember& hero){return hero.owner_player_id == player->login_number && hero.hero_id == heroId;});
        return it != partyInfo->heroes.end() ? (it - partyInfo->heroes.begin() + 1) : std::optional<size_t>{};
    };

    Action::initialAction();

    if (build.empty() || GW::Map::GetInstanceType() != GW::Constants::InstanceType::Outpost) return;

    if (heroId == GW::Constants::HeroID::NoHero) 
    {
        GW::GameThread::Enqueue([heroId = this->heroId, build = this->build]() GWCA_SAFE_POINT {
            GW::SkillbarMgr::LoadSkillTemplate(build.c_str());
        });
    }
    else if (const auto heroIndex = getHeroIndex(heroId)) 
    {
        GW::GameThread::Enqueue([heroIndex, build = this->build]() GWCA_SAFE_POINT 
        {
            GW::SkillbarMgr::LoadSkillTemplate(GW::Agents::GetHeroAgentID(*heroIndex), build.c_str());
        });
    }
}

void LoadSkillbarAction::drawSettings() 
{
    ImGui::PushID(drawId());

    ImGui::Text("Load skillbar");
    ImGui::SameLine();
    ImGui::PushItemWidth(300.f);
    if (ImGui::InputText("", &build)) 
    {
        std::erase_if(build, [](char c){return std::isspace(c);});
    }
    ImGui::PopItemWidth();
    ImGui::SameLine();
    ImGui::Text("on");
    ImGui::SameLine();
    drawEnumButton(heroId, {.last = GW::Constants::HeroID::GhostOfAlthea, .width = 130.f, .renamedEntries = {{GW::Constants::HeroID::NoHero, "Player"}}});

    ImGui::PopID();
}

/// ------------- DropItemAction -------------
DropItemAction::DropItemAction(InputStream& stream)
{
    stream >> id;
}
void DropItemAction::serialize(OutputStream& stream) const
{
    Action::serialize(stream);

    stream << id;
}
void DropItemAction::initialAction()
{
    Action::initialAction();

    const auto item = FindMatchingItem(id);
    if (!item) return;

    GW::GameThread::Enqueue([itemId = item->item_id]() GWCA_SAFE_POINT -> void {
        if (const auto current = GW::Items::GetItemById(itemId)) GW::Items::DropItem(current, current->quantity);
    });
}
void DropItemAction::drawSettings()
{
    const auto item = FindMatchingItem(id);
    const auto itemName = item ? InstanceInfo::getInstance().getDecodedItemName(item->item_id) : "";

    ImGui::PushID(drawId());

    ImGui::Text("Drop item:");
    ImGui::SameLine();
    ImGui::Text("%s", itemName.c_str());
    ImGui::PushItemWidth(90.f);
    ImGui::SameLine();
    GameIdInput::Draw("model ID", id);
    ImGui::PopItemWidth();

    ImGui::PopID();
}

/// ------------- DestroyItemAction -------------
DestroyItemAction::DestroyItemAction(InputStream& stream)
{
    stream >> id;
}
void DestroyItemAction::serialize(OutputStream& stream) const
{
    Action::serialize(stream);

    stream << id;
}
void DestroyItemAction::initialAction()
{
    Action::initialAction();

    const auto item = FindMatchingItem(id);
    if (!item) return;

    GW::GameThread::Enqueue([itemId = item->item_id]() GWCA_SAFE_POINT -> void { GW::Items::DestroyItem(itemId); });
}
void DestroyItemAction::drawSettings()
{
    const auto item = FindMatchingItem(id);
    const auto itemName = item ? InstanceInfo::getInstance().getDecodedItemName(item->item_id) : "";

    ImGui::PushID(drawId());

    ImGui::Text("Destroy item:");
    ImGui::SameLine();
    ImGui::Text("%s", itemName.c_str());
    ImGui::PushItemWidth(90.f);
    ImGui::SameLine();
    GameIdInput::Draw("model ID", id);
    ImGui::PopItemWidth();

    ImGui::PopID();
}

/// ------------- OmegaJumpAction -------------
namespace {
    constexpr float omegaJumpLength = 312.f;
    constexpr float omegaSearchRange = 5000.f;
    constexpr float omegaTargetGap = 100.f;
    constexpr float omegaSeamSlack = 150.f;
    constexpr float omegaSeamSlackWhenTilting = 40.f;
    constexpr float defaultAimDistance = 1000.f;

    struct PathPoint {
        GW::GamePos pos;
        const GW::PathingTrapezoid* trapezoid;
    };

    bool isUnderPoint(const GW::PathingMap& plane, const GW::Vec2f& point)
    {
        return std::ranges::any_of(std::span{plane.trapezoids, plane.trapezoid_count}, [&point](const GW::PathingTrapezoid& trapezoid) {
            if (point.y > trapezoid.YT || point.y < trapezoid.YB) return false;
            const auto height = trapezoid.YT - trapezoid.YB;
            const auto fromBottom = height > 0.f ? (point.y - trapezoid.YB) / height : 0.f;
            return std::lerp(trapezoid.XBL, trapezoid.XTL, fromBottom) <= point.x && point.x <= std::lerp(trapezoid.XBR, trapezoid.XTR, fromBottom);
        });
    }

    bool planeUnder(const GW::PathingMapArray& planes, const GW::Vec2f& point, const uint32_t preferred, uint32_t* plane)
    {
        if (preferred < planes.size() && isUnderPoint(planes[preferred], point)) {
            *plane = preferred;
            return true;
        }
        for (uint32_t i = 0; i < planes.size(); ++i) {
            if (isUnderPoint(planes[i], point)) {
                *plane = i;
                return true;
            }
        }
        return false;
    }

    // The server adds 312 * unit(caster - target) in single precision; these four orderings all fit the measured landings.
    bool landsOnSeam(const GW::Vec2f& caster, const GW::Vec2f& target, const float seam, GW::Vec2f* destination)
    {
        const auto sx = _mm_set_ss(caster.x);
        const auto sy = _mm_set_ss(caster.y);
        const auto dx = _mm_sub_ss(sx, _mm_set_ss(target.x));
        const auto dy = _mm_sub_ss(sy, _mm_set_ss(target.y));
        const auto length = _mm_sqrt_ss(_mm_add_ss(_mm_mul_ss(dx, dx), _mm_mul_ss(dy, dy)));
        const auto jump = _mm_set_ss(omegaJumpLength);
        const auto inverse = _mm_div_ss(_mm_set_ss(1.f), length);
        const std::array ys{
            _mm_add_ss(sy, _mm_mul_ss(_mm_div_ss(dy, length), jump)),
            _mm_add_ss(sy, _mm_mul_ss(dy, _mm_div_ss(jump, length))),
            _mm_add_ss(sy, _mm_mul_ss(_mm_mul_ss(dy, inverse), jump)),
            _mm_add_ss(sy, _mm_mul_ss(dy, _mm_mul_ss(inverse, jump))),
        };
        if (!std::ranges::all_of(ys, [seam](const __m128 y) { return _mm_cvtss_f32(y) == seam; })) return false;
        *destination = {_mm_cvtss_f32(_mm_add_ss(sx, _mm_mul_ss(_mm_div_ss(dx, length), jump))), seam};
        return true;
    }

    GWCA_GAME_THREAD bool readyShadowStep(uint32_t* slot)
    {
        const auto skillbar = GW::SkillbarMgr::GetPlayerSkillbar();
        if (!skillbar) return false;
        const auto skills = std::span<GW::SkillbarSkill>{skillbar->skills};
        const auto ready = std::ranges::find_if(skills, [](const auto& s) {
            return (s.skill_id == GW::Constants::SkillID::Vipers_Defense || s.skill_id == GW::Constants::SkillID::Heart_of_Shadow) && s.GetRecharge() == 0;
        });
        if (ready == skills.end()) return false;
        *slot = static_cast<uint32_t>(ready - skills.begin());
        return true;
    }

    GWCA_GAME_THREAD std::vector<uint32_t> minipetsNear(const GW::GamePos& spot, const uint16_t modelId)
    {
        std::vector<uint32_t> ids;
        const auto agents = GW::Agents::GetAgentArray();
        if (!agents) return ids;
        for (const auto agent : *agents) {
            const auto living = agent ? agent->GetAsAgentLiving() : nullptr;
            if (living && living->allegiance == GW::Constants::Allegiance::Npc_Minipet && living->player_number == modelId && GW::GetDistance(living->pos, spot) < GW::Constants::Range::Nearby) {
                ids.push_back(living->agent_id);
            }
        }
        return ids;
    }

    GWCA_GAME_THREAD bool pathEnd(const GW::GamePos& from, const GW::GamePos& to, GW::GamePos* end)
    {
        using FindPath_pt = void(__cdecl*)(PathPoint* start, PathPoint* goal, float range, uint32_t maxCount, uint32_t* count, PathPoint* path);
        static const auto findPath = reinterpret_cast<FindPath_pt>(GamePatterns::FindPathFunction());
        if (!findPath) return false;
        PathPoint start{from, nullptr};
        PathPoint goal{to, nullptr};
        std::array<PathPoint, 64> path{};
        auto count = static_cast<uint32_t>(path.size());
        findPath(&start, &goal, omegaSearchRange, count, &count, path.data());
        if (count == 0 || count > path.size()) return false;
        *end = path[count - 1].pos;
        return true;
    }

    std::vector<float> seamsNear(const GW::PathingMapArray& planes, const GW::Vec2f& destination, const float slack, const uint32_t excludedPlane)
    {
        std::vector<float> seams;
        for (uint32_t i = 0; i < planes.size(); ++i) {
            if (i == excludedPlane) continue;
            for (const auto& trapezoid : std::span{planes[i].trapezoids, planes[i].trapezoid_count}) {
                if (std::min(trapezoid.XTL, trapezoid.XBL) > destination.x + 60.f || std::max(trapezoid.XTR, trapezoid.XBR) < destination.x - 60.f) continue;
                for (const auto y : {trapezoid.YT, trapezoid.YB}) {
                    if (std::abs(y - destination.y) <= slack) seams.push_back(y);
                }
            }
        }
        std::ranges::sort(seams);
        seams.erase(std::unique(seams.begin(), seams.end()), seams.end());
        std::ranges::sort(seams, {}, [&destination](const float y) { return std::abs(y - destination.y); });
        return seams;
    }

    // Before the minipet exists: a spot near `wanted` whose jump ends on a seam that gives the long jump, with room for the
    // minipet behind it. It is moved along the bearing, or sideways when the bearing is too flat to change the destination's y.
    GWCA_GAME_THREAD bool chooseCastSpot(const GW::Vec2f& wanted, const GW::Vec2f& bearing, const uint32_t currentPlane, GW::Vec2f* castSpot)
    {
        const auto planes = GW::Map::GetPathingMap();
        if (!planes) return false;
        const auto alongBearing = std::abs(bearing.y) >= 0.5f;
        const GW::Vec2f shiftDirection = alongBearing ? bearing : GW::Vec2f{-bearing.y, bearing.x};
        const GW::Vec2f wantedDestination{wanted.x + omegaJumpLength * bearing.x, wanted.y + omegaJumpLength * bearing.y};
        for (const auto seam : seamsNear(*planes, wantedDestination, omegaSeamSlack, std::numeric_limits<uint32_t>::max())) {
            const auto shift = (seam - wantedDestination.y) / shiftDirection.y;
            const GW::Vec2f spot{wanted.x + shift * shiftDirection.x, wanted.y + shift * shiftDirection.y};
            const GW::Vec2f minipetSpot{spot.x - omegaTargetGap * bearing.x, spot.y - omegaTargetGap * bearing.y};
            uint32_t plane = 0;
            uint32_t minipetPlane = 0;
            if (!planeUnder(*planes, spot, currentPlane, &plane) || !planeUnder(*planes, minipetSpot, plane, &minipetPlane)) continue;
            const GW::GamePos from{spot.x, spot.y, plane};
            GW::GamePos landing;
            if (pathEnd(from, {spot.x + omegaJumpLength * bearing.x, seam, plane}, &landing) && GW::GetDistance(from, landing) > omegaJumpLength + 40.f) {
                *castSpot = spot;
                return true;
            }
        }
        return false;
    }

    GWCA_GAME_THREAD bool planOmegaJump(const GW::Vec2f& nominalSpot, const GW::Vec2f& bearing, const GW::Vec2f& target, const uint32_t currentPlane, GW::GamePos* castSpot)
    {
        const auto planes = GW::Map::GetPathingMap();
        if (!planes) return false;
        const auto nominalGap = std::max(20.f, (nominalSpot.x - target.x) * bearing.x + (nominalSpot.y - target.y) * bearing.y);
        const GW::Vec2f nominalCast{target.x + nominalGap * bearing.x, target.y + nominalGap * bearing.y};
        uint32_t castPlane = 0;
        if (!planeUnder(*planes, nominalCast, currentPlane, &castPlane)) return false;
        const GW::Vec2f nominalDestination{nominalCast.x + omegaJumpLength * bearing.x, nominalCast.y + omegaJumpLength * bearing.y};

        const auto slack = std::abs(bearing.y) >= 0.5f ? omegaSeamSlack : omegaSeamSlackWhenTilting;
        const auto seams = seamsNear(*planes, nominalDestination, slack, castPlane);

        const auto shifted = [](float value, int ulps) {
            for (; ulps > 0; --ulps) value = std::nextafter(value, std::numeric_limits<float>::infinity());
            for (; ulps < 0; ++ulps) value = std::nextafter(value, -std::numeric_limits<float>::infinity());
            return value;
        };
        for (const auto seam : seams) {
            auto direction = bearing;
            auto gap = nominalGap;
            if (std::abs(bearing.y) >= 0.5f) {
                gap = (seam - target.y) / bearing.y - omegaJumpLength;
            }
            else {
                const auto sine = (seam - target.y) / (gap + omegaJumpLength);
                if (std::abs(sine) > 0.9f) continue;
                direction = {std::copysign(std::sqrt(1.f - sine * sine), bearing.x), sine};
            }
            if (gap < 20.f) continue;
            const GW::Vec2f cast{target.x + gap * direction.x, target.y + gap * direction.y};
            uint32_t plane = 0;
            if (!planeUnder(*planes, cast, castPlane, &plane) || plane != castPlane) continue;

            auto triedSeam = false;
            for (auto i = -100; i <= 100 && !triedSeam; ++i) {
                for (auto j = -40; j <= 40 && !triedSeam; ++j) {
                    const GW::Vec2f candidate{shifted(cast.x, i), shifted(cast.y, j)};
                    GW::Vec2f destination;
                    if (!landsOnSeam(candidate, target, seam, &destination)) continue;
                    triedSeam = true;
                    const GW::GamePos from{candidate.x, candidate.y, castPlane};
                    GW::GamePos landing;
                    if (pathEnd(from, {destination.x, destination.y, castPlane}, &landing) && GW::GetDistance(from, landing) > omegaJumpLength + 40.f) {
                        *castSpot = from;
                        return true;
                    }
                }
            }
        }
        return false;
    }
}

OmegaJumpAction::OmegaJumpAction()
{
    if (const auto player = GW::Agents::GetControlledCharacter()) {
        castSpot = {player->pos.x, player->pos.y};
        aimPoint = {castSpot.x + defaultAimDistance * player->rotation_cos, castSpot.y + defaultAimDistance * player->rotation_sin};
    }
}
OmegaJumpAction::OmegaJumpAction(InputStream& stream)
{
    stream >> castSpot.x >> castSpot.y >> aimPoint.x >> aimPoint.y >> minipetItemModelId >> minipetAgentModelId;
}
void OmegaJumpAction::serialize(OutputStream& stream) const
{
    Action::serialize(stream);

    stream << castSpot.x << castSpot.y << aimPoint.x << aimPoint.y << minipetItemModelId << minipetAgentModelId;
}
void OmegaJumpAction::initialAction()
{
    Action::initialAction();

    stage = Stage::WalkToTargetSpot;
    minipetId = 0;
    itemUses = 0;
    startTime = lastOffGoal = std::chrono::steady_clock::now();

    const auto player = GW::Agents::GetControlledCharacter();
    const auto planes = GW::Map::GetPathingMap();
    uint32_t plane = 0;
    uint32_t slot = 0;
    if (!player || !planes || GW::GetDistance(castSpot, aimPoint) < 1.f) {
        stage = Stage::Failed;
        return;
    }
    if (!readyShadowStep(&slot)) {
        PluginChat::Write(L"SST", L"Omega jump: neither Viper's Defense nor Heart of Shadow is ready");
        stage = Stage::Failed;
        return;
    }
    const auto bearing = GW::Normalize(aimPoint - castSpot);
    if (!chooseCastSpot(castSpot, bearing, player->pos.zplane, &plannedCastSpot)) {
        PluginChat::Write(L"SST", L"Omega jump: no spot near the cast position gives a long jump");
        stage = Stage::Failed;
        return;
    }
    const GW::Vec2f targetSpot{plannedCastSpot.x - omegaTargetGap * bearing.x, plannedCastSpot.y - omegaTargetGap * bearing.y};
    if (!planeUnder(*planes, targetSpot, player->pos.zplane, &plane)) {
        PluginChat::Write(L"SST", L"Omega jump: the spot for the minipet, 100 behind the cast spot, is not walkable");
        stage = Stage::Failed;
        return;
    }
    walkGoal = {targetSpot.x, targetSpot.y, plane};
    GW::GameThread::Enqueue([goal = walkGoal]() GWCA_SAFE_POINT { moveOnPlane(goal); });
}
ActionStatus OmegaJumpAction::isComplete() const
{
    const auto failed = [this](const std::wstring_view reason) {
        PluginChat::Write(L"SST", std::format(L"Omega jump: {}", reason));
        stage = Stage::Failed;
        return ActionStatus::Error;
    };
    const auto player = GW::Agents::GetControlledCharacter();
    if (stage == Stage::Failed || !player) return ActionStatus::Error;
    const auto now = std::chrono::steady_clock::now();
    if (now - startTime > std::chrono::seconds{4}) return failed(L"timed out");

    const auto useMinipetItem = [this, now](const int times) {
        const auto item = FindMatchingItem(minipetItemModelId);
        if (!item) return false;
        itemUses += times;
        lastItemUse = now;
        GW::GameThread::Enqueue([times, itemId = item->item_id]() GWCA_SAFE_POINT {
            const auto current = GW::Items::GetItemById(itemId);
            for (auto i = 0; current && i < times; ++i) GW::Items::UseItem(current);
        });
        return true;
    };

    if (stage == Stage::AwaitMinipet) {
        if (!minipetId) {
            const auto nearby = minipetsNear(player->pos, minipetAgentModelId);
            const auto fresh = std::ranges::find_if(nearby, [this](const uint32_t id) { return std::ranges::find(minipetsBeforePop, id) == minipetsBeforePop.end(); });
            if (fresh != nearby.end()) {
                minipetId = *fresh;
            }
            else if (itemUses < 3 && now - lastItemUse > std::chrono::milliseconds{1500} && !useMinipetItem(1)) {
                return failed(L"minipet item not found");
            }
        }
        const auto minipet = minipetId ? GW::Agents::GetAgentByID(minipetId) : nullptr;
        if (!minipet) return ActionStatus::Running;
        minipetSpot = {minipet->pos.x, minipet->pos.y};
        if (!planOmegaJump(plannedCastSpot, GW::Normalize(aimPoint - castSpot), minipetSpot, player->pos.zplane, &walkGoal)) return failed(L"no spot near the cast position gives a long jump");
        lastOffGoal = now;
        stage = Stage::WalkToCastSpot;
        GW::GameThread::Enqueue([goal = walkGoal]() GWCA_SAFE_POINT { moveOnPlane(goal); });
        return ActionStatus::Running;
    }

    if (player->pos.x != walkGoal.x || player->pos.y != walkGoal.y || player->GetIsMoving()) lastOffGoal = now;
    if (now - lastOffGoal < std::chrono::milliseconds{200}) return ActionStatus::Running;

    if (stage == Stage::WalkToTargetSpot) {
        minipetsBeforePop = minipetsNear(player->pos, minipetAgentModelId);
        if (!useMinipetItem(minipetsBeforePop.empty() ? 1 : 2)) return failed(L"minipet item not found");
        stage = Stage::AwaitMinipet;
        return ActionStatus::Running;
    }

    const auto minipet = GW::Agents::GetAgentByID(minipetId);
    if (!minipet || minipet->pos.x != minipetSpot.x || minipet->pos.y != minipetSpot.y) return failed(L"the minipet moved");
    uint32_t slot = 0;
    if (!readyShadowStep(&slot)) return failed(L"neither Viper's Defense nor Heart of Shadow is ready");
    GW::GameThread::Enqueue([slot, targetId = minipetId]() GWCA_SAFE_POINT {
        GW::Agents::ChangeTarget(targetId);
        GW::SkillbarMgr::UseSkill(slot, targetId);
    });
    return ActionStatus::Complete;
}
void OmegaJumpAction::drawSettings()
{
    ImGui::PushID(drawId());

    ImGui::Text("Omega jump from");
    ImGui::PushItemWidth(90);
    ImGui::SameLine();
    ImGui::InputFloat("x", &castSpot.x, 0.0f, 0.0f);
    ImGui::SameLine();
    ImGui::InputFloat("y", &castSpot.y, 0.0f, 0.0f);
    ImGui::SameLine();
    ImGui::Text("towards");
    ImGui::SameLine();
    ImGui::InputFloat("x##aim", &aimPoint.x, 0.0f, 0.0f);
    ImGui::SameLine();
    ImGui::InputFloat("y##aim", &aimPoint.y, 0.0f, 0.0f);
    ImGui::SameLine();
    GameIdInput::Draw("Minipet item model ID", minipetItemModelId);
    ImGui::SameLine();
    drawModelIDSelector(minipetAgentModelId, "Minipet agent model ID");
    ImGui::PopItemWidth();

    ImGui::PopID();
}
