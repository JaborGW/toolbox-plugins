#pragma once

#include <ToolboxUIPlugin.h>
#include <SpeedrunPlugin.h>

#include <IconsFontAwesome5.h>

class StuckRecorder : public SpeedrunPlugin<ToolboxUIPlugin> {
public:
    StuckRecorder() = default;
    ~StuckRecorder() override = default;

    const char* Name() const override { return "StuckRecorder"; }
    const char* Icon() const override { return ICON_FA_VIDEO; }

    void Initialize(ImGuiContext* ctx, ImGuiAllocFns allocator_fns, HMODULE toolbox_dll) override;
    void SignalTerminate() override;
    void Terminate() override;
    void Update(float) override;
    void Draw(IDirect3DDevice9* device) override;
    bool WndProc(UINT message, WPARAM wparam, LPARAM lparam) override;

    void LoadSettings(const wchar_t* folder) override;
    void SaveSettings(const wchar_t* folder) override;

protected:
    const char* Version() const override { return "1.2.0"; }
    bool HasEmptySettings() const override;
    bool HasBackups() const override { return false; }
    void DrawPluginSettings() override;
    std::vector<std::wstring> UnavailableFeatures() const override;
};
