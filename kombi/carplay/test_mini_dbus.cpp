// Host test of mini_dbus: message building/parsing always; with TEST_DBUS_SOCKET=<path of a dbus-daemon's unix
// socket>, live calls against it too (NameHasOwner answers a boolean, as the BMW getter does).
// Copyright (c) 2026 nivanikov
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "mini_dbus.hpp"

static int g_pass = 0, g_fail = 0;
#define CHECK(c, msg) do { if (c) { ++g_pass; } else { ++g_fail; printf("FAIL: %s\n", msg); } } while (0)

int main() {
    using namespace cpdbus;
    std::vector<uint8_t> m = methodCall(7, "a.b", "/a/b", "a.b.C", "getX", 0);
    CHECK(messageSize(&m[0], m.size()) == static_cast<long>(m.size()), "size of a call without arg");
    CHECK(m.size() % 8 == 0, "call without body ends 8-aligned");
    Reply r;
    CHECK(parseMessage(&m[0], m.size(), &r) && r.type == 1 && r.signature.empty() && r.bodyLen == 0,
          "parse own call");
    std::vector<uint8_t> a = methodCall(8, "a.b", "/a/b", "a.b.C", "has", "xyz");
    CHECK(parseMessage(&a[0], a.size(), &r) && r.signature == "s" && r.bodyLen == 8, "parse call with string arg");
    CHECK(messageSize(&a[0], 10) == 0, "short buffer: size unknown yet");
    std::vector<uint8_t> bad(a);
    bad[0] = 'x';
    CHECK(messageSize(&bad[0], bad.size()) == -1, "bad endianness byte");
    std::vector<uint8_t> cut(a.begin(), a.end() - 1);
    CHECK(!parseMessage(&cut[0], cut.size(), &r), "cut message refused");

    // A hand-made METHOD_RETURN 'b' true, reply to serial 5.
    const uint8_t ret[] = {'l', 2, 1, 1, 4, 0, 0, 0, 9, 0, 0, 0, 0x1b, 0, 0, 0,
                           5, 1, 'u', 0, 5, 0, 0, 0,
                           8, 1, 'g', 0, 1, 'b', 0, 0,
                           7, 1, 's', 0, 2, 0, 0, 0, ':', '1', 0, 0, 0, 0, 0, 0,
                           1, 0, 0, 0};
    // fields length: 8 + 7 (+1 pad) + 11 = 27 (0x1b); header padded to 48; body 4.
    CHECK(messageSize(ret, sizeof(ret)) == static_cast<long>(sizeof(ret)), "return size");
    CHECK(parseMessage(ret, sizeof(ret), &r) && r.type == 2 && r.replySerial == 5 && replyBool(r) == 1,
          "return b=true");
    uint8_t ret0[sizeof(ret)];
    memcpy(ret0, ret, sizeof(ret));
    ret0[sizeof(ret) - 4] = 0;
    CHECK(parseMessage(ret0, sizeof(ret0), &r) && replyBool(r) == 0, "return b=false");

    const char* sock = getenv("TEST_DBUS_SOCKET");
    if (sock && *sock) {
        Bus bus(sock);
        CHECK(bus.callBool("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameHasOwner",
                           "org.freedesktop.DBus", 1500) == 1, "live: the bus owns its name");
        CHECK(bus.callBool("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameHasOwner",
                           "no.such.Name", 1500) == 0, "live: no owner of a made-up name");
        CHECK(bus.callBool("com.bmw.navigation.guiding.Guiding.MainInstance",
                           "/com/bmw/navigation/guiding/Guiding/MainInstance", "com.bmw.navigation.guiding.Guiding",
                           "getGuidanceActiveAttribute", 0, 1500) == -1, "live: absent service -> -1");
        CHECK(bus.callBool("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameHasOwner",
                           "org.freedesktop.DBus", 1500) == 1, "live: the connection survives an error reply");
        Bus none("/nonexistent/socket");
        CHECK(none.callBool("a.b", "/a", "a.b", "x", 0, 300) == -1, "live: no bus -> -1");
    } else {
        printf("(no TEST_DBUS_SOCKET: live calls skipped)\n");
    }
    printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
