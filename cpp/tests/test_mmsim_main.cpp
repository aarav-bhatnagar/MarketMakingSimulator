// End-to-end tests of the mmsim program on a guarded day (SPEC §7.1): the test-day guard,
// the git check and the ledger wiring, on a synthetic .evt in a throwaway git repository.
// Every file here is made up: symbol TEST, invented parameters, an invented model.
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <doctest/doctest.h>

#ifdef _WIN32
#include <io.h>
#endif

#define main mmsim_app_main
#include "../apps/mmsim.cpp"
#undef main
#include "mmsim/synth.hpp"

namespace {

constexpr std::uint32_t kTestDate = 20250401;
constexpr Ts kTestMidnight = 1'743'465'600'000'000;  // 2025-04-01T00:00:00Z
constexpr const char* kModelSha = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

std::string read_text(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}
void write_text(const fs::path& p, const std::string& s) { std::ofstream(p, std::ios::binary) << s; }

std::vector<Event> about_three_minutes() {
    SynthConfig s;
    s.n_events = 40'000;
    s.p_jump = s.p_reconnect = 0;
    s.start_ts_us = kTestMidnight + 1'000'000;
    auto ev = make_synthetic_events(s);
    const Ts t0 = ev.front().local_ts_us;
    const Ts stretch = 190'000'000 / (ev.back().local_ts_us - t0);
    for (Event& e : ev) {
        const Ts lag = e.local_ts_us - e.exch_ts_us;
        e.local_ts_us = t0 + (e.local_ts_us - t0) * stretch;
        e.exch_ts_us = e.local_ts_us - lag;
    }
    return ev;
}

struct Outcome {
    int code = -1;
    std::string err;
};

// A git repository with a FAKE prereg, selection and config, and the data it needs.
struct Repo {
    fs::path root = fs::temp_directory_path() / "mmsim_main_test";
    json cfg, prereg, selection;
    std::string cfg_path, evt, prereg_path, sel_path, sig;

    Repo() {
        std::error_code ec;
        fs::remove_all(root, ec);
        for (const char* d : {"configs", "results", "data"}) fs::create_directories(root / d);
        cfg_path = (root / "configs/as.json").string();
        prereg_path = (root / "configs/FAKE_prereg.json").string();
        sel_path = (root / "configs/FAKE_selection.json").string();
        evt = (root / "data/TEST.evt").string();
        sig = (root / "data/TEST.sig").string();

        cfg = default_config();
        cfg["warmup_min"] = 1;
        cfg["as"]["gamma"] = 0.002;
        cfg["as"]["order_notional"] = 100;
        json fixed = cfg;
        fixed.erase("name");
        fixed.erase("arm");
        for (const char* f : app::kTunedFields) fixed["as"].erase(f);
        fixed["fill_matched"].erase("target_fills");
        prereg = json{{"schema", "mmsim-prereg-1"},
                      {"frozen", true},
                      {"note", "FAKE example for unit tests, not a pre-registration"},
                      {"test_days", {{"TEST", {kTestDate, 20250501}}}},
                      {"primary_config", fixed},
                      {"grids", {{"gamma", {0.001, 0.002}}}},
                      {"horizon_us", 1'000'000},
                      {"model_latency_us", 1000},
                      {"order_notional", 100},
                      {"q_max_units", 5},
                      {"k_method", "fake"},
                      {"primary_metric", "fake"},
                      {"ablations", {{"slow", {{"config", {{"exec", {{"entry_latency_us", 50000}}}}}}}}}};
        write_text(root / ".gitignore", "data/\nresults/*\n!results/test_ledger.jsonl\n");
        write_text(cfg_path, cfg.dump(2));
        write_text(prereg_path, prereg.dump(2));
        const json as{{"gamma", 0.002}, {"requote_ticks", 1}, {"extra_half_spread_ticks", 0}, {"alpha", 0}, {"beta", 0}};
        json ml = as;
        ml["alpha"] = 0.5;
        selection = json{{"schema", "mmsim-selection-1"},
                         {"frozen", true},
                         {"selection", "primary"},
                         {"symbol", "TEST"},
                         {"test_day", kTestDate},
                         {"val_day", 20250301},
                         {"prereg_sha256", app::sha256_file(prereg_path)},
                         {"strategies", {{"as", as}, {"as_ml", ml}}},
                         {"signal", {{"horizon_us", 1'000'000}, {"model_id", "FAKE_MODEL"}, {"model_sha256", kModelSha}}}};
        write_text(sel_path, selection.dump(2));

        static const std::vector<Event> ev = about_three_minutes();
        std::string err;
        REQUIRE(write_evt(evt, make_evt_header(kTestDate, "TEST", 0.1, 0.001, 0), ev, err));
        write_sig(sig, 2, 1'000'000, "FAKE_MODEL", 0x01);
        std::string out;
        const std::string git = "git -C \"" + root.generic_string() + "\" ";
        REQUIRE(app::run_cmd(git + "init -q", out) == 0);
        commit();
    }
    ~Repo() {
        std::error_code ec;
        for (const auto& e : fs::recursive_directory_iterator(root, ec))
            fs::permissions(e.path(), fs::perms::owner_write, fs::perm_options::add, ec);  // git objects are read-only
        fs::remove_all(root, ec);
    }

