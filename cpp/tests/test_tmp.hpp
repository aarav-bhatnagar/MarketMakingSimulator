#pragma once
// A temporary folder of its own for each test process, so that suites can run at the same time.
#include <filesystem>
#include <random>
#include <string>
#include <system_error>

inline const std::filesystem::path& test_tmp_dir() {
    struct Dir {
        std::filesystem::path p;
        Dir() {
            std::random_device rd;
            do {
                p = std::filesystem::temp_directory_path() / ("mmsim_test_" + std::to_string(rd()) + std::to_string(rd()));
            } while (!std::filesystem::create_directory(p));
        }
        ~Dir() {
            std::error_code ec;
            std::filesystem::remove_all(p, ec);
        }
        Dir(const Dir&) = delete;
        Dir& operator=(const Dir&) = delete;
    };
    static const Dir d;
    return d.p;
}
