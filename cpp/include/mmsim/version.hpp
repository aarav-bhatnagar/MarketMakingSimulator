#pragma once
#include <string_view>

namespace mmsim {

// Engine version string. Bumped when the binary event format or results change.
std::string_view version() noexcept;

}  // namespace mmsim
