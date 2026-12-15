// Test-day guard and ledger used by mmsim (cpp/apps/day_guard.hpp). The pre-registration and
// selection checks are tested through the program in test_mmsim_main.cpp.
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include <doctest/doctest.h>

#include "test_tmp.hpp"
#include "../apps/day_guard.hpp"

namespace fs = std::filesystem;
using nlohmann::json;

namespace {
struct TmpDir {
    fs::path p = test_tmp_dir() / "mmsim_day_guard_test";
    TmpDir() {
        fs::remove_all(p);
        fs::create_directories(p);
    }
    ~TmpDir() {
        std::error_code ec;
        fs::remove_all(p, ec);
    }
};

json line(const char* exp, int sim_index = 0) {
    return json{{"exp_id", exp},         {"stage", "simulate"},     {"symbol", "TEST"},      {"day", 20250401},
                {"git_commit", "a"},     {"prereg_sha256", "p"},    {"run_id", "r"},         {"rerun_reason", nullptr},
                {"timestamp_utc", "t"},  {"n_previous", 0},         {"sim_index", sim_index}};
}
int count_lines(const std::string& path) {
    std::ifstream in(path);
    int n = 0;
    for (std::string s; std::getline(in, s); ++n) CHECK(json::parse(s).is_object());
    return n;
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

TEST_CASE("day_guard: events must lie on the header date") {
    constexpr std::int64_t kDay = 86'400'000'000, kMidnight = 1'733'011'200'000'000;  // 2024-12-01
    std::string err;
    const auto ok = [&](std::int64_t ts, std::uint32_t date) {
        mmsim::Event e{};
        e.local_ts_us = ts;
        return app::check_event_dates({&e, 1}, date, err);
    };
    CHECK(ok(kMidnight, 20241201));
    CHECK(ok(kMidnight + kDay - 1, 20241201));
    // Edge events: a few seconds either side of the day.
    CHECK(ok(kMidnight - app::kDateEdgeUs, 20241201));
    CHECK(ok(kMidnight + kDay + app::kDateEdgeUs - 1, 20241201));
    CHECK_FALSE(ok(kMidnight - app::kDateEdgeUs - 1, 20241201));
    CHECK_FALSE(ok(kMidnight + kDay + app::kDateEdgeUs, 20241201));
    CHECK_FALSE(ok(kMidnight, 20241202));
    CHECK_FALSE(ok(kMidnight, 20250101));
    for (const std::uint32_t d : {0u, 20241301u, 20250229u}) CHECK_FALSE(ok(kMidnight, d));
    CHECK(ok(946'684'800'000'000, 20000101));
}

TEST_CASE("day_guard: the shared ledger fixture is read with the same rules as in Python") {
    // python/tests/test_ml_splits.py makes the same checks on the same file.
    const std::string path = "cpp/tests/fixtures/test_ledger.jsonl";
    std::string err;
    int n = -1;
    json l = line("sim-0123456789abcdef");
    l["prereg_sha256"] = std::string(64, 'f');
    CHECK_FALSE(app::check_ledger(path, l, n, err));
    CHECK(n == 1);  // two lines of one fill_matched search are one use
    l["rerun_reason"] = " ";
    CHECK_FALSE(app::check_ledger(path, l, n, err));
    l["rerun_reason"] = "why";
    CHECK(app::check_ledger(path, l, n, err));
    l["rerun_reason"] = nullptr;
    l["day"] = 20250501;
    CHECK(app::check_ledger(path, l, n, err));
    CHECK(n == 0);
    l["exp_id"] = "FAKE_exp";  // the signal stage line
    l["day"] = 20250401;
    CHECK(app::check_ledger(path, l, n, err));
    l["stage"] = "signal";
    CHECK_FALSE(app::check_ledger(path, l, n, err));
    CHECK(n == 1);
    l["prereg_sha256"] = "other";
    l["rerun_reason"] = "why";
    CHECK_FALSE(app::check_ledger(path, l, n, err));
    CHECK(err.find("prereg_sha256") != std::string::npos);
}

TEST_CASE("day_guard: the model must come from the fold's signal run, as in Python") {
    // python/tests/test_ml_splits.py makes the same checks on the same file.
    const std::string path = "cpp/tests/fixtures/test_ledger.jsonl";
    std::string err;
    app::TestDayPlan ok;
    ok.strategy = "as_ml";
    ok.prereg_sha256 = std::string(64, 'f');
    ok.model_sha256 = std::string(64, '1');
    ok.signal_day = 20250401;
    ok.signal_variants = {"slow", "primary"};
    CHECK(app::check_signal_line(path, ok, "TEST", err));
    const auto refused = [&](auto change, const char* symbol = "TEST") {
        app::TestDayPlan p = ok;
        change(p);
        err.clear();
        return !app::check_signal_line(path, p, symbol, err) && err.find("no signal line") != std::string::npos;
    };
    CHECK(refused([](app::TestDayPlan& p) { p.signal_day = 20250501; }));
    CHECK(refused([](app::TestDayPlan& p) { p.model_sha256 = std::string(64, '2'); }));
    CHECK(refused([](app::TestDayPlan& p) { p.prereg_sha256 = "other"; }));
    CHECK(refused([](app::TestDayPlan& p) { p.signal_variants = {"slow"}; }));
    CHECK(refused([](app::TestDayPlan&) {}, "BTCUSDT"));
    CHECK_FALSE(app::check_signal_line("no_such_ledger.jsonl", ok, "TEST", err));
    ok.strategy = "as";
    CHECK(app::check_signal_line("no_such_ledger.jsonl", ok, "TEST", err));
}

TEST_CASE("day_guard: the grid rules, as in Python") {
    // python/tests/test_prereg.py reads the same cases.
    std::ifstream in("cpp/tests/fixtures/prereg_grids.json");
    const json cases = json::parse(in);
    REQUIRE(cases.size() > 10);
    for (const json& c : cases) {
        std::string err;
        const bool ok = app::check_grids(c["grids"], err);
        CAPTURE(c["name"].get<std::string>());
        CAPTURE(err);
        CHECK(ok == c["error"].is_null());
        if (!c["error"].is_null()) CHECK(err.find(c["error"].get<std::string>()) != std::string::npos);
    }
    std::string err;
    for (const json& g : {json(), json::array(), json{{"as", cases[0]["grids"]["as"]}}, json{{"gamma", {1, 2}}}})
        CHECK_FALSE(app::check_grids(g, err));
}

TEST_CASE("day_guard: a day is tuned on only after its test runs, as in Python") {
    // python/tests/test_ml_splits.py makes the same checks on the same file.
    const std::string path = "cpp/tests/fixtures/validation_ledger.jsonl";
    std::string err;
    int n = 0;
    json l = line("sim-val");
    l["stage"] = "validation";
    l["prereg_sha256"] = std::string(64, 'f');
    l["ablation"] = "primary";
    for (const char* strategy : {"as", "as_ml"}) {
        l["strategy"] = strategy;
        l["day"] = 20250401;
        CHECK(app::check_ledger(path, l, n, err));
        for (const int day : {20250501, 20250601, 20250701, 20250801, 20250901, 20251001}) {
            l["day"] = day;
            l["rerun_reason"] = "no excuse";
            CHECK_FALSE(app::check_ledger(path, l, n, err));
            CHECK(err.find("primary/as_ml") != std::string::npos);
            l["rerun_reason"] = nullptr;
        }
        CHECK_FALSE(app::check_ledger("no_such_ledger.jsonl", l, n, err));
    }
    // An ablation that is tuned on the day must have been tested on it as well.
    l["day"] = 20250401;
    l["ablation"] = "slow";
    CHECK_FALSE(app::check_ledger(path, l, n, err));
    CHECK(err.find("slow/as_ml") != std::string::npos);
}

TEST_CASE("day_guard: no new selection for a day that was tuned on") {
    const TmpDir t;
    const std::string path = (t.p / "ledger.jsonl").string();
    std::string err;
    const auto add = [&](const char* exp, const char* stage, const char* ablation, json selection, json sha, int day) {
        json l = line(exp);
        l["stage"] = stage;
        l["day"] = day;
        l["arm"] = "as";
        l["strategy"] = "as";
        l["ablation"] = ablation;
        l["selection"] = std::move(selection);
        l["selection_sha256"] = std::move(sha);
        return app::record_ledger(path, l, err);
    };
    const auto result = [&](const char* strategy) {
        json l = line("r");
        l.update(json{{"stage", "result"}, {"arm", "as"}, {"ablation", "primary"}, {"strategy", strategy}, {"checks_ok", true}});
        return app::append_ledger(path, l, err);
    };
    REQUIRE(add("p", "simulate", "primary", "primary", "s1", 20250401));
    REQUIRE(add("early", "simulate", "early", "early", "s2", 20250401));  // before any tuning on the day
    REQUIRE(result("as"));
    REQUIRE(result("as_ml"));
    REQUIRE(add("v", "validation", "primary", "primary", nullptr, 20250401));

    CHECK_FALSE(add("late", "simulate", "late", "late", "s3", 20250401));
    CHECK(err.find("selection: \"late\" was first used after TEST 20250401") != std::string::npos);
    CHECK_FALSE(add("early2", "simulate", "early", "early", "s4", 20250401));
    CHECK(err.find("changed after") != std::string::npos);
    // Selections from before the tuning still serve other ablations, and other days are open.
    CHECK(add("slow", "simulate", "slow", "primary", "s1", 20250401));
    CHECK(add("early3", "simulate", "early", "early", "s2", 20250401));
    CHECK(add("late", "simulate", "late", "late", "s3", 20250501));
}

TEST_CASE("day_guard: ledger append, lock and directory") {
    const TmpDir t;
    std::string err;
    const std::string path = (t.p / "ledger.jsonl").string();
    json a = line("a");
    REQUIRE(app::record_ledger(path, a, err));
    CHECK_FALSE(app::record_ledger(path, a, err));  // a repeat
    json more = line("a", 1);
    CHECK(app::record_ledger(path, more, err));     // a later step of the same experiment
    CHECK(count_lines(path) == 2);
    json none = line("a");
    CHECK_FALSE(app::record_ledger((t.p / "no" / "ledger.jsonl").string(), none, err));

    // Threads that all try to log the same experiment: exactly one succeeds.
    int won[8] = {};
    std::vector<std::thread> th;
    for (int& w : won)
        th.emplace_back([&path, &w] {
            std::string e;
            json b = line("b");
            w = app::record_ledger(path, b, e) ? 1 : 0;
        });
    for (std::thread& x : th) x.join();
    int total = 0;
    for (const int w : won) total += w;
    CHECK(total == 1);
    CHECK(count_lines(path) == 3);
    CHECK_FALSE(fs::exists(path + ".lock"));

    const app::LedgerLock held(path);
    REQUIRE(held.held());
    CHECK_FALSE(app::LedgerLock(path, 60).held());
}
