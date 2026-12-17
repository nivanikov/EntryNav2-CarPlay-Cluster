// libCarPlayCluster.so -- an iDrive settings page for the CarPlay arrows on the EntryNav2 instrument cluster.
//
// Runs inside HmiMain3D as an RHMI PluginApp (one page of checkboxes + two status rows). It only reads and writes
// small files: the settings go to /var/local/data/CarPlayCluster/menu.conf (KEY=0|1; the shim inside CARPLAY and
// carplay-kombi re-read it within a second), the status comes from /tmp/carplay-kombi.status (tmpfs, written by
// carplay-kombi). No sockets, no D-Bus, no polling unless the page is on screen.
//
// Copyright (c) 2026 nivanikov
// Required Notice: Copyright (c) 2026 cerary (https://github.com/cerary/mini-entrynav2-carplay-hud)
//   The PluginApp lifecycle (vtable patch, stand-in Runnable, handlers before the base onInit, no updateModel inside
//   onInit, crash guard) follows cerary's car-verified plugin-app/src/carplay_hud_app.cpp and MGD4096's Gauge App
//   notes. PolyForm Noncommercial 1.0.0.
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include <dirent.h>
#include <dlfcn.h>
#include <new>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysinfo.h>
#include <time.h>
#include <unistd.h>

#include "bmw_framework.hpp"

#define CPC_VERSION "1.0 EntryNav2"
#ifndef CPC_DATA_DIR
#define CPC_DATA_DIR "/var/local/data/CarPlayCluster"
#endif
#ifndef CPC_PLUGIN_DIR
#define CPC_PLUGIN_DIR "/opt/hmi/data/ro/Plugins/CarPlayCluster"
#endif

