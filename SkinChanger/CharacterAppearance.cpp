#include "CharacterAppearance.h"

#include <imgui.h>

#include <Constants/EncStrings.h>
#include <DecodedText.h>
#include <GamePatterns.h>
#include <GwcaContracts.h>
#include <PluginChat.h>

#include <GWCA/Context/CharContext.h>
#include <GWCA/GameEntities/Agent.h>
#include <GWCA/GameEntities/Player.h>
#include <GWCA/Managers/AgentMgr.h>
#include <GWCA/Managers/PlayerMgr.h>
#include <GWCA/Packets/StoC.h>
#include <GWCA/Utilities/Hook.h>
#include <GWCA/stdlib/GameThreadMgr.h>
#include <GWCA/stdlib/StoCMgr.h>

#include <algorithm>
#include <array>
#include <cwchar>
#include <format>
#include <mutex>
#include <optional>
#include <utility>

namespace {
#ifdef NDEBUG
    constexpr bool restricted = true;
#else
    constexpr bool restricted = false;
#endif

    struct Field {
        const char* name;
        uint32_t shift;
        uint32_t width;
        int count_table;
        bool centered;
        bool live;
    };

    constexpr std::array fields{
        Field{"Sex", 0, 1, -1, false, false},
        Field{"Height", 1, 4, -1, true, true},
        Field{"Skin color", 5, 5, 3, false, true},
        Field{"Hair color", 10, 5, 1, false, true},
        Field{"Face", 15, 5, 0, false, true},
        Field{"Profession", 20, 4, -1, false, false},
        Field{"Hairstyle", 24, 6, 2, false, true},
    };

    // Options per campaign, sex and profession (W R Mo N Me E A Rt P D), copied from Gw.exe 39167 (CharData.cpp).
    // Indices count through the campaigns in order, as the hairstylist does, so the valid range is their sum.
    constexpr uint8_t option_counts[4][3][2][10] = {
        {{{9, 11, 10, 11, 12, 11, 0, 0, 0, 0}, {16, 13, 11, 15, 13, 12, 0, 0, 0, 0}},
         {{7, 7, 7, 7, 7, 7, 7, 7, 0, 0}, {7, 7, 7, 7, 7, 8, 7, 7, 0, 0}},
         {{8, 8, 8, 8, 8, 8, 0, 0, 10, 8}, {8, 8, 8, 8, 8, 8, 0, 0, 9, 9}}},
        {{{8, 7, 5, 11, 8, 10, 0, 0, 0, 0}, {8, 7, 5, 11, 8, 10, 0, 0, 0, 0}},
         {{8, 8, 5, 11, 8, 10, 7, 7, 0, 0}, {8, 8, 5, 11, 8, 10, 7, 7, 0, 0}},
         {{16, 16, 16, 16, 16, 16, 0, 0, 16, 16}, {16, 16, 16, 16, 16, 16, 0, 0, 16, 16}}},
        {{{9, 10, 12, 9, 8, 9, 0, 0, 0, 0}, {10, 10, 10, 11, 10, 9, 0, 0, 0, 0}},
         {{9, 8, 8, 8, 8, 9, 8, 9, 0, 0}, {10, 10, 10, 10, 10, 10, 10, 10, 0, 0}},
         {{9, 9, 10, 10, 9, 9, 0, 0, 11, 12}, {9, 9, 8, 11, 9, 9, 0, 0, 13, 11}}},
        {{{8, 7, 7, 7, 6, 9, 0, 0, 0, 0}, {8, 7, 7, 7, 6, 9, 0, 0, 0, 0}},
         {{7, 7, 6, 6, 6, 6, 6, 7, 0, 0}, {7, 7, 6, 6, 6, 6, 6, 7, 0, 0}},
         {{8, 8, 8, 8, 8, 8, 0, 0, 8, 8}, {8, 8, 8, 8, 8, 8, 0, 0, 8, 8}}},
    };

    constexpr size_t sex_field = 0;
    constexpr size_t profession_field = 5;
    constexpr uint32_t first_profession = 1;
    constexpr uint32_t last_profession = 10;

    std::mutex state_mutex;
    std::map<std::string, CharacterAppearance::Overrides> overrides_by_character;
    std::optional<uint32_t> original_appearance;
    std::optional<uint32_t> requested_live;

    GW::HookEntry player_join_entry;

