#pragma once

#if __has_include(<GWCA/Utilities/Contracts.h>)
#include <GWCA/Utilities/Contracts.h>
#else
// Upstream GWCA's headers have no contracts: against them the plugins still build, just unchecked.
#define GWCA_GAME_THREAD
#define GWCA_SAFE_POINT
#define GWCA_NULLABLE
namespace GW::GameThread {
    inline void AssertOnGameThread() {}
}
#endif