namespace cpc {

// ---- ids, shared with tools/make_resources.py ----
enum { kStateMain = 10 };
enum { kActRefresh = 241, kActReset = 243 };
enum { kModelPort = 501, kModelKombiState = 510, kModelBmwState = 511 };
enum {
    kTidKombiShown = 30, kTidKombiIdle = 31, kTidKombiDown = 32, kTidKombiOff = 33,
    kTidBmwGuiding = 40, kTidBmwIdle = 41, kTidBmwUnknown = 42, kTidBmwYieldOff = 43
};

struct Setting {
    const char* key;
    int def;
    unsigned action;  // raAction of its checkbox
    unsigned model;   // raBoolModel of its checkbox
};
const Setting kSettings[] = {
    {"CP_ARROWS", 1, 201, 301},        // arrows on the cluster at all (carplay-kombi)
    {"CP_THEN", 1, 202, 302},          // the "then..." arrow (shim)
    {"CP_LANES", 1, 203, 303},         // the lane row (shim)
    {"CP_LANE_MIRROR", 0, 204, 304},   // lane angles mirrored (shim)
    {"CP_LANE_REVERSE", 0, 205, 305},  // lane order reversed (shim)
    {"CP_EXIT_ANGLE", 1, 206, 306},    // slight / sharp turns from the exit angle (shim)
    {"CP_YIELD_BMW", 1, 207, 307},     // give way to the BMW navigation (carplay-kombi)
};
const int kSettingCount = sizeof(kSettings) / sizeof(kSettings[0]);

const int kCrashGuardMax = 3;
const long kStableAfterS = 120;
const long kLogMaxBytes = 64L * 1024L;

// Seconds since boot. sysinfo, not clock_gettime: a newer toolchain binds that to GLIBC_2.17, the head unit has 2.15.
inline long monoSec() {
    struct sysinfo si;
    if (sysinfo(&si) == 0) return static_cast<long>(si.uptime);
    return static_cast<long>(time(NULL));
}
inline bool fileExists(const char* p) {
    struct stat st;
    return p && stat(p, &st) == 0;
}
inline void ensureDir(const char* dir) {
    mkdir("/var/local/data", 0755);
    mkdir(dir, 0755);
}
inline void hlog(const char* dir, const char* fmt, ...) {
    char path[256];
    snprintf(path, sizeof(path), "%s/app.log", dir);
    struct stat st;
    if (stat(path, &st) == 0 && st.st_size > kLogMaxBytes) {
        char old[256];
        snprintf(old, sizeof(old), "%s/app.old.log", dir);
        rename(path, old);
    }
    FILE* f = fopen(path, "a");
    if (!f) return;
    fprintf(f, "[%ld] ", monoSec());
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}
inline bool readSmallFile(const char* path, char* buf, size_t cap) {
    buf[0] = '\0';
    FILE* f = fopen(path, "r");
    if (!f) return false;
    size_t n = fread(buf, 1, cap - 1, f);
    fclose(f);
    buf[n] = '\0';
    return true;
}
inline bool writeFileAtomically(const char* path, const char* text) {
    char tmp[300];
    snprintf(tmp, sizeof(tmp), "%s.new", path);
    FILE* f = fopen(tmp, "w");
    if (!f) return false;
    bool ok = fputs(text, f) >= 0 && fflush(f) == 0;
    if (ok) fsync(fileno(f));  // power goes without warning
    fclose(f);
    if (!ok || rename(tmp, path) != 0) {
        unlink(tmp);
        return false;
    }
    chmod(path, 0644);
    return true;
}
// KEY=<int> from a conf text; the last line wins. False when absent.
inline bool confFind(const char* text, const char* key, int* out) {
    const size_t kl = strlen(key);
    bool found = false;
    const char* p = text;
    while (p && *p) {
        const char* nl = strchr(p, '\n');
        const size_t ll = nl ? static_cast<size_t>(nl - p) : strlen(p);
        if (ll > kl && strncmp(p, key, kl) == 0 && p[kl] == '=') {
            *out = static_cast<int>(strtol(p + kl + 1, NULL, 0));
            found = true;
        }
        p = nl ? nl + 1 : NULL;
    }
    return found;
}
// "key=value" from carplay-kombi's status line ("arrows=on port=30502(sd) bmw=idle guiding=1 shown=0").
inline bool statusField(const char* line, const char* key, char* out, size_t cap) {
    const size_t kl = strlen(key);
    for (const char* p = line; p && *p;) {
        while (*p == ' ') ++p;
        const char* end = p;
        while (*end && *end != ' ' && *end != '\n') ++end;
        if (static_cast<size_t>(end - p) > kl && strncmp(p, key, kl) == 0 && p[kl] == '=') {
            size_t n = static_cast<size_t>(end - p) - kl - 1;
            if (n >= cap) n = cap - 1;
            memcpy(out, p + kl + 1, n);
            out[n] = '\0';
            return true;
        }
        p = *end ? end + 1 : end;
    }
    out[0] = '\0';
    return false;
}

struct ModelSink {
    void* ctx;
    void (*setBool)(void* ctx, unsigned modelId, bool value);
    void (*setTextId)(void* ctx, unsigned modelId, unsigned textId);
    void (*setData)(void* ctx, unsigned modelId, const char* ascii);
};

// The page's logic, apart from bmw::PluginApp so a host test runs every path.
class Controller {
public:
    int values[kSettingCount];
    bool dirty;
    bool focused;
    long initAt;
    bool stableMarked;
    char dataDir[160];
    char menuConf[200];
    char baseConf[200];
    char statusPath[200];
    char procDir[64];

    bool cacheValid;
    bool cachedBool[kSettingCount];
    unsigned cachedKombi, cachedBmw;
    char cachedPort[48];

    Controller() {
        setPaths(CPC_DATA_DIR, "/var/local/cpshim.conf", "/tmp/carplay-kombi.status", "/proc");
        for (int i = 0; i < kSettingCount; ++i) values[i] = kSettings[i].def;
        dirty = false;
        focused = false;
        initAt = -1;
        stableMarked = false;
        invalidate();
    }
    void setPaths(const char* data, const char* base, const char* status, const char* proc) {
        snprintf(dataDir, sizeof(dataDir), "%s", data);
        snprintf(menuConf, sizeof(menuConf), "%s/menu.conf", data);
        snprintf(baseConf, sizeof(baseConf), "%s", base);
        snprintf(statusPath, sizeof(statusPath), "%s", status);
        snprintf(procDir, sizeof(procDir), "%s", proc);
    }
    void invalidate() {
        cacheValid = false;
        cachedKombi = cachedBmw = 0;
        cachedPort[0] = '\0';
    }