    using SetPlayerAppearance_pt = uint32_t(__fastcall*)(GW::PlayerEquipment* equipment, void* edx, uint32_t appearance, float* height);
    SetPlayerAppearance_pt set_player_appearance = nullptr;

    uint32_t Mask(const Field& field)
    {
        return (1u << field.width) - 1;
    }

    uint32_t Extract(const uint32_t appearance, const Field& field)
    {
        return (appearance >> field.shift) & Mask(field);
    }

    uint32_t Insert(const uint32_t appearance, const Field& field, const uint32_t value)
    {
        return (appearance & ~(Mask(field) << field.shift)) | ((value & Mask(field)) << field.shift);
    }

    // The client reads a centered field as signed, so flipping its top bit orders it from 0 = lowest.
    uint32_t DisplayFlip(const Field& field)
    {
        return field.centered ? 1u << (field.width - 1) : 0;
    }

    uint32_t FixedMask()
    {
        uint32_t mask = 0;
        for (const auto& field : fields) {
            if (!field.live) {
                mask |= Mask(field) << field.shift;
            }
        }
        return mask;
    }

    bool IsValidProfession(const uint32_t profession)
    {
        return profession >= first_profession && profession <= last_profession;
    }

    std::optional<uint32_t> ValidCount(const Field& field, const uint32_t appearance)
    {
        const auto profession = Extract(appearance, fields[profession_field]);
        if (field.count_table < 0 || !IsValidProfession(profession)) {
            return std::nullopt;
        }
        const auto sex = Extract(appearance, fields[sex_field]);
        uint32_t total = 0;
        for (const auto& campaign : option_counts[field.count_table]) {
            total += campaign[sex][profession - 1];
        }
        return total;
    }

    std::pair<int, int> AllowedRange(const Field& field, const uint32_t appearance)
    {
        if (!restricted) {
            return {0, static_cast<int>(Mask(field))};
        }
        if (&field == &fields[profession_field]) {
            return {first_profession, last_profession};
        }
        const auto count = ValidCount(field, appearance);
        return {0, static_cast<int>(count ? *count - 1 : Mask(field))};
    }

    uint32_t Apply(uint32_t appearance, const CharacterAppearance::Overrides& overrides)
    {
        for (const auto& field : fields) {
            if (const auto found = overrides.find(field.name); found != overrides.end()) {
                appearance = Insert(appearance, field, found->second);
            }
        }
        return appearance;
    }

    uint32_t Sanitize(uint32_t candidate, const uint32_t fallback)
    {
        if (!restricted) {
            return candidate;
        }
        const auto& profession = fields[profession_field];
        if (!IsValidProfession(Extract(candidate, profession))) {
            candidate = Insert(candidate, profession, Extract(fallback, profession));
        }
        for (const auto& field : fields) {
            const auto count = ValidCount(field, candidate);
            if (count && Extract(candidate, field) >= *count) {
                const auto previous = Extract(fallback, field);
                candidate = Insert(candidate, field, previous < *count ? previous : 0);
            }
        }
        return candidate;
    }

    std::string ProfessionName(const uint32_t profession)
    {
        if (profession < std::size(GW::EncStrings::Profession)) {
            if (const auto name = DecodedText::FromId(GW::EncStrings::Profession[profession]); !name.empty()) {
                return DecodedText::Utf8(name);
            }
        }
        return std::format("Profession {}", profession);
    }

    bool HasNamedValues(const Field& field)
    {
        return &field == &fields[sex_field] || &field == &fields[profession_field];
    }

    std::string ValueName(const Field& field, const uint32_t value)
    {
        if (&field == &fields[profession_field]) {
            return ProfessionName(value);
        }
        return value ? "Female" : "Male";
    }

    bool IsOwnName(const wchar_t* name)
    {
        const auto char_context = GW::GetCharContext();
        return char_context && name && std::wcsncmp(char_context->player_name, name, std::size(char_context->player_name)) == 0;
    }

    GW::Player* OwnPlayer()
    {
        const auto character = GW::Agents::GetControlledCharacter();
        return character ? GW::PlayerMgr::GetPlayerByID(character->player_number) : nullptr;
    }

