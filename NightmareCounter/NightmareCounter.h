#pragma once

#include <ToolboxUIPlugin.h>
#include <SpeedrunPlugin.h>

#include <IconsFontAwesome5.h>

class NightmareCounter : public SpeedrunPlugin<ToolboxUIPlugin> {
public:
    NightmareCounter() = default;
    ~NightmareCounter() override = default;

    const char* Name() const override { return "Nightmare Counter"; }
    const char* Icon() const override { return ICON_FA_SKULL; }

    void Initialize(ImGuiContext* ctx, ImGuiAllocFns allocator_fns, HMODULE toolbox_dll) override;
    void SignalTerminate() override;
    bool CanTerminate() override;
    void Update(float) GWCA_SAFE_POINT override;
    void Draw(IDirect3DDevice9* device) override;
    bool WndProc(UINT message, WPARAM wparam, LPARAM lparam) override;

    void LoadSettings(const wchar_t* folder) override;
    void SaveSettings(const wchar_t* folder) override;

protected:
    const char* Version() const override { return "0.1.0"; }
    bool HasEmptySettings() const override;
    void DrawPluginSettings() override;
};