    // Defaults, then the shim's conf (so a value set there by hand shows), then our own.
    void load() {
        char base[2048], menu[1024];
        readSmallFile(baseConf, base, sizeof(base));
        readSmallFile(menuConf, menu, sizeof(menu));
        for (int i = 0; i < kSettingCount; ++i) {
            int v = kSettings[i].def;
            confFind(base, kSettings[i].key, &v);
            confFind(menu, kSettings[i].key, &v);
            values[i] = v ? 1 : 0;
        }
        dirty = false;
        initAt = monoSec();
        stableMarked = false;
        invalidate();
    }
    bool save() {
        if (!dirty) return true;
        char text[512];
        int n = snprintf(text, sizeof(text), "# CarPlay cluster settings from the iDrive menu (wins over cpshim.conf)\n");
        for (int i = 0; i < kSettingCount && n > 0 && n < static_cast<int>(sizeof(text)); ++i)
            n += snprintf(text + n, sizeof(text) - static_cast<size_t>(n), "%s=%d\n", kSettings[i].key, values[i]);
        ensureDir(dataDir);
        if (!writeFileAtomically(menuConf, text)) return false;
        dirty = false;
        return true;
    }

    bool kombiRunning() const {
        DIR* d = opendir(procDir);
        if (!d) return false;
        bool found = false;
        struct dirent* e;
        while (!found && (e = readdir(d)) != NULL) {
            if (e->d_name[0] < '1' || e->d_name[0] > '9') continue;
            char p[128], comm[32];
            snprintf(p, sizeof(p), "%s/%s/comm", procDir, e->d_name);
            if (readSmallFile(p, comm, sizeof(comm)) && strncmp(comm, "carplay-kombi", 13) == 0 &&
                (comm[13] == '\n' || comm[13] == '\0'))
                found = true;
        }
        closedir(d);
        return found;
    }

    // Status rows: the service's state, the BMW navigation's, and the cluster port (ASCII).
    void status(unsigned* kombiTid, unsigned* bmwTid, char* port, size_t cap) const {
        char line[256], v[48];
        const bool running = kombiRunning();
        const bool have = running && readSmallFile(statusPath, line, sizeof(line));
        if (!running) *kombiTid = kTidKombiDown;
        else if (!values[0]) *kombiTid = kTidKombiOff;
        else *kombiTid = (have && statusField(line, "shown", v, sizeof(v)) && v[0] == '1') ? kTidKombiShown
                                                                                            : kTidKombiIdle;
        if (!values[6]) *bmwTid = kTidBmwYieldOff;
        else if (!have || !statusField(line, "bmw", v, sizeof(v))) *bmwTid = kTidBmwUnknown;
        else if (strcmp(v, "guiding") == 0) *bmwTid = kTidBmwGuiding;
        else if (strcmp(v, "idle") == 0) *bmwTid = kTidBmwIdle;
        else *bmwTid = kTidBmwUnknown;
        if (have && statusField(line, "port", v, sizeof(v))) {
            char num[16];
            size_t k = 0;
            while (v[k] >= '0' && v[k] <= '9' && k + 1 < sizeof(num)) { num[k] = v[k]; ++k; }
            num[k] = '\0';
            snprintf(port, cap, "KOMBI :%s%s", num, strstr(v, "(sd)") ? " (SOME/IP-SD)" : "");
        } else {
            snprintf(port, cap, "KOMBI: -");
        }
    }

    // Returns the next timer delay in ms (0: none).
    unsigned nextDelayMs() const {
        if (dirty) return 300;
        if (focused) return 2000;
        return 0;
    }