    // The client refuses in place when sex or profession differ, so those keep what the character has now.
    void SetAppearanceNow(uint32_t appearance) GWCA_GAME_THREAD
    {
        const auto character = GW::Agents::GetControlledCharacter();
        const auto player = character ? GW::PlayerMgr::GetPlayerByID(character->player_number) : nullptr;
        const auto equipment = character && character->equip ? static_cast<GW::PlayerEquipment*>(*character->equip) : nullptr;
        if (!player || !equipment || !set_player_appearance) {
            return;
        }
        if (equipment->appearance != player->appearance_bitmap) {
            return;
        }
        appearance = (appearance & ~FixedMask()) | (player->appearance_bitmap & FixedMask());
        appearance = Sanitize(appearance, player->appearance_bitmap);
        if (appearance == player->appearance_bitmap) {
            return;
        }
        if (!set_player_appearance(equipment, nullptr, appearance, nullptr)) {
            PluginChat::Write(L"SkinChanger", std::format(L"The game refused appearance 0x{:08X}.", appearance));
            return;
        }
        player->appearance_bitmap = appearance;
    }

    void RequestLive(const uint32_t appearance)
    {
        GW::GameThread::Enqueue([appearance]() GWCA_SAFE_POINT {
            SetAppearanceNow(appearance);
        });
    }

    void CopyFromTarget(const uint32_t original, CharacterAppearance::Overrides& overrides)
    {
        const auto target = GW::Agents::GetTarget();
        const auto living = target ? target->GetAsAgentLiving() : nullptr;
        const auto player = living && living->IsPlayer() ? GW::PlayerMgr::GetPlayerByID(living->player_number) : nullptr;
        if (!player) {
            return;
        }
        const auto copied = Sanitize(player->appearance_bitmap, original);
        overrides.clear();
        for (const auto& field : fields) {
            if (Extract(copied, field) != Extract(original, field)) {
                overrides[field.name] = Extract(copied, field);
            }
        }
    }

