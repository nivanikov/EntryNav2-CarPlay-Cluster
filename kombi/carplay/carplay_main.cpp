// CarPlay turn-by-turn arrows on the EntryNav2 instrument cluster.
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// Standalone service. It receives the phone's next maneuver as small UDP text datagrams on 127.0.0.1 (sent by the
// LD_PRELOAD shim inside the CARPLAY process) and drives the cluster's BMW.IC.Guidance arrow through the reused
// EntryNav2-AA cluster code (RouteGraph + Guide + ClusterLink). No Android Auto, no iDrive route.
//
// Datagram: ASCII "key=value" pairs separated by ';' or newlines. One datagram = the latest navigation state.
//   G=1|0      guiding: 1 = navigation active, 0 = no/ended guidance (clears the arrow)
//   T=<int>    maneuver type, androidx.car.app.navigation.model Maneuver TYPE_* (0..46); the shim maps Apple->this
//   U=<int>    distance display unit, DisplayUnit enum (1 m, 2 km, 3 km.1, 4 mi, 5 mi.1, 6 ft, 7 yd)
//   M=<int>    metres to the maneuver (omit or -1 if unknown)
//   D=<text>   distance display text, e.g. "0.4" or "600" (may be empty)
//   R=<text>   road name after the maneuver (the road you turn onto)
//   C=<text>   step instruction / cue text (used for the roundabout-exit ordinal)
//   E=<int>    roundabout exit number (omit or -1 if none)
//   L=<lanes>  lane row: lanes left->right, ',' separated; each direction a shape digit 0..9, '!' before the lane to take
//   N=<int>    the "then..." maneuver's type (Android Auto)
// Unknown keys are ignored; values may contain spaces (they run to the next ';' or newline).
//
// Safety mirrors EntryNav2-AA's Arrows: an emergency cancel on a fatal signal, a marker file so an arrow left by a
// crash is cancelled on the next start, link-failure backoff, and a clean cancel on exit.
//
// Also (v2):
//   - the BMW navigation wins: while it guides (getGuidanceActiveAttribute on the session bus, every 2 s, our own
//     minimal D-Bus client), the arrow is dropped WITHOUT a cancel -- its graph replaces ours (EntryNav2-AA's yield);
//   - the cluster's port as the cluster announces it (SOME/IP-SD offer of 0xB006, read-only AF_PACKET copy from
//     EntryNav2-AA), else CP_KOMBI_PORT;
//   - live settings from the iDrive menu (/var/local/data/CarPlayCluster/menu.conf, then /var/local/cpshim.conf):
//     CP_ARROWS (0 = no arrow), CP_YIELD_BMW (0 = never give way);
//   - a one-line status in /tmp/carplay-kombi.status (tmpfs) for the iDrive menu;
//   - `carplay-kombi --tap [raw]` (or run as `cptap`): the shim's debug lines from UDP 42043 to stdout, nothing on disk;
//   - `carplay-kombi --sd-list [s]`: the SOME/IP-SD entries on the wire (read-only), e.g. whether a display sink exists.
#include <arpa/inet.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <time.h>
#include <unistd.h>

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "kombi_client.hpp"
#include "kombi_display.hpp"
#include "kombi_graph.hpp"
#include "kombi_guide.hpp"
#include "kombi_phone.hpp"
#include "ipv4_udp.hpp"
#include "kombi_offer.hpp"
#include "kombi_someip.hpp"
#include "mini_dbus.hpp"

