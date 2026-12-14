#include <doctest/doctest.h>

#include "mmsim/version.hpp"

TEST_CASE("version string is non-empty") {
    CHECK_FALSE(mmsim::version().empty());
}
