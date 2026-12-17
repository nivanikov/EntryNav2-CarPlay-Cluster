// A minimal D-Bus client: one method call that answers a boolean, on a unix-socket bus. No libdbus, so carplay-kombi
// stays one static binary. Enough for "is the BMW navigation guiding?" (getGuidanceActiveAttribute, as EntryNav2-AA's
// evo_bmw_guidance asks it through libdbus).
// Copyright (c) 2026 nivanikov
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef CARPLAY_MINI_DBUS_HPP
#define CARPLAY_MINI_DBUS_HPP

#include <stddef.h>
#include <stdint.h>

#include <string>
#include <vector>

namespace cpdbus {

// Message building/reading, no I/O (host-tested).
// A method call; arg: one string argument, or null for none. Little-endian, serial as given.
std::vector<uint8_t> methodCall(uint32_t serial, const char* dest, const char* path, const char* iface,
                                const char* member, const char* arg = 0);
// Bytes of the whole message at buf (header + padding + body), 0 while fewer than 16 bytes, -1 when malformed.
long messageSize(const uint8_t* buf, size_t n);
struct Reply {
    int type;              // 1 call, 2 return, 3 error, 4 signal
    uint32_t replySerial;  // 0 when absent
    std::string signature;
    const uint8_t* body;
    size_t bodyLen;
    bool bigEndian;
};
// Parses one complete message. False when malformed.
bool parseMessage(const uint8_t* buf, size_t n, Reply* out);
// The boolean a "b" reply carries: 1 / 0, -1 when the reply is not that.
int replyBool(const Reply& r);

// The connection. Every call: -1 on any failure, after which the next call reconnects.
class Bus {
public:
    explicit Bus(const std::string& socketPath);
    ~Bus();
    // 1 / 0 the boolean answered, -1: no bus, no such service, an error reply, a timeout.
    int callBool(const char* dest, const char* path, const char* iface, const char* member, const char* arg,
                 int timeoutMs);
    void close();

private:
    bool open(int timeoutMs);
    bool writeAll(const uint8_t* p, size_t n, int timeoutMs);
    bool readLine(std::string* line, int timeoutMs);
    // The reply to serial, skipping signals and other traffic.
    bool readReply(uint32_t serial, std::vector<uint8_t>* msg, int timeoutMs);
    bool fill(int timeoutMs);

    std::string path_;
    int fd_;
    uint32_t serial_;
    std::vector<uint8_t> in_;  // bytes read and not yet consumed
};

}  // namespace cpdbus

#endif