    void commit() const {
        std::string out;
        const std::string git = "git -C \"" + root.generic_string() + "\" ";
        REQUIRE(app::run_cmd(git + "add -A", out) == 0);
        REQUIRE(app::run_cmd(git + "-c user.name=test -c user.email=test@example.invalid -c commit.gpgsign=false "
                                   "commit -q -m fake", out) == 0);
    }

    // Constant signal on the 100 ms grid; first is the first byte of the model hash.
    void write_sig(const std::string& path, std::uint32_t version, std::int64_t horizon, const char* id,
                   unsigned char first) const {
        const std::uint64_t n = 2000;
        std::string b(version == 2 ? kSigV2HeaderBytes : kSigV1HeaderBytes, '\0');
        std::memcpy(b.data(), kSigMagic, 8);
        std::memcpy(b.data() + 8, &version, 4);
        std::memcpy(b.data() + 12, &kTestDate, 4);
        std::memcpy(b.data() + 16, "TEST", 4);
        if (version == 2) {
            std::memcpy(b.data() + 32, &horizon, 8);
            std::memcpy(b.data() + 48, &n, 8);
            std::memcpy(b.data() + 56, id, std::strlen(id));
            constexpr unsigned char part[8] = {0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef};
            for (std::size_t i = 0; i < 32; ++i) b[88 + i] = static_cast<char>(part[i % 8]);
            b[88] = static_cast<char>(first);
        }
        for (std::uint64_t i = 0; i < n; ++i) {
            char r[16] = {};
            const Ts ts = kTestMidnight + static_cast<Ts>(i) * 100'000;
            const float v = 1e-5f;
            std::memcpy(r, &ts, 8);
            std::memcpy(r + 8, &v, 4);
            b.append(r, 16);
        }
        write_text(path, b);
    }

    // Untracked variants go to data/ (ignored), so that the tree stays clean.
    std::string variant(const char* name, const json& j) const {
        write_text(root / "data" / name, j.dump(2));
        return (root / "data" / name).string();
    }

    std::vector<std::string> args(std::vector<std::string> extra = {}) const {
        std::vector<std::string> a{"mmsim", cfg_path, evt, "--out", (root / "results/runs").string(),
                                   "--prereg", prereg_path, "--selection", sel_path};
        a.insert(a.end(), extra.begin(), extra.end());
        return a;
    }

    // Runs the program with its output captured.
    Outcome run(const std::vector<std::string>& a, bool real_main = false) const {
        std::vector<char*> argv;
        std::vector<std::string> copy = a;
        for (std::string& s : copy) argv.push_back(s.data());
        Outcome o;
        const int argc = static_cast<int>(argv.size());
        const auto go = [&] { o.code = real_main ? mmsim_app_main(argc, argv.data()) : run_mmsim(argc, argv.data(), root); };
#ifdef _WIN32
        const std::string cap = (root / "data/output.txt").string();
        FILE* f = nullptr;
        REQUIRE(fopen_s(&f, cap.c_str(), "wb") == 0);
        std::fflush(stdout);
        std::fflush(stderr);
        const int old_out = _dup(1), old_err = _dup(2);
        _dup2(_fileno(f), 1);
        _dup2(_fileno(f), 2);
        go();
        std::fflush(stdout);
        std::fflush(stderr);
        _dup2(old_out, 1);
        _dup2(old_err, 2);
        _close(old_out);
        _close(old_err);
        std::fclose(f);
        o.err = read_text(cap);
#else
        go();
#endif
        return o;
    }
    Outcome run_with(std::vector<std::string> extra) const { return run(args(std::move(extra))); }

