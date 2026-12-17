// Host test of the iDrive page's Controller (no HMI): settings files, toggles, status rows.
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#define CPC_HOST_TEST 1
#include "../src/cpc_app.cpp"

#include <string>
#include <vector>

static int g_pass = 0, g_fail = 0;
#define CHECK(c, m) do { if (c) ++g_pass; else { ++g_fail; printf("FAIL: %s\n", m); } } while (0)

struct Rec {
    std::vector<std::string> ev;
    static void b(void* c, unsigned id, bool v) { char s[32]; snprintf(s, sizeof s, "B%u=%d", id, v); static_cast<Rec*>(c)->ev.push_back(s); }
    static void t(void* c, unsigned id, unsigned tid) { char s[32]; snprintf(s, sizeof s, "T%u=%u", id, tid); static_cast<Rec*>(c)->ev.push_back(s); }
    static void d(void* c, unsigned id, const char* x) { char s[96]; snprintf(s, sizeof s, "D%u=%s", id, x); static_cast<Rec*>(c)->ev.push_back(s); }
    bool has(const char* s) const { for (size_t i = 0; i < ev.size(); ++i) if (ev[i] == s) return true; return false; }
};
static cpc::ModelSink sinkOf(Rec& r) { cpc::ModelSink s = {&r, &Rec::b, &Rec::t, &Rec::d}; return s; }
static void put(const std::string& p, const char* text) { FILE* f = fopen(p.c_str(), "w"); fputs(text, f); fclose(f); }
static std::string get(const std::string& p) { char b[1024]; cpc::readSmallFile(p.c_str(), b, sizeof b); return b; }

int main() {
    char tmpl[] = "/tmp/cpc_test_XXXXXX";
    std::string root = mkdtemp(tmpl);
    std::string data = root + "/data", base = root + "/cpshim.conf", status = root + "/status", proc = root + "/proc";
    mkdir(proc.c_str(), 0755);

    cpc::Controller c;
    c.setPaths(data.c_str(), base.c_str(), status.c_str(), proc.c_str());
    c.load();
    CHECK(c.values[0] == 1 && c.values[1] == 1 && c.values[3] == 0 && c.values[6] == 1, "defaults without files");

    put(base, "CP_FORWARD=1\nCP_LANE_MIRROR=1\nCP_THEN=0\n");
    c.load();
    CHECK(c.values[3] == 1 && c.values[1] == 0, "the shim conf shows through");

    Rec r;
    CHECK(c.handleAction(202, sinkOf(r)) && c.values[1] == 1 && c.dirty, "toggle then -> on, dirty");
    CHECK(r.has("B302=1"), "checkbox model pushed");
    CHECK(r.has("T510=32") && r.has("T511=42") && r.has("D501=KOMBI: -"), "service down rows");
    CHECK(c.nextDelayMs() == 300, "dirty -> save soon");
    CHECK(c.save() && !c.dirty, "saved");
    std::string m = get(data + "/menu.conf");
    CHECK(m.find("CP_THEN=1\n") != std::string::npos && m.find("CP_LANE_MIRROR=1\n") != std::string::npos &&
          m.find("CP_ARROWS=1\n") != std::string::npos, "menu.conf has every key");
    CHECK(get(data + "/menu.conf.new").empty(), "no temp file left");

    // the menu wins over the shim conf on the next start
    put(base, "CP_THEN=0\n");
    c.load();
    CHECK(c.values[1] == 1, "menu.conf wins");

    // a running service with a status line
    mkdir((proc + "/4016").c_str(), 0755);
    put(proc + "/4016/comm", "carplay-kombi\n");
    mkdir((proc + "/77").c_str(), 0755);
    put(proc + "/77/comm", "carplay-kombi-x\n");
    put(status, "arrows=on port=32502(sd) bmw=guiding guiding=1 shown=1\n");
    Rec r2;
    c.onFocus(true, sinkOf(r2));
    CHECK(r2.has("T510=30") && r2.has("T511=40") && r2.has("D501=KOMBI :32502 (SOME/IP-SD)"), "running rows");
    CHECK(c.nextDelayMs() == 2000, "focused -> refresh every 2 s");
    Rec r3;
    c.pushModels(sinkOf(r3));
    CHECK(r3.ev.empty(), "nothing unchanged is pushed again");
    put(status, "arrows=on port=30502 bmw=idle guiding=0 shown=0\n");
    Rec r4;
    c.pushModels(sinkOf(r4));
    CHECK(r4.has("T510=31") && r4.has("T511=41") && r4.has("D501=KOMBI :30502") && r4.ev.size() == 3, "changed rows only");
    Rec r5;
    c.handleAction(201, sinkOf(r5));
    CHECK(r5.has("B301=0") && r5.has("T510=33"), "arrows off");
    c.handleAction(207, sinkOf(r5));
    CHECK(r5.has("T511=43"), "yield off");
    Rec r6;
    CHECK(c.handleAction(243, sinkOf(r6)) && c.values[0] == 1 && c.values[3] == 0 && c.values[6] == 1, "reset");
    CHECK(!c.handleAction(999, sinkOf(r6)), "unknown action");
    c.onFocus(false, sinkOf(r6));
    c.save();
    CHECK(c.nextDelayMs() == 0, "idle in background");

    // the comm of only "carplay-kombi" counts
    unlink((proc + "/4016/comm").c_str());
    Rec r7;
    c.invalidate();
    c.pushModels(sinkOf(r7));
    CHECK(r7.has("T510=32"), "a similar name is not the service");

    // crash guard: 3 starts, then off; the stable mark clears it
    CHECK(c.crashGuardAllows() && c.crashGuardAllows() && c.crashGuardAllows() && !c.crashGuardAllows(), "crash guard");
    c.initAt = cpc::monoSec() - cpc::kStableAfterS;
    c.stableMarked = false;
    c.markStableIfDue();
    CHECK(c.crashGuardAllows(), "stable clears the guard");

    printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
