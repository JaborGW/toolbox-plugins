#pragma once

#include <ToolboxUIPlugin.h>
#include <SpeedrunPlugin.h>
#include <Hotkeys.h>

#include <IconsFontAwesome5.h>

#include <string>

class RouteRecorder : public SpeedrunPlugin<ToolboxUIPlugin> {
public:
    RouteRecorder() = default;
    ~RouteRecorder() override = default;

    const char* Name() const override { return "RouteRecorder"; }
    const char* Icon() const override { return ICON_FA_MAP_MARKED_ALT; }

    void Initialize(ImGuiContext* ctx, ImGuiAllocFns allocator_fns, HMODULE toolbox_dll) override;
    void SignalTerminate() override;
    bool CanTerminate() override;
    void Update(float) GWCA_SAFE_POINT override;
    void Draw(IDirect3DDevice9* device) override;
    bool WndProc(UINT message, WPARAM wparam, LPARAM lparam) override;

    void LoadSettings(const wchar_t* folder) override;
    void SaveSettings(const wchar_t* folder) override;

protected:
    const char* Version() const override { return "1.0.0"; }
    bool HasEmptySettings() const override;
    void DrawPluginSettings() override;
};