    [[nodiscard]] fs::path ledger_path() const { return root / "results/test_ledger.jsonl"; }
    [[nodiscard]] std::vector<json> ledger() const {
        std::vector<json> v;
        std::ifstream in(ledger_path());
        for (std::string l; std::getline(in, l);) v.push_back(json::parse(l));
        return v;
    }
    [[nodiscard]] std::size_t n_run_dirs() const {
        std::error_code ec;
        std::size_t n = 0;
        for (const auto& e : fs::directory_iterator(root / "results/runs", ec)) n += e.is_directory();
        return n;
    }
    [[nodiscard]] json output(const json& line, const char* file) const {
        return json::parse(read_text(root / "results/runs" / line["run_id"].get<std::string>() / file));
    }
};

std::vector<std::string> keys_of(const json& j) {
    std::vector<std::string> k;
    for (const auto& [name, v] : j.items()) k.push_back(name);
    return k;
}

#define CHECK_REFUSED(outcome, text)                          \
    do {                                                      \
        const Outcome o_ = (outcome);                         \
        INFO(o_.err);                                         \
        CHECK(o_.code == 5);                                  \
        CHECK(o_.err.find(text) != std::string::npos);        \
    } while (false)

}  // namespace

TEST_CASE("mmsim main: a test day that differs from the frozen files is refused, naming the field") {
    const Repo r;
    // Missing and unusable files.
    CHECK_REFUSED(r.run({"mmsim", r.cfg_path, r.evt}), "no --prereg");
    CHECK_REFUSED(r.run({"mmsim", r.cfg_path, r.evt, "--prereg", r.prereg_path}), "no --selection");
    json j = r.prereg;
    j["frozen"] = false;
    CHECK_REFUSED(r.run_with({"--prereg", r.variant("p.json", j)}), "prereg: frozen");
    j = r.prereg;
    j["primary_config"] = json::object();
    CHECK_REFUSED(r.run_with({"--prereg", r.variant("p.json", j)}), "primary_config must be a non-empty");
    j = r.prereg;
    j["test_days"]["TEST"] = {20250501};
    CHECK_REFUSED(r.run_with({"--prereg", r.variant("p.json", j)}), "test_days does not list TEST 20250401");
    j = r.prereg;
    j["q_max_units"] = 6;
    CHECK_REFUSED(r.run_with({"--prereg", r.variant("p.json", j)}), "q_max_units differs");
    j = r.prereg;
    j["primary_config"]["as"]["gamma"] = 0.002;
    CHECK_REFUSED(r.run_with({"--prereg", r.variant("p.json", j)}), "must not set /as/gamma");

    // The run itself.
    CHECK_REFUSED(r.run_with({"--minutes", "2"}), "minutes");
    for (const auto& [set, field] : std::vector<std::pair<std::string, std::string>>{
             {"/exec/entry_latency_us=6000", "/exec/entry_latency_us"},
             {"/exec/maker_bps=0", "/exec/maker_bps"},
             {"/exec/cancel_model=front", "/exec/cancel_model"},
             {"/as/order_notional=200", "/as/order_notional"},
             {"/as/q_max_units=6", "/as/q_max_units"},
             {"/as/tau_s=11", "/as/tau_s"},
             {"/warmup_min=2", "/warmup_min"},
             {"/seed=2", "/seed"},
             {"/decision_ms=200", "/decision_ms"},
             {"/fill_matched/tolerance=0.5", "/fill_matched/tolerance"},
             {"/as/unknown=1", "/as/unknown"},
             {"/as/gamma=0.003", "/as/gamma"},
             {"/as/requote_ticks=2", "/as/requote_ticks"},
             {"/as/extra_half_spread_ticks=1", "/as/extra_half_spread_ticks"}})
        CHECK_REFUSED(r.run_with({"--set", set}), field + ": run has");
    CHECK_REFUSED(r.run_with({"--ablation", "nope"}), "ablation: \"nope\"");
    CHECK_REFUSED(r.run_with({"--ablation", "slow"}), "/exec/entry_latency_us");

    // The selection file.
    for (const auto& [key, value] : std::vector<std::pair<std::string, json>>{{"symbol", "OTHER"},
                                                                              {"test_day", 20250501},
                                                                              {"val_day", kTestDate},
                                                                              {"selection", "other"},
                                                                              {"prereg_sha256", "00"}}) {
        j = r.selection;
        j[key] = value;
        CHECK_REFUSED(r.run_with({"--selection", r.variant("s.json", j)}), "selection: " + key);
    }
    j = r.selection;
    j["strategies"].erase("as");
    CHECK_REFUSED(r.run_with({"--selection", r.variant("s.json", j)}), "'as' not found");

    // The signal.
    const std::string alpha = "/as/alpha=0.5", bad_sig = (r.root / "data/bad.sig").string();
    CHECK_REFUSED(r.run_with({"--set", alpha}), "/as/alpha");
    CHECK_REFUSED(r.run_with({"--sig", r.sig}), "/as/alpha");
    r.write_sig(bad_sig, 1, 0, "", 0);
    CHECK_REFUSED(r.run_with({"--set", alpha, "--sig", bad_sig}), "sig: version");
    r.write_sig(bad_sig, 2, 5'000'000, "FAKE_MODEL", 0x01);
    CHECK_REFUSED(r.run_with({"--set", alpha, "--sig", bad_sig}), "sig: horizon_us");
    r.write_sig(bad_sig, 2, 1'000'000, "OTHER_MODEL", 0x01);
    CHECK_REFUSED(r.run_with({"--set", alpha, "--sig", bad_sig}), "sig: model_id");
    r.write_sig(bad_sig, 2, 1'000'000, "FAKE_MODEL", 0x02);
    CHECK_REFUSED(r.run_with({"--set", alpha, "--sig", bad_sig}), "sig: model_sha256");

    // The git tree.
    write_text(r.root / "stray.txt", "x");
    CHECK_REFUSED(r.run_with({}), "working tree is not clean");

    CHECK_FALSE(fs::exists(r.ledger_path()));
    CHECK(r.n_run_dirs() == 0);

    // The real entry point finds its own repository and refuses in the same way.
    CHECK_REFUSED(r.run({"mmsim", r.cfg_path, r.evt}, true), "no --prereg");
    CHECK(fs::exists(app::find_repo_root(fs::current_path() / "cpp/tests") / "SPEC.md"));
}