    void DrawFields(const bool live, const uint32_t original, CharacterAppearance::Overrides& overrides)
    {
        for (size_t i = 0; i < fields.size(); i++) {
            const auto& field = fields[i];
            if (field.live != live) {
                continue;
            }
            const auto composed = Apply(original, overrides);
            const auto [low, high] = AllowedRange(field, composed);
            ImGui::PushID(static_cast<int>(i));
            const auto found = overrides.find(field.name);
            auto enabled = found != overrides.end();
            auto value = static_cast<int>((enabled ? found->second : Extract(original, field)) ^ DisplayFlip(field));
            if (enabled && (value < low || value > high)) {
                value = std::clamp(value, low, high);
                overrides[field.name] = static_cast<uint32_t>(value) ^ DisplayFlip(field);
            }
            if (ImGui::Checkbox("##override", &enabled)) {
                if (enabled) {
                    overrides[field.name] = Extract(original, field);
                }
                else {
                    overrides.erase(field.name);
                }
            }
            ImGui::SameLine();
            ImGui::BeginDisabled(!enabled);
            ImGui::SetNextItemWidth(110.f);
            const auto current = Extract(original, field) ^ DisplayFlip(field);
            if (HasNamedValues(field)) {
                if (ImGui::BeginCombo(field.name, ValueName(field, static_cast<uint32_t>(value)).c_str())) {
                    for (auto option = low; option <= high; option++) {
                        if (ImGui::Selectable(ValueName(field, static_cast<uint32_t>(option)).c_str(), option == value)) {
                            overrides[field.name] = static_cast<uint32_t>(option);
                        }
                    }
                    ImGui::EndCombo();
                }
                ImGui::EndDisabled();
                ImGui::SameLine();
                ImGui::TextDisabled("now %s", ValueName(field, current).c_str());
                if (&field == &fields[profession_field] && enabled && static_cast<uint32_t>(value) != current) {
                    ImGui::TextColored(ImVec4{1.f, 0.8f, 0.3f, 1.f}, "Armor is made for one profession: pieces not made for %s stay invisible.\nGive them a skin of that profession in the item changes above.", ProfessionName(static_cast<uint32_t>(value)).c_str());
                }
                ImGui::PopID();
                continue;
            }
            if (ImGui::InputInt(field.name, &value)) {
                overrides[field.name] = static_cast<uint32_t>(std::clamp(value, low, high)) ^ DisplayFlip(field);
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::TextDisabled("%d-%d, now %u", low, high, current);
#ifndef NDEBUG
            if (const auto count = ValidCount(field, composed)) {
                ImGui::SameLine();
                const auto in_range = Extract(composed, field) < *count;
                ImGui::TextColored(in_range ? ImVec4{0.4f, 0.9f, 0.4f, 1.f} : ImVec4{1.f, 0.4f, 0.4f, 1.f}, "valid 0-%u", *count - 1);
            }
#endif
            ImGui::PopID();
        }
    }
}

void CharacterAppearance::Initialize()
{
    set_player_appearance = reinterpret_cast<SetPlayerAppearance_pt>(GamePatterns::FindFunction(GamePatterns::SetPlayerAppearance));
    GW::StoC::RegisterPacketCallback<GW::Packet::StoC::PlayerJoinInstance>(&player_join_entry, [](GW::HookStatus*, GW::Packet::StoC::PlayerJoinInstance* packet) GWCA_GAME_THREAD {
        if (!IsOwnName(packet->player_name)) {
            return;
        }
        const auto id = CurrentCharacterId();
        std::lock_guard lock{state_mutex};
        original_appearance = packet->file_id1;
        requested_live = std::nullopt;
        if (const auto found = overrides_by_character.find(id); found != overrides_by_character.end()) {
            packet->file_id1 = Sanitize(Apply(packet->file_id1, found->second), packet->file_id1);
        }
    });
}

void CharacterAppearance::Terminate()
{
    GW::StoC::RemoveCallbacks(&player_join_entry);
}

bool CharacterAppearance::CanApplyImmediately()
{
    return set_player_appearance != nullptr;
}

std::string CharacterAppearance::CurrentCharacterId()
{
    const auto char_context = GW::GetCharContext();
    if (!char_context) {
        return {};
    }
    const auto& uuid = char_context->player_uuid;
    if (!(uuid[0] | uuid[1] | uuid[2] | uuid[3])) {
        return {};
    }
    return std::format("{:08X}-{:08X}-{:08X}-{:08X}", uuid[0], uuid[1], uuid[2], uuid[3]);
}

std::map<std::string, CharacterAppearance::Overrides> CharacterAppearance::GetAll()
{
    std::lock_guard lock{state_mutex};
    auto all = overrides_by_character;
    std::erase_if(all, [](const auto& entry) { return entry.second.empty(); });
    return all;
}

void CharacterAppearance::SetAll(std::map<std::string, Overrides> overrides)
{
    std::lock_guard lock{state_mutex};
    overrides_by_character = std::move(overrides);
    requested_live = std::nullopt;
}

void CharacterAppearance::Draw()
{
    const auto id = CurrentCharacterId();
    if (id.empty()) {
        return;
    }
    std::lock_guard lock{state_mutex};
    if (!original_appearance) {
        if (const auto player = OwnPlayer()) {
            original_appearance = player->appearance_bitmap;
        }
    }
    if (!original_appearance) {
        return;
    }
    const auto original = *original_appearance;
    auto& overrides = overrides_by_character[id];

    ImGui::TextUnformatted("Appearance, changes immediately:");
    ImGui::Indent();
    DrawFields(true, original, overrides);
    ImGui::Unindent();
    ImGui::TextUnformatted("Appearance, changes on next map load:");
    ImGui::Indent();
    DrawFields(false, original, overrides);
    ImGui::Unindent();
    if (ImGui::Button("Reset appearance")) {
        overrides.clear();
    }
    ImGui::SameLine();
    if (ImGui::Button("Copy appearance from target player")) {
        CopyFromTarget(original, overrides);
    }

    const auto composed = Apply(original, overrides);
#ifndef NDEBUG
    ImGui::TextDisabled("Character %s, appearance 0x%08X, with changes 0x%08X", id.c_str(), original, composed);
#endif
    if (!set_player_appearance) {
        ImGui::TextDisabled("This game client can't change the appearance immediately; changes apply on the next map load.");
        return;
    }
    auto safe_overrides = overrides;
    std::erase_if(safe_overrides, [composed](const auto& entry) {
        const auto field = std::ranges::find_if(fields, [&entry](const Field& candidate) { return entry.first == candidate.name; });
        const auto count = field != fields.end() ? ValidCount(*field, composed) : std::nullopt;
        return field != fields.end() && field->live && count && entry.second >= *count;
    });
    const auto safe = restricted ? composed : Apply(original, safe_overrides);
    if (safe != requested_live) {
        requested_live = safe;
        RequestLive(safe);
    }
    if (safe == composed) {
        return;
    }
    ImGui::TextColored(ImVec4{1.f, 0.4f, 0.4f, 1.f}, "Out-of-range values are not applied immediately; they may crash the game.");
    ImGui::SameLine();
    if (ImGui::Button("Apply anyway")) {
        RequestLive(composed);
    }
}
