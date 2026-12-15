// Test-day guard and ledger used by mmsim (cpp/apps/day_guard.hpp).
#include <filesystem>
#include <fstream>
#include <string>

#include <doctest/doctest.h>

#include "../apps/day_guard.hpp"

namespace fs = std::filesystem;
using nlohmann::json;

namespace {
struct TmpDir {
    fs::path p = fs::temp_directory_path() / "mmsim_day_guard_test";
    TmpDir() {
        fs::remove_all(p);
        fs::create_directories(p);
    }
    ~TmpDir() {
        std::error_code ec;
        fs::remove_all(p, ec);
    }
    std::string put(const char* name, const std::string& text) const {
        std::ofstream(p / name, std::ios::binary) << text;
        return (p / name).string();
    }
};
json good() {
    return json{{"frozen", true}, {"test_days", {{"TEST", {20250601}}}}, {"primary_config", json::object()},
                {"grids", json::object()}, {"model_latency_us", 1000}, {"order_notional", 1000}, {"q_max_units", 5},
                {"k_method", "x"}, {"primary_metric", "x"}};
}
}  // namespace

TEST_CASE("day_guard: dev days, the generated market and guarded days") {
    for (const char* sym : {"BTCUSDT", "ETHUSDT"}) {
        for (const std::uint32_t d : {20241201u, 20250101u, 20250201u, 20250301u}) {
            CHECK(app::is_dev_day(sym, d));
            CHECK_FALSE(app::is_guarded_day(sym, d));
        }
        for (const std::uint32_t d : {20241101u, 20241202u, 20250401u, 20251101u, 20000101u, 0u})
            CHECK(app::is_guarded_day(sym, d));
    }
    // The demo market is exempt, but it is not a dev day.
    CHECK_FALSE(app::is_guarded_day("SYNTHETIC", 20000101));
    CHECK_FALSE(app::is_dev_day("SYNTHETIC", 20000101));
    // Only that exact symbol and date.
    CHECK(app::is_guarded_day("SYNTHETIC", 20250601));
    CHECK(app::is_guarded_day("SYNTHETIC", 20241201));
    for (const char* sym : {"SYNTH", "SYNTHETIC2", "synthetic", "SOLUSDT", ""}) {
        CHECK(app::is_guarded_day(sym, 20000101));
        CHECK(app::is_guarded_day(sym, 20241201));
    }
}

TEST_CASE("day_guard: prereg validation") {
    const TmpDir t;
    app::Prereg pr;
    std::string err;
    CHECK_FALSE(app::load_prereg((t.p / "absent.json").string(), "TEST", 20250601, pr, err));
    CHECK_FALSE(app::load_prereg(t.put("bad.json", "{"), "TEST", 20250601, pr, err));
    json j = good();
    j["frozen"] = false;
    CHECK_FALSE(app::load_prereg(t.put("open.json", j.dump()), "TEST", 20250601, pr, err));
    j = good();
    j.erase("grids");
    CHECK_FALSE(app::load_prereg(t.put("missing.json", j.dump()), "TEST", 20250601, pr, err));
    const std::string ok = t.put("ok.json", good().dump());
    CHECK_FALSE(app::load_prereg(ok, "TEST", 20250701, pr, err));
    CHECK_FALSE(app::load_prereg(ok, "OTHER", 20250601, pr, err));
    CHECK(pr.sha256.empty());
    REQUIRE(app::load_prereg(ok, "TEST", 20250601, pr, err));
    CHECK(pr.sha256 == app::sha256_file(ok));
    CHECK(pr.sha256.size() == 64);
}

TEST_CASE("day_guard: ledger appends one line per call and needs its directory") {
    const TmpDir t;
    std::string err;
    const std::string path = (t.p / "ledger.jsonl").string();
    for (int i = 0; i < 3; ++i) REQUIRE(app::append_ledger(path, json{{"i", i}}, err));
    std::ifstream in(path);
    std::string line;
    int n = 0;
    while (std::getline(in, line)) CHECK(json::parse(line)["i"] == n++);
    CHECK(n == 3);
    CHECK_FALSE(app::append_ledger((t.p / "no" / "ledger.jsonl").string(), json::object(), err));
}