namespace {

using evo::kombi::ClusterLink;
using evo::kombi::Guide;
using evo::kombi::GuideOutput;
using evo::kombi::GuideSettings;
using evo::kombi::Maneuver;
using evo::kombi::Request;
using evo::kombi::RouteGraph;
using evo::kombi::SendOutcome;

const double kTickS = 0.25;
const double kRetryLinkS = 30.0;
const int kLinkTries = 5;
const double kCancelRetryForS = 60.0;
const double kCancelPauseS = 5.0;
const int kExitTimeoutMs = 1500;

volatile sig_atomic_t g_arrowMayBeUp = 0;  // read by the fatal-signal handler
volatile sig_atomic_t g_stop = 0;          // set by SIGINT/SIGTERM for a clean exit

double upSec() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<double>(ts.tv_sec) + static_cast<double>(ts.tv_nsec) / 1e9;
}

void onFatalSignal(int sig) {
    if (g_arrowMayBeUp) {
        ClusterLink::emergencyCancel();  // async-signal-safe
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

void onStopSignal(int) { g_stop = 1; }

bool quittingCb(void*) { return g_stop != 0; }

void logf(const char* fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    fprintf(stderr, "[carplay-kombi] %s\n", line);
    fflush(stderr);
}

// The cluster link as the guide's output.
class LinkOutput : public GuideOutput {
public:
    LinkOutput(ClusterLink& link, const RouteGraph& graph) : link_(link), graph_(graph) {}
    SendOutcome send(const std::vector<Request>& requests, std::string* why) {
        return link_.send(requests, why);
    }
    bool cancel(std::string* why) {
        const double retryFor = g_stop ? 0.0 : kCancelRetryForS;
        return link_.cancel(graph_, retryFor, kCancelPauseS, &quittingCb, 0, why);
    }

private:
    ClusterLink& link_;
    const RouteGraph& graph_;
};

// The latest navigation state parsed from the feed.
struct Feed {
    bool guiding;
    bool have;      // a maneuver is present
    Maneuver man;   // the maneuver, in androidx TYPE terms
    double at;      // upSec() when last updated
    Feed() : guiding(false), have(false), at(0) {}
};

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r')) --b;
    return s.substr(a, b - a);
}

// Parse one datagram into feed. Returns false only on a wholly empty datagram.
bool parseDatagram(const char* buf, size_t n, Feed& feed) {
    std::string s(buf, n);
    Maneuver m;
    bool guiding = false;
    bool sawGuiding = false;
    bool haveType = false;
    size_t i = 0;
    while (i < s.size()) {
        size_t end = s.find_first_of(";\n", i);
        if (end == std::string::npos) end = s.size();
        std::string pair = s.substr(i, end - i);
        i = end + 1;
        size_t eq = pair.find('=');
        if (eq == std::string::npos) continue;
        std::string key = trim(pair.substr(0, eq));
        std::string val = trim(pair.substr(eq + 1));
        if (key.empty()) continue;
        switch (key[0]) {
            case 'G': guiding = (atoi(val.c_str()) != 0); sawGuiding = true; break;
            case 'T': m.type = atoi(val.c_str()); haveType = true; break;
            case 'U': m.distanceUnit = atoi(val.c_str()); break;
            case 'M': {
                long long v = atoll(val.c_str());
                if (v >= 0) { m.hasMetres = true; m.metres = v; }
                break;
            }
            case 'D': m.distanceText = val; break;
            case 'R': m.road = val; break;
            case 'C': m.cue = val; break;
            case 'E': { int e = atoi(val.c_str()); if (e >= 0) m.exitNumber = e; break; }
            case 'N': m.secondType = atoi(val.c_str()); break;  // the "then..." maneuver type (Android Auto)
            case 'L': {
                // Lanes left->right, ',' between lanes; each direction a shape digit 0..9, '!' before the one to take.
                evo::kombi::PhoneLane lane;
                bool hl = false;
                for (size_t k = 0; k < val.size(); ++k) {
                    char c = val[k];
                    if (c == ',') { if (!lane.empty()) m.lanes.push_back(lane); lane.clear(); hl = false; }
                    else if (c == '!') { hl = true; }
                    else if (c >= '0' && c <= '9') { lane.push_back(evo::kombi::LaneShape(c - '0', hl)); hl = false; }
                }
                if (!lane.empty()) m.lanes.push_back(lane);
                break;
            }
            default: break;
        }
    }
    if (!sawGuiding && !haveType) return false;
    feed.guiding = sawGuiding ? guiding : true;
    feed.have = haveType;
    feed.man = m;
    feed.at = upSec();
    return true;
}

void markArrow(const std::string& markerFile, bool up, bool force, const Guide& guide, bool& marked) {
    if (up == marked) return;
    if (up) {
        int fd = open(markerFile.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) close(fd);
        g_arrowMayBeUp = 1;
        marked = true;
    } else if (force || guide.lastCancelOk()) {
        unlink(markerFile.c_str());
        g_arrowMayBeUp = 0;
        marked = false;
    }
}

const char* envOr(const char* name, const char* def) {
    const char* v = getenv(name);
    return (v && *v) ? v : def;
}

// KEY=VALUE files, re-read when they change (looked at once a second at most): the iDrive menu's, then the shim's.
class LiveConf {
public:
    LiveConf() : checkedAt_(-10) {
        files_[0].path = envOr("CP_MENU_CONF", "/var/local/data/CarPlayCluster/menu.conf");
        files_[1].path = envOr("CP_CONF", "/var/local/cpshim.conf");
    }
    int get(const char* key, int def) {
        refresh();
        for (int i = 0; i < 2; ++i) {
            int v;
            if (find(files_[i].text, key, &v)) return v;
        }
        const char* e = getenv(key);
        return (e && *e) ? static_cast<int>(strtol(e, 0, 0)) : def;
    }

private:
    struct File {
        std::string path, text;
        time_t mtime;
        off_t size;
        File() : mtime(0), size(-1) {}
    };
    void refresh() {
        const double now = upSec();
        if (now - checkedAt_ < 1.0) return;
        checkedAt_ = now;
        for (int i = 0; i < 2; ++i) {
            File& f = files_[i];
            struct stat st;
            if (stat(f.path.c_str(), &st) != 0) { f.text.clear(); f.mtime = 0; f.size = -1; continue; }
            if (st.st_mtime == f.mtime && st.st_size == f.size) continue;
            int fd = open(f.path.c_str(), O_RDONLY);
            if (fd < 0) continue;
            char buf[2048];
            ssize_t n = read(fd, buf, sizeof(buf) - 1);
            close(fd);
            f.text.assign(buf, n > 0 ? static_cast<size_t>(n) : 0);
            f.mtime = st.st_mtime;
            f.size = st.st_size;
        }
    }
    static bool find(const std::string& t, const char* key, int* out) {
        const size_t kl = strlen(key);
        bool found = false;
        size_t i = 0;
        while (i < t.size()) {
            size_t nl = t.find('\n', i);
            if (nl == std::string::npos) nl = t.size();
            if (nl - i > kl && t.compare(i, kl, key) == 0 && t[i + kl] == '=') {
                *out = static_cast<int>(strtol(t.c_str() + i + kl + 1, 0, 0));
                found = true;  // the last one wins
            }
            i = nl + 1;
        }
        return found;
    }
    File files_[2];
    double checkedAt_;
};

LiveConf* g_conf = 0;  // read by the BMW-guidance thread too (its own reads are serialised below)
pthread_mutex_t g_confMu = PTHREAD_MUTEX_INITIALIZER;
int confInt(const char* key, int def) {
    pthread_mutex_lock(&g_confMu);
    int v = g_conf ? g_conf->get(key, def) : def;
    pthread_mutex_unlock(&g_confMu);
    return v;
}

// Is the BMW navigation guiding? 1 / 0, -1 unknown (no bus or no navigation service): the arrows are then allowed.
volatile int g_bmwGuiding = -1;
const char* const kBmwDest = "com.bmw.navigation.guiding.Guiding.MainInstance";
const char* const kBmwPath = "/com/bmw/navigation/guiding/Guiding/MainInstance";
const char* const kBmwIface = "com.bmw.navigation.guiding.Guiding";
const char* const kBmwMember = "getGuidanceActiveAttribute";

void* bmwWatch(void*) {
    cpdbus::Bus bus(envOr("CP_DBUS_SOCKET", "/tmp/session_bus_socket"));
    int last = -2;
    while (!g_stop) {
        int state = -1;
        if (confInt("CP_YIELD_BMW", 1)) {
            state = bus.callBool(kBmwDest, kBmwPath, kBmwIface, kBmwMember, 0, 1500);
        } else {
            bus.close();
        }
        if (state != last) {
            logf("BMW navigation: %s", state == 1 ? "guiding, CarPlay arrows give way"
                                       : state == 0 ? "not guiding"
                                                    : "state unknown (CarPlay arrows allowed)");
            last = state;
        }
        __atomic_store_n(&g_bmwGuiding, state, __ATOMIC_RELAXED);
        for (int i = 0; i < 8 && !g_stop; ++i) usleep(250000);  // every 2 s
    }
    return 0;
}

// One line for the iDrive menu, rewritten only when it changes (tmpfs).
void writeStatus(const std::string& line) {
    static std::string last;
    if (line == last) return;
    last = line;
    const char* path = "/tmp/carplay-kombi.status";
    std::string tmp = std::string(path) + ".new";
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return;
    std::string l = line + "\n";
    bool ok = write(fd, l.data(), l.size()) == static_cast<ssize_t>(l.size());
    close(fd);
    if (ok) rename(tmp.c_str(), path);
    else unlink(tmp.c_str());
}

// --tap: the shim's live debug lines (it sends them while /tmp/cpshim.tap exists) to stdout. Nothing is written to
// disk; the marker lives in tmpfs and goes when this ends (Ctrl-C, the SSH session closing, CP_TAP_MAX_S).
int runTap(bool raw) {
    const char* marker = "/tmp/cpshim.tap";
    const uint16_t port = static_cast<uint16_t>(atoi(envOr("CP_TAP_PORT", "42043")));
    const double maxS = atof(envOr("CP_TAP_MAX_S", "7200"));
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = onStopSignal;
    sigaction(SIGINT, &sa, 0);
    sigaction(SIGTERM, &sa, 0);
    sigaction(SIGHUP, &sa, 0);
    signal(SIGPIPE, SIG_IGN);
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(port);
    if (fd < 0 || bind(fd, reinterpret_cast<struct sockaddr*>(&a), sizeof(a)) < 0) {
        fprintf(stderr, "tap: bind 127.0.0.1:%u failed: %s (another tap running?)\n", port, strerror(errno));
        return 1;
    }
    struct timeval tv;
    tv.tv_sec = 0;
    tv.tv_usec = 250000;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    int m = open(marker, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (m >= 0) {
        const char* what = raw ? "raw\n" : "on\n";
        if (write(m, what, strlen(what)) < 0) { /* the marker exists: enough */ }
        close(m);
    }
    printf("[tap] listening on 127.0.0.1:%u (%s), marker %s; Ctrl-C to stop\n", port, raw ? "decoded + raw" : "decoded",
           marker);
    fflush(stdout);
    const double start = upSec();
    std::string lastStatus;
    double statusAt = 0;
    while (!g_stop && upSec() - start < maxS) {
        char buf[2048];
        ssize_t n = recv(fd, buf, sizeof(buf), 0);
        if (n > 0) {
            if (fwrite(buf, 1, static_cast<size_t>(n), stdout) != static_cast<size_t>(n)) break;
            if (buf[n - 1] != '\n') fputc('\n', stdout);
        }
        const double now = upSec();
        if (now - statusAt >= 1.0) {  // the service's own state, when it changes
            statusAt = now;
            int s = open("/tmp/carplay-kombi.status", O_RDONLY);
            if (s >= 0) {
                char sb[256];
                ssize_t k = read(s, sb, sizeof(sb) - 1);
                close(s);
                std::string st(sb, k > 0 ? static_cast<size_t>(k) : 0);
                if (st != lastStatus) {
                    lastStatus = st;
                    fprintf(stdout, "[kombi] %s", st.c_str());
                }
            }
        }
        if (fflush(stdout) != 0) break;  // the reader went away
    }
    unlink(marker);
    close(fd);
    return 0;
}

// --sd-list [seconds]: every SOME/IP-SD entry seen on a wired interface (read-only AF_PACKET copy of UDP 30490, the
// same kind of copy the port detection uses), one line each, deduplicated. Shows which services the cluster offers
// (0xB006 guidance; 0xB009 would be the display sink NBT-AAD streams the map to). Needs CAP_NET_RAW.
uint32_t be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) | (static_cast<uint32_t>(p[2]) << 8) | p[3];
}
uint16_t be16(const uint8_t* p) { return static_cast<uint16_t>((p[0] << 8) | p[1]); }