TEST_CASE("mmsim main: ledger line, repeats and rerun reasons") {
    Repo r;
    const Outcome first = r.run_with({});
    INFO(first.err);
    REQUIRE(first.code == 0);
    REQUIRE(r.ledger().size() == 1);  // in the repository, although the cwd is elsewhere
    const json l = r.ledger()[0];
    json fixture;  // the line shared with python/tests/test_ml_splits.py
    {
        std::ifstream in("cpp/tests/fixtures/test_ledger.jsonl");
        for (std::string s; std::getline(in, s);)
            if (const json e = json::parse(s); e["stage"] == "simulate") fixture = e;
    }
    CHECK(keys_of(l) == keys_of(fixture));
    CHECK(l["stage"] == "simulate");
    CHECK(l["symbol"] == "TEST");
    CHECK(l["day"] == kTestDate);
    CHECK(l["prereg_sha256"] == app::sha256_file(r.prereg_path));
    CHECK(l["selection_sha256"] == app::sha256_file(r.sel_path));
    CHECK(l["git_commit"].get<std::string>().size() == 40);
    CHECK(l["rerun_reason"].is_null());
    CHECK(l["n_previous"] == 0);
    CHECK(r.output(l, "meta.json")["exp_id"] == l["exp_id"]);
    CHECK(r.output(l, "meta.json")["git_dirty"] == false);  // the ledger itself does not count

    // Same day and configuration, under another name, spelling or cancelled by a blank reason.
    CHECK_REFUSED(r.run_with({}), "--rerun-reason");
    CHECK_REFUSED(r.run_with({"--name", "other", "--set", "/seed=1.0"}), "--rerun-reason");
    CHECK_REFUSED(r.run_with({"--rerun-reason", "  "}), "--rerun-reason");
    CHECK(r.ledger().size() == 1);
    CHECK(r.n_run_dirs() == 1);
    REQUIRE(r.run_with({"--rerun-reason", "unit test"}).code == 0);
    REQUIRE(r.ledger().size() == 2);
    CHECK(r.ledger()[1]["rerun_reason"] == "unit test");
    CHECK(r.ledger()[1]["n_previous"] == 1);
    CHECK(r.ledger()[1]["exp_id"] == l["exp_id"]);

    // A changed selection file needs a reason even though its parameters are new.
    json j = r.selection;
    j["strategies"]["as"]["gamma"] = 0.001;
    CHECK_REFUSED(r.run_with({"--selection", r.variant("s.json", j), "--set", "/as/gamma=0.001"}), "selection_sha256");

    // A different prereg is refused whatever the reason.
    r.prereg["note"] = "changed";
    j = r.selection;
    const std::string p2 = r.variant("p.json", r.prereg);
    j["prereg_sha256"] = app::sha256_file(p2);
    CHECK_REFUSED(r.run_with({"--prereg", p2, "--selection", r.variant("s.json", j), "--rerun-reason", "x"}),
                  "prereg_sha256: run has");

    // A held lock or a damaged ledger stops the run.
    write_text(r.ledger_path(), read_text(r.ledger_path()) + "{\"exp_id\":1}\n");
    CHECK_REFUSED(r.run_with({"--rerun-reason", "x"}), "line 3: missing stage");
}

