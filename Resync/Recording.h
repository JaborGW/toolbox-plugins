#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace Recording {
    struct Stats {
        bool recording = false;
        double seconds = 0;
        uint64_t bytes = 0;
        uint32_t marks = 0;
        uint32_t server_packets = 0;
        uint32_t client_packets = 0;
        std::wstring file_name;
    };

    void Initialize();
    void Terminate();
    void Update();

    std::filesystem::path Start(const std::filesystem::path& folder, std::string_view plugin_version);
    void Stop();
    uint32_t Mark(int64_t timestamp, std::string_view note);

    [[nodiscard]] bool IsRecording();
    [[nodiscard]] Stats GetStats();
    [[nodiscard]] int64_t Now();
    [[nodiscard]] double SecondsSinceStart(int64_t timestamp);
    [[nodiscard]] std::vector<std::wstring> UnavailableFeatures();
}
