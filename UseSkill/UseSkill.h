#pragma once

#include <ToolboxPlugin.h>
#include <SpeedrunPlugin.h>

#include <IconsFontAwesome5.h>

class UseSkillPlugin : public SpeedrunPlugin<ToolboxPlugin> {
public:
    UseSkillPlugin() = default;
    ~UseSkillPlugin() override = default;

    const char* Name() const override { return "UseSkill"; }
    const char* Icon() const override { return ICON_FA_REDO; }
    bool HasSettings() const override { return true; }

    void Initialize(ImGuiContext* ctx, ImGuiAllocFns allocator_fns, HMODULE toolbox_dll) override;
    void SignalTerminate() override;
    void Update(float) GWCA_SAFE_POINT override;

protected:
    const char* Version() const override { return "1.0.0"; }
    bool HasEmptySettings() const override { return true; }
    bool HasBackups() const override { return false; }
    void DrawPluginSettings() override;
};
