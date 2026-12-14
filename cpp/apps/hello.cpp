// Toolchain smoke test. Replaced by mmsim / featdump / bench apps from M2 onward.
#include <cstdio>

#include "mmsim/version.hpp"

int main() {
    std::printf("mmsim %.*s: toolchain OK\n", static_cast<int>(mmsim::version().size()),
                mmsim::version().data());
    return 0;
}
