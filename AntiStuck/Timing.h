#pragma once

#include <Windows.h>

#include <cstdint>

namespace Timing {
    inline int64_t Now()
    {
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        return now.QuadPart;
    }

    inline int64_t Frequency()
    {
        LARGE_INTEGER frequency;
        QueryPerformanceFrequency(&frequency);
        return frequency.QuadPart;
    }

    inline double SecondsBetween(const int64_t from, const int64_t to)
    {
        return static_cast<double>(to - from) / static_cast<double>(Frequency());
    }
}