void sdDescribe(const uint8_t* m, size_t total, uint32_t src, std::vector<std::string>& seen) {
    // SOME/IP header 16 bytes, then flags[1] reserved[3] entriesLen[4] entries optionsLen[4] options
    if (total < 16 + 12) return;
    const uint8_t* b = m + 16;
    const size_t n = total - 16;
    const size_t el = be32(b + 4);
    if (el > n - 12) return;
    const uint8_t* entries = b + 8;
    const size_t ol = be32(entries + el);
    if (ol > n - 12 - el) return;
    const uint8_t* options = entries + el + 4;
    std::vector<size_t> at;
    for (size_t o = 0; o + 3 <= ol;) {
        const size_t len = be16(options + o);
        if (len > ol - o - 3) break;
        at.push_back(o);
        o += 3 + len;
    }
    char from[20];
    snprintf(from, sizeof(from), "%u.%u.%u.%u", src >> 24, (src >> 16) & 255, (src >> 8) & 255, src & 255);
    for (size_t e = 0; e + 16 <= el; e += 16) {
        const uint8_t* q = entries + e;
        const char* type = q[0] == 0 ? "find" : q[0] == 1 ? "offer" : q[0] == 6 ? "subscribe" : q[0] == 7 ? "sub-ack" : "?";
        const uint32_t ttl = be32(q + 8) & 0xFFFFFF;
        char line[256];
        int k = snprintf(line, sizeof(line), "%-15s %-9s service 0x%04X instance 0x%04X major %u%s", from, type,
                         be16(q + 4), be16(q + 6), q[8], ttl == 0 ? " (stop)" : "");
        const size_t runs[2][2] = {{q[1], static_cast<size_t>(q[3] >> 4)}, {q[2], static_cast<size_t>(q[3] & 15)}};
        for (int r = 0; r < 2; ++r) {
            for (size_t i = 0; i < runs[r][1]; ++i) {
                const size_t idx = runs[r][0] + i;
                if (idx >= at.size()) break;
                const uint8_t* o = options + at[idx];
                if ((o[2] == 0x04 || o[2] == 0x14) && be16(o) == 9 && k > 0 && k < static_cast<int>(sizeof(line))) {
                    const uint8_t* d = o + 4;
                    k += snprintf(line + k, sizeof(line) - static_cast<size_t>(k), " %s %u.%u.%u.%u:%u",
                                  d[5] == 6 ? "tcp" : d[5] == 17 ? "udp" : "l4?", d[0], d[1], d[2], d[3], be16(d + 6));
                }
            }
        }
        std::string l(line);
        bool dup = false;
        for (size_t i = 0; i < seen.size() && !dup; ++i) dup = seen[i] == l;
        if (!dup) {
            seen.push_back(l);
            printf("%s\n", line);
            fflush(stdout);
        }
    }
}