    void onFocus(bool on, const ModelSink& sink) {
        focused = on;
        if (on) pushModels(sink);
    }

    bool handleAction(unsigned action, const ModelSink& sink) {
        for (int i = 0; i < kSettingCount; ++i) {
            if (kSettings[i].action == action) {
                values[i] = values[i] ? 0 : 1;
                dirty = true;
                pushModels(sink);
                return true;
            }
        }
        if (action == kActRefresh) {
            invalidate();
            pushModels(sink);
            return true;
        }
        if (action == kActReset) {
            for (int i = 0; i < kSettingCount; ++i) values[i] = kSettings[i].def;
            dirty = true;
            pushModels(sink);
            return true;
        }
        return false;
    }

    void pushModels(const ModelSink& sink) {
        if (!sink.setBool || !sink.setTextId || !sink.setData) return;
        for (int i = 0; i < kSettingCount; ++i) {
            const bool v = values[i] != 0;
            if (!cacheValid || cachedBool[i] != v) {
                cachedBool[i] = v;
                sink.setBool(sink.ctx, kSettings[i].model, v);
            }
        }
        unsigned k = 0, b = 0;
        char port[48];
        status(&k, &b, port, sizeof(port));
        if (!cacheValid || cachedKombi != k) { cachedKombi = k; sink.setTextId(sink.ctx, kModelKombiState, k); }
        if (!cacheValid || cachedBmw != b) { cachedBmw = b; sink.setTextId(sink.ctx, kModelBmwState, b); }
        if (!cacheValid || strcmp(cachedPort, port) != 0) {
            snprintf(cachedPort, sizeof(cachedPort), "%s", port);
            sink.setData(sink.ctx, kModelPort, port);
        }
        cacheValid = true;
    }

