#pragma once
// Shared helpers for the command-line apps (header-only: every apps/*.cpp is its own exe).

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace app {

inline bool wildcard_match(std::string_view pat, std::string_view s) {
    // '*' and '?' only; iterative with backtracking.
    std::size_t p = 0, i = 0, star = std::string_view::npos, mark = 0;
    while (i < s.size()) {
        if (p < pat.size() && (pat[p] == '?' || pat[p] == s[i])) {
            ++p;
            ++i;
        } else if (p < pat.size() && pat[p] == '*') {
            star = p++;
            mark = i;
        } else if (star != std::string_view::npos) {
            p = star + 1;
            i = ++mark;
        } else {
            return false;
        }
    }
    while (p < pat.size() && pat[p] == '*') ++p;
    return p == pat.size();
}

// Expands a file argument: a glob in the file-name part ("data/bin/*.evt"), a directory
// (all *.evt inside), or a plain path. Results are sorted.
inline std::vector<std::string> expand_input(const std::string& arg) {
    namespace fs = std::filesystem;
    std::vector<std::string> out;
    std::error_code ec;
    const fs::path p(arg);
    const std::string name = p.filename().string();
    if (name.find_first_of("*?") != std::string::npos) {
        fs::path dir = p.parent_path();
        if (dir.empty()) dir = ".";
        for (const auto& de : fs::directory_iterator(dir, ec))
            if (de.is_regular_file() && wildcard_match(name, de.path().filename().string()))
                out.push_back(de.path().string());
    } else if (fs::is_directory(p, ec)) {
        for (const auto& de : fs::directory_iterator(p, ec))
            if (de.is_regular_file() && de.path().extension() == ".evt") out.push_back(de.path().string());
    } else {
        out.push_back(arg);
    }
    std::sort(out.begin(), out.end());
    return out;
}

inline std::vector<std::string> expand_inputs(const std::vector<std::string>& args) {
    std::vector<std::string> all;
    for (const auto& a : args) {
        auto v = expand_input(a);
        all.insert(all.end(), v.begin(), v.end());
    }
    return all;
}

inline double median(std::vector<double> v) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    const std::size_t n = v.size();
    return n % 2 ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
}

inline long long parse_ll(const char* s, const char* what) {
    char* end = nullptr;
    const long long v = std::strtoll(s, &end, 10);
    if (end == s || *end != '\0') {
        std::fprintf(stderr, "invalid %s: %s\n", what, s);
        std::exit(2);
    }
    return v;
}

inline double parse_double(const char* s, const char* what) {
    char* end = nullptr;
    const double v = std::strtod(s, &end);
    if (end == s || *end != '\0') {
        std::fprintf(stderr, "invalid %s: %s\n", what, s);
        std::exit(2);
    }
    return v;
}

}  // namespace app