int runSdList(double seconds) {
    int fd = socket(PF_PACKET, SOCK_DGRAM | SOCK_CLOEXEC, htons(ETH_P_IP));
    if (fd < 0) {
        fprintf(stderr, "sd-list: AF_PACKET: %s\n", strerror(errno));
        return 1;
    }
    printf("[sd-list] listening %g s for SOME/IP-SD (UDP 30490) on wired interfaces\n", seconds);
    fflush(stdout);
    std::vector<std::string> seen;
    const double end = upSec() + seconds;
    while (upSec() < end && !g_stop) {
        struct pollfd p;
        p.fd = fd;
        p.events = POLLIN;
        p.revents = 0;
        if (poll(&p, 1, 250) <= 0) continue;
        uint8_t buf[2048];
        struct sockaddr_ll from;
        socklen_t fl = sizeof(from);
        const ssize_t got = recvfrom(fd, buf, sizeof(buf), MSG_DONTWAIT, reinterpret_cast<struct sockaddr*>(&from), &fl);
        if (got <= 0) continue;
        char ifn[IF_NAMESIZE];
        if (!if_indextoname(static_cast<unsigned>(from.sll_ifindex), ifn) || evo::isWifiInterface(ifn)) continue;
        evo::UdpView u;
        if (!evo::parseIpv4Udp(buf, static_cast<size_t>(got), u) || (u.dport != 30490 && u.sport != 30490)) continue;
        const uint8_t* m = u.data;
        size_t left = u.len;
        while (left >= 16) {
            const size_t total = 8 + static_cast<size_t>(be32(m + 4));
            if (total < 16 || total > left) break;
            if (be16(m) == 0xFFFF && be16(m + 2) == 0x8100) sdDescribe(m, total, u.src, seen);
            m += total;
            left -= total;
        }
    }
    close(fd);
    printf("[sd-list] %u distinct entries\n", static_cast<unsigned>(seen.size()));
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    {
        const char* base = strrchr(argv[0], '/');
        base = base ? base + 1 : argv[0];
        const bool tapName = strcmp(base, "cptap") == 0;  // run through a symlink: not the singleton pidof finds
        if (argc > 1 && strcmp(argv[1], "--sd-list") == 0) {
            signal(SIGINT, onStopSignal);
            signal(SIGTERM, onStopSignal);
            return runSdList(argc > 2 ? atof(argv[2]) : 20.0);
        }
        if (tapName || (argc > 1 && strcmp(argv[1], "--tap") == 0)) {
            const int ai = tapName ? 1 : 2;
            return runTap(argc > ai && strcmp(argv[ai], "raw") == 0);
        }
    }
    // Config (env, overridable; defaults are the car's).
    std::string clusterAddr = envOr("CP_KOMBI_ADDR", "160.48.199.96");
    uint16_t clusterPort = static_cast<uint16_t>(atoi(envOr("CP_KOMBI_PORT", "30502")));
    uint16_t udpPort = static_cast<uint16_t>(atoi(envOr("CP_UDP_PORT", "42042")));
    uint32_t handle = static_cast<uint32_t>(strtoul(envOr("CP_HANDLE", "200"), 0, 0));  // 0xC8
    std::string markerFile = envOr("CP_MARKER", "/var/volatile/tmp/carplay-kombi.shown");
    bool single = atoi(envOr("CP_SINGLE", "0")) != 0;
    bool hideBar = atoi(envOr("CP_HIDE_BAR", "0")) != 0;
    double staleS = atof(envOr("CP_STALE_S", "5"));
    double graceS = atof(envOr("CP_GRACE_S", "8"));
    const bool useSd = atoi(envOr("CP_SD", "1")) != 0;
    const double offerWaitS = atof(envOr("CP_OFFER_WAIT_S", "10"));
    LiveConf conf;
    g_conf = &conf;

    RouteGraph graph(handle, hideBar ? 255 : RouteGraph::kTemplateBar, single);
    ClusterLink link(clusterAddr, clusterPort);
    LinkOutput output(link, graph);
    GuideSettings gs;  // defaults
    gs.hideBar = hideBar;
    gs.staleS = staleS;
    gs.graceS = graceS;
    gs.lanes = atoi(envOr("CP_LANES", "1")) != 0;  // render the phone's lane row (L= datagram)
    gs.hideSecond = true;  // a datagram without N=: no "then..." arrow (the template's would point anywhere)
    Guide guide(graph, output, gs);

    link.armEmergencyCancel(graph);

    // Signals: fatal -> emergency cancel then default; term/int -> clean stop.
    struct sigaction fa;
    memset(&fa, 0, sizeof(fa));
    fa.sa_handler = onFatalSignal;
    sigaction(SIGSEGV, &fa, 0);
    sigaction(SIGABRT, &fa, 0);
    sigaction(SIGFPE, &fa, 0);
    sigaction(SIGILL, &fa, 0);
    sigaction(SIGBUS, &fa, 0);
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = onStopSignal;
    sigaction(SIGINT, &sa, 0);
    sigaction(SIGTERM, &sa, 0);
    signal(SIGPIPE, SIG_IGN);

    // UDP feed socket on loopback.
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) { logf("socket() failed: %s", strerror(errno)); return 1; }
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(udpPort);
    if (bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
        logf("bind 127.0.0.1:%u failed: %s", udpPort, strerror(errno));
        return 1;
    }
    struct timeval tv;
    tv.tv_sec = 0;
    tv.tv_usec = static_cast<int>(kTickS * 1e6);
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    // The guidance service's port as the cluster announces it, before anything is sent (the cancel included).
    evo::kombi::OfferTap offers(clusterAddr);
    bool offersOpen = false;
    std::string portFrom = "configured";
    if (useSd) {
        offersOpen = offers.open();
        if (!offersOpen) {
            portFrom = "configured, the announcements can't be read: " + offers.unreadable();
        } else {
            const double end = upSec() + offerWaitS;
            uint16_t announced = 0;
            do {
                announced = offers.offeredPort(250);
            } while (!announced && upSec() < end && !g_stop);
            if (announced) {
                clusterPort = announced;
                link.setPort(announced);
                link.armEmergencyCancel(graph);
                portFrom = "announced by the cluster";
            } else {
                char w[64];
                snprintf(w, sizeof(w), "configured, no announcement in %g s", offerWaitS);
                portFrom = w;
            }
        }
    }

    logf("route graph: %s; KOMBI %s:%u (%s) handle 0x%X; UDP feed 127.0.0.1:%u; marker %s",
         single ? "next maneuver only" : "whole captured route", clusterAddr.c_str(),
         static_cast<unsigned>(clusterPort), portFrom.c_str(), handle, udpPort, markerFile.c_str());

    pthread_t watcher;
    const bool watching = pthread_create(&watcher, 0, bmwWatch, 0) == 0;
    if (!watching) logf("no BMW-guidance watcher thread: the arrows never give way");

    bool marked = false;
    // An arrow left up by a killed run: one cancel on start.
    if (access(markerFile.c_str(), F_OK) == 0) {
        std::string why;
        bool ok = link.cancel(graph, 0.0, kCancelPauseS, &quittingCb, 0, &why);
        logf("arrow possibly left by a previous run: cancel %s%s", ok ? "OK" : "FAILED ", ok ? "" : why.c_str());
        if (ok) unlink(markerFile.c_str());
        else g_arrowMayBeUp = 1;
    }

    Feed feed;
    bool offUntilReset = false;
    double retryAt = 0;
    int linkFailures = 0;

    while (!g_stop) {
        char buf[2048];
        struct sockaddr_in from;
        socklen_t flen = sizeof(from);
        ssize_t n = recvfrom(fd, buf, sizeof(buf) - 1, 0, reinterpret_cast<struct sockaddr*>(&from), &flen);
        if (n > 0) {
            buf[n] = '\0';
            Feed f = feed;
            if (parseDatagram(buf, static_cast<size_t>(n), f)) feed = f;
        }
        const double now = upSec();

        if (offersOpen) {  // a later announcement (the cluster restarted on another port): later connections use it
            const uint16_t announced = offers.offeredPort(0);
            if (announced && announced != link.port()) {
                logf("the cluster now announces port %u (was %u)", static_cast<unsigned>(announced),
                     static_cast<unsigned>(link.port()));
                link.setPort(announced);
                link.armEmergencyCancel(graph);
            }
        }
        const bool arrowsOn = confInt("CP_ARROWS", 1) != 0;
        const int bmw = __atomic_load_n(&g_bmwGuiding, __ATOMIC_RELAXED);
        {
            char st[160];
            snprintf(st, sizeof(st), "arrows=%s port=%u%s bmw=%s guiding=%d shown=%d", arrowsOn ? "on" : "off",
                     static_cast<unsigned>(link.port()), portFrom.compare(0, 9, "announced") == 0 ? "(sd)" : "",
                     bmw == 1 ? "guiding" : bmw == 0 ? "idle" : "unknown", feed.guiding ? 1 : 0,
                     guide.showing() ? 1 : 0);
            writeStatus(st);
        }
        if (bmw == 1) {  // the BMW navigation guides: its graph replaces ours, no cancel (as EntryNav2-AA)
            guide.yieldToFactory();
            markArrow(markerFile, false, true, guide, marked);
            continue;
        }

        if (offUntilReset) {
            if (!feed.guiding) {
                offUntilReset = false;
                retryAt = 0;
                linkFailures = 0;
                guide.resumeAfterStop();
            } else {
                markArrow(markerFile, guide.showing() || guide.sentAny(), false, guide, marked);
                continue;
            }
        }
        if (now < retryAt) {
            markArrow(markerFile, guide.showing() || guide.sentAny(), false, guide, marked);
            continue;
        }

        const Maneuver* shown = 0;
        const char* why = "guidance ended";
        if (!arrowsOn) {
            why = "arrows off in the iDrive menu";
        } else if (feed.guiding && feed.have) {
            if (now - feed.at > graceS) {
                why = "no maneuver update";
            } else if (now - feed.at > staleS) {
                why = "navigation status frozen";
            } else {
                shown = &feed.man;
            }
        }
        guide.step(shown, now, why);
        if (guide.showing()) linkFailures = 0;

        if (guide.stopped() == Guide::kStoppedRefused) {
            logf("the KOMBI rejected a frame: arrows off until guidance restarts (wrong instance handle on this car?)");
            offUntilReset = true;
            guide.resumeAfterStop();
        } else if (guide.stopped() == Guide::kStoppedLink) {
            guide.resumeAfterStop();
            if (++linkFailures >= kLinkTries) {
                logf("no KOMBI at %s:%u after %d tries: arrows off until guidance restarts", clusterAddr.c_str(),
                     static_cast<unsigned>(link.port()), linkFailures);
                offUntilReset = true;
            } else {
                logf("KOMBI link failed: retrying in %.0f s", kRetryLinkS);
                retryAt = now + kRetryLinkS;
            }
        }
        markArrow(markerFile, guide.showing() || guide.sentAny(), false, guide, marked);
    }

    logf("stopping: clearing the arrow");
    link.setTimeoutMs(kExitTimeoutMs);
    if (guide.showing() || guide.sentAny()) guide.clear("carplay-kombi exiting");
    markArrow(markerFile, false, false, guide, marked);
    close(fd);
    if (watching) pthread_join(watcher, 0);
    g_conf = 0;
    return 0;
}