TEST_CASE("mmsim main: signal, ablation and fill-matched arms are separate experiments") {
    const Repo r;
    REQUIRE(r.run_with({"--set", "/as/alpha=0.5", "--sig", r.sig}).code == 0);
    REQUIRE(r.run_with({"--ablation", "slow", "--set", "/exec/entry_latency_us=50000"}).code == 0);
    REQUIRE(r.run_with({"--set", "/arm=flat"}).code == 0);
    std::vector<json> l = r.ledger();
    REQUIRE(l.size() == 3);
    CHECK(l[0]["strategy"] == "as_ml");
    CHECK(l[0]["model_sha256"] == kModelSha);
    CHECK(l[0]["sig_sha256"] == app::sha256_file(r.sig));
    CHECK(r.output(l[0], "summary.json")["orders"]["decisions_with_signal"] > 0);
    CHECK(l[1]["ablation"] == "slow");
    for (const json& e : l) CHECK(e["n_previous"] == 0);

    // fill_matched: several simulations, one experiment.
    const auto fills = r.output(l[0], "summary.json")["fills"].get<std::uint64_t>();
    REQUIRE(fills > 10);
    const std::string target = "/fill_matched/target_fills=" + std::to_string(fills / 2);
    const Outcome fm = r.run_with({"--set", "/arm=fill_matched", "--set", target});
    INFO(fm.err);
    CHECK((fm.code == 0 || fm.code == 4));
    l = r.ledger();
    REQUIRE(l.size() > 4);
    for (std::size_t i = 3; i < l.size(); ++i) {
        CHECK(l[i]["run_id"] == l[3]["run_id"]);
        CHECK(l[i]["exp_id"] == l[3]["exp_id"]);
        CHECK(l[i]["sim_index"] == i - 3);
        CHECK(l[i]["n_previous"] == 0);
    }
    CHECK(r.output(l[3], "meta.json")["simulations"] == l.size() - 3);
    // Another target is still the same experiment.
    CHECK_REFUSED(r.run_with({"--set", "/arm=fill_matched", "--set", "/fill_matched/target_fills=7"}),
                  "already run 1x");
    CHECK(r.ledger().size() == l.size());
}

TEST_CASE("mmsim main: checks that hold on every day") {
    const Repo r;
    // fill_matched is plain AS.
    for (const char* f : {"/as/alpha=1", "/as/beta=1"}) {
        const Outcome o = r.run_with({"--set", "/arm=fill_matched", "--set", "/fill_matched/target_fills=5", "--set", f});
        CHECK(o.code == 2);
        CHECK(o.err.find("as.alpha and as.beta must be 0") != std::string::npos);
    }
    // A recorded day relabelled as a dev day or as the demo market.
    EvtHeader h{};
    std::vector<Event> ev;
    std::string err;
    REQUIRE(load_evt(r.evt, h, ev, err));
    const std::string fake = (r.root / "data/relabelled.evt").string();
    for (const auto& [sym, date] : {std::pair{"BTCUSDT", 20241201u}, std::pair{"SYNTHETIC", 20000101u}}) {
        REQUIRE(write_evt(fake, make_evt_header(date, sym, 0.1, 0.001, 0), ev, err));
        CHECK_REFUSED(r.run({"mmsim", r.cfg_path, fake, "--out", (r.root / "results/runs").string()}),
                      "not on the header date");
    }
    CHECK(r.n_run_dirs() == 0);
    CHECK_FALSE(fs::exists(r.ledger_path()));
}