    void markStableIfDue() {
        if (stableMarked || initAt < 0 || monoSec() - initAt < kStableAfterS) return;
        char p[220];
        snprintf(p, sizeof(p), "%s/app-guard", dataDir);
        unlink(p);
        stableMarked = true;
    }
    // 3 HMI starts without 120 s of stable running: the plugin stays off (HmiMain3D itself is untouched).
    bool crashGuardAllows() {
        char p[220], buf[32];
        snprintf(p, sizeof(p), "%s/app-guard", dataDir);
        int fails = readSmallFile(p, buf, sizeof(buf)) ? atoi(buf) : 0;
        if (fails < 0) fails = 0;
        if (fails >= kCrashGuardMax) return false;
        snprintf(buf, sizeof(buf), "%d\n", fails + 1);
        ensureDir(dataDir);
        writeFileAtomically(p, buf);
        return true;
    }
};

#ifndef CPC_HOST_TEST
namespace {

pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
bmw::PluginApp* g_app = NULL;
Controller g_ctl;
bool g_workArmed = false;

struct StandInRunnable { void** vptr; };
void runnableNoop(void*) {}
void initRunnable(StandInRunnable& r, void** vtbl, void (*run)(void*)) {
    void** base = reinterpret_cast<void**>(dlsym(RTLD_DEFAULT, "_ZTVN3bmw8RunnableE"));
    if (base) memcpy(vtbl, base, 5 * sizeof(void*));
    else { vtbl[0] = NULL; vtbl[1] = NULL; }
    vtbl[2] = reinterpret_cast<void*>(&runnableNoop);
    vtbl[3] = reinterpret_cast<void*>(&runnableNoop);
    vtbl[4] = reinterpret_cast<void*>(run);
    r.vptr = vtbl + 2;
}
StandInRunnable g_workRunnable;
void* g_workVtbl[5];
StandInRunnable g_stableRunnable;
void* g_stableVtbl[5];
void* g_vtbl[2 + kVtblSlots];

void sinkSetBool(void* ctx, unsigned id, bool v) { static_cast<bmw::PluginApp*>(ctx)->updateModel(id, v); }
void sinkSetTextId(void* ctx, unsigned id, unsigned tid) {
    static_cast<bmw::PluginApp*>(ctx)->updateModel(id, bmw::TextID(tid));
}
void sinkSetData(void* ctx, unsigned id, const char* ascii) {
    unsigned short u16[64];
    size_t n = 0;
    for (const char* p = ascii ? ascii : ""; *p && n + 1 < sizeof(u16) / sizeof(u16[0]); ++p)
        u16[n++] = static_cast<unsigned char>(*p);
    u16[n] = 0;
    bmw::BasicString<unsigned short> ws(u16);
    static_cast<bmw::PluginApp*>(ctx)->updateModel(id, ws);
}
ModelSink sinkOf(bmw::PluginApp* app) {
    ModelSink s;
    s.ctx = app;
    s.setBool = &sinkSetBool;
    s.setTextId = &sinkSetTextId;
    s.setData = &sinkSetData;
    return s;
}

void armLocked(bmw::PluginApp* app, unsigned ms) {
    if (!app || ms == 0 || g_workArmed) return;
    g_workArmed = true;
    app->post(reinterpret_cast<bmw::Runnable*>(&g_workRunnable), ms);
}

void workRun(void*) {
    bmw::PluginApp* app = g_app;
    if (!app) return;
    pthread_mutex_lock(&g_mu);
    g_workArmed = false;
    if (g_ctl.dirty && !g_ctl.save()) hlog(CPC_DATA_DIR, "could not write %s", g_ctl.menuConf);
    if (!g_ctl.cacheValid || g_ctl.focused) g_ctl.pushModels(sinkOf(app));
    armLocked(app, g_ctl.nextDelayMs());
    pthread_mutex_unlock(&g_mu);
}
void stableRun(void*) {
    pthread_mutex_lock(&g_mu);
    g_ctl.markStableIfDue();
    pthread_mutex_unlock(&g_mu);
}

template <unsigned Action>
bool onAction(void* ctx, const bmw::Parcel&) {
    bmw::PluginApp* app = static_cast<bmw::PluginApp*>(ctx);
    if (!app) return false;
    pthread_mutex_lock(&g_mu);
    const bool ok = g_ctl.handleAction(Action, sinkOf(app));
    armLocked(app, g_ctl.nextDelayMs());
    pthread_mutex_unlock(&g_mu);
    return ok;
}
bool onMainFocus(void* ctx, const bmw::Parcel& parcel) {
    bmw::PluginApp* app = static_cast<bmw::PluginApp*>(ctx);
    if (!app) return false;
    bool focused = false;
    parcel.readBool(focused);
    pthread_mutex_lock(&g_mu);
    g_ctl.onFocus(focused, sinkOf(app));
    armLocked(app, g_ctl.nextDelayMs());
    pthread_mutex_unlock(&g_mu);
    return true;
}

typedef bool (*Stub)(void*, const bmw::Parcel&);
void reg(bmw::PluginApp* app, unsigned action, Stub stub) {
    bmw::ActionDelegate d;
    d.object = app;
    d.stub = stub;
    app->addHandler(action, d);
}

bool appOnInit(bmw::PluginApp* self) {
    g_app = self;
    // Every handler before the base onInit (car-verified order).
    reg(self, 201, &onAction<201>);
    reg(self, 202, &onAction<202>);
    reg(self, 203, &onAction<203>);
    reg(self, 204, &onAction<204>);
    reg(self, 205, &onAction<205>);
    reg(self, 206, &onAction<206>);
    reg(self, 207, &onAction<207>);
    reg(self, kActRefresh, &onAction<kActRefresh>);
    reg(self, kActReset, &onAction<kActReset>);
    bmw::ActionDelegate focus;
    focus.object = self;
    focus.stub = &onMainFocus;
    self->addHandler(kStateMain, 1, focus);  // event 1: the state got / lost focus

    const bool ok = self->onInit();
    // Never updateModel() inside onInit: the first push 1.5 s later.
    pthread_mutex_lock(&g_mu);
    g_ctl.load();
    g_workArmed = false;
    initRunnable(g_workRunnable, g_workVtbl, &workRun);
    initRunnable(g_stableRunnable, g_stableVtbl, &stableRun);
    armLocked(self, 1500);
    self->post(reinterpret_cast<bmw::Runnable*>(&g_stableRunnable), static_cast<unsigned>(kStableAfterS * 1000L));
    pthread_mutex_unlock(&g_mu);
    hlog(CPC_DATA_DIR, "onInit ok=%d v%s", ok ? 1 : 0, CPC_VERSION);
    return ok;
}
void appOnError(bmw::PluginApp*, unsigned code, const bmw::BasicString<char>& text) {
    const char* s = text.raw();
    hlog(CPC_DATA_DIR, "onError %u: %s", code, s ? s : "(null)");
}
void appOnFinalize(bmw::PluginApp* self) {
    hlog(CPC_DATA_DIR, "onFinalize");
    pthread_mutex_lock(&g_mu);
    g_app = NULL;
    g_workArmed = false;
    g_ctl.save();
    pthread_mutex_unlock(&g_mu);
    self->onFinalize();
}

bmw::PluginApp* createApp(bmw::IDispatcher& dispatcher, const char* name, const bmw::Bundle& params,
                          const bmw::Bundle& config) {
    ensureDir(CPC_DATA_DIR);
    hlog(CPC_DATA_DIR, "create(%s) v%s", name ? name : "(null)", CPC_VERSION);
    if (fileExists(CPC_DATA_DIR "/app.disable") || fileExists(CPC_PLUGIN_DIR "/app.disable")) {
        hlog(CPC_DATA_DIR, "off: app.disable");
        return NULL;
    }
    if (g_app) return NULL;
    if (!g_ctl.crashGuardAllows()) {
        hlog(CPC_DATA_DIR, "crash guard: %d starts without %lds of stable running, staying off", kCrashGuardMax,
             kStableAfterS);
        return NULL;
    }
    void* mem = ::operator new(bmw::kPluginAppStorage);
    memset(mem, 0, bmw::kPluginAppStorage);
    bmw::PluginApp* app = new (mem) bmw::PluginApp(dispatcher, bmw::BasicString<char>(name ? name : "CarPlayCluster"),
                                                   1, 0, bmw::RHMI_INTERFACE_VERSION_1, params, config);
    void** base = *reinterpret_cast<void***>(app);
    memcpy(g_vtbl, base - 2, sizeof(g_vtbl));
    g_vtbl[2 + kSlotOnInit] = reinterpret_cast<void*>(&appOnInit);
    g_vtbl[2 + kSlotOnError] = reinterpret_cast<void*>(&appOnError);
    g_vtbl[2 + kSlotOnFinalize] = reinterpret_cast<void*>(&appOnFinalize);
    *reinterpret_cast<void***>(app) = g_vtbl + 2;
    g_app = app;
    return app;
}
void destroyApp(void* app) {
    hlog(CPC_DATA_DIR, "destroy");
    if (!app) return;
    if (app == g_app) g_app = NULL;
    void** vt = *reinterpret_cast<void***>(app);
    reinterpret_cast<void (*)(void*)>(vt[1])(app);  // the deleting destructor
}

}  // namespace
#endif  // CPC_HOST_TEST

}  // namespace cpc

#ifndef CPC_HOST_TEST
extern "C" {
struct CpcPluginAppInfo {
    uint16_t versionMajor;
    uint16_t versionMinor;
    const char* name;
    const char* vendor;
    uint32_t rhmiInterfaceVersion;
    bmw::PluginApp* (*create)(bmw::IDispatcher&, const char*, const bmw::Bundle&, const bmw::Bundle&);
    void (*destroy)(void*);
};
__attribute__((visibility("default"))) CpcPluginAppInfo pluginAppInfo = {
    1, 0, "CarPlay cluster", "nivanikov", 1, &cpc::createApp, &cpc::destroyApp};
}
#endif
