#pragma once

#ifndef NDEBUG

#include <GwcaContracts.h>
#include <Hotkeys.h>

#include <Windows.h>

namespace Recorder {
    struct Settings {
        Hotkeys::Hotkey capture_hotkey;
        bool auto_capture = true;
        bool operator==(const Settings&) const = default;
    };

    Settings& GetSettings();
    void SetPluginsFolder(const wchar_t* folder);
    void Initialize();
    void SignalTerminate();
    bool CanTerminate();
    void Update() GWCA_SAFE_POINT;
    bool WndProc(UINT message, WPARAM wparam, LPARAM lparam);
    void DrawWindowSection();
    void DrawSettings();
}

#endif
