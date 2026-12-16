#pragma once

#include <GWCA/GameContainers/GamePos.h>

namespace ServerPosition {
    struct Estimate {
        GW::GamePos server{0, 0, 0};
        GW::GamePos client{0, 0, 0};
        float offset = 0;
        bool valid = false;
        bool moving = false;
    };

    void Initialize();
    void Terminate();
    void Update();

    [[nodiscard]] Estimate Current();
}
