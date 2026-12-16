#pragma once

#include <ToolboxPlugin.h>
#include <SpeedrunPlugin.h>

#include <IconsFontAwesome5.h>

class AntiStuck : public SpeedrunPlugin<ToolboxPlugin> {
public:
    AntiStuck() = default;
    ~AntiStuck() override = default;

    const char* Name() const override { return "Anti-Stuck"; }
    const char* Icon() const override { return ICON_FA_UNLINK; }
    bool HasSettings() const override { return true; }
    bool* GetVisiblePtr() override;

    void Initialize(ImGuiContext* ctx, ImGuiAllocFns allocator_fns, HMODULE toolbox_dll) override;
    void SignalTerminate() override;
    void Terminate() override;
    void Update(float) GWCA_SAFE_POINT override;
    void Draw(IDirect3DDevice9* device) override;
#ifndef NDEBUG
    bool WndProc(UINT message, WPARAM wparam, LPARAM lparam) override;
#endif

    void LoadSettings(const wchar_t* folder) override;
    void SaveSettings(const wchar_t* folder) override;

protected:
    const char* Version() const override { return "1.0.0"; }
    bool HasEmptySettings() const override;
    const wchar_t* CommandAlias() const override { return L"antistuck"; }
    void DrawPluginSettings() override;
    std::vector<std::wstring> UnavailableFeatures() const override;
};
