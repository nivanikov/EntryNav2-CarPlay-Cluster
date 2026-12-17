// A minimal D-Bus client (see mini_dbus.hpp).
// Copyright (c) 2026 nivanikov
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "mini_dbus.hpp"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>

namespace cpdbus {

namespace {

const size_t kMaxMessage = 1 << 20;
enum { kPath = 1, kInterface = 2, kMember = 3, kErrorName = 4, kReplySerial = 5, kDestination = 6, kSender = 7,
       kSignature = 8, kUnixFds = 9 };

void pad(std::vector<uint8_t>& v, size_t a) {
    while (v.size() % a) v.push_back(0);
}
void put32(std::vector<uint8_t>& v, uint32_t x) {
    pad(v, 4);
    v.push_back(static_cast<uint8_t>(x));
    v.push_back(static_cast<uint8_t>(x >> 8));
    v.push_back(static_cast<uint8_t>(x >> 16));
    v.push_back(static_cast<uint8_t>(x >> 24));
}
void set32(std::vector<uint8_t>& v, size_t at, uint32_t x) {
    v[at] = static_cast<uint8_t>(x);
    v[at + 1] = static_cast<uint8_t>(x >> 8);
    v[at + 2] = static_cast<uint8_t>(x >> 16);
    v[at + 3] = static_cast<uint8_t>(x >> 24);
}
void putStr(std::vector<uint8_t>& v, const char* s) {
    const size_t n = strlen(s);
    put32(v, static_cast<uint32_t>(n));
    v.insert(v.end(), s, s + n);
    v.push_back(0);
}
void putSig(std::vector<uint8_t>& v, const char* s) {
    const size_t n = strlen(s);
    v.push_back(static_cast<uint8_t>(n));
    v.insert(v.end(), s, s + n);
    v.push_back(0);
}
// One header field: struct (byte code, variant).
void field(std::vector<uint8_t>& v, uint8_t code, char type, const char* value) {
    pad(v, 8);
    v.push_back(code);
    char sig[2] = {type, 0};
    putSig(v, sig);
    if (type == 'g') putSig(v, value);
    else putStr(v, value);
}
uint32_t rd32(const uint8_t* p, bool be) {
    return be ? (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
                    (static_cast<uint32_t>(p[2]) << 8) | p[3]
              : (static_cast<uint32_t>(p[3]) << 24) | (static_cast<uint32_t>(p[2]) << 16) |
                    (static_cast<uint32_t>(p[1]) << 8) | p[0];
}
size_t align(size_t x, size_t a) { return (x + a - 1) / a * a; }

double nowMs() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<double>(ts.tv_sec) * 1000.0 + static_cast<double>(ts.tv_nsec) / 1e6;
}
int leftMs(double deadline) {
    const double l = deadline - nowMs();
    return l <= 0 ? 0 : static_cast<int>(l) + 1;
}

}  // namespace

std::vector<uint8_t> methodCall(uint32_t serial, const char* dest, const char* path, const char* iface,
                                const char* member, const char* arg) {
    std::vector<uint8_t> v;
    v.push_back('l');
    v.push_back(1);  // METHOD_CALL
    v.push_back(0);  // flags: a reply is wanted
    v.push_back(1);  // protocol version
    put32(v, 0);     // body length, set below
    put32(v, serial);
    put32(v, 0);     // header fields array length, set below
    const size_t fieldsAt = v.size();  // 16: already 8-aligned
    field(v, kPath, 'o', path);
    if (dest) field(v, kDestination, 's', dest);
    if (iface) field(v, kInterface, 's', iface);
    field(v, kMember, 's', member);
    if (arg) field(v, kSignature, 'g', "s");
    set32(v, 12, static_cast<uint32_t>(v.size() - fieldsAt));
    pad(v, 8);
    const size_t bodyAt = v.size();
    if (arg) putStr(v, arg);
    set32(v, 4, static_cast<uint32_t>(v.size() - bodyAt));
    return v;
}

long messageSize(const uint8_t* b, size_t n) {
    if (n < 16) return 0;
    if ((b[0] != 'l' && b[0] != 'B') || b[3] != 1) return -1;
    const bool be = b[0] == 'B';
    const uint32_t body = rd32(b + 4, be), fields = rd32(b + 12, be);
    if (body > kMaxMessage || fields > kMaxMessage) return -1;
    return static_cast<long>(align(16 + fields, 8) + body);
}

bool parseMessage(const uint8_t* b, size_t n, Reply* out) {
    const long size = messageSize(b, n);
    if (size <= 0 || static_cast<size_t>(size) > n) return false;
    const bool be = b[0] == 'B';
    out->type = b[1];
    out->replySerial = 0;
    out->signature.clear();
    out->bigEndian = be;
    const size_t end = 16 + rd32(b + 12, be);
    size_t p = 16;
    while (p < end) {
        p = align(p, 8);
        if (p + 3 > end) return false;
        const uint8_t code = b[p++];
        const size_t sl = b[p++];
        if (sl != 1 || p + 2 > end) return false;
        const char type = static_cast<char>(b[p]);
        p += 2;  // the type char + nul
        if (type == 'u') {
            p = align(p, 4);
            if (p + 4 > end) return false;
            if (code == kReplySerial) out->replySerial = rd32(b + p, be);
            p += 4;
        } else if (type == 's' || type == 'o') {
            p = align(p, 4);
            if (p + 4 > end) return false;
            const size_t l = rd32(b + p, be);
            p += 4;
            if (l >= end - p) return false;  // the string + its nul inside the fields
            p += l + 1;
        } else if (type == 'g') {
            if (p + 1 > end) return false;
            const size_t l = b[p++];
            if (l >= end - p) return false;
            if (code == kSignature) out->signature.assign(reinterpret_cast<const char*>(b + p), l);
            p += l + 1;
        } else {
            return false;  // no other type is used in a header field
        }
    }
    const size_t bodyAt = align(end, 8);
    if (bodyAt > static_cast<size_t>(size)) return false;
    out->body = b + bodyAt;
    out->bodyLen = static_cast<size_t>(size) - bodyAt;
    return true;
}

int replyBool(const Reply& r) {
    if (r.type != 2 || r.signature.empty() || r.signature[0] != 'b' || r.bodyLen < 4) return -1;
    return rd32(r.body, r.bigEndian) ? 1 : 0;
}

Bus::Bus(const std::string& socketPath) : path_(socketPath), fd_(-1), serial_(0) {}

Bus::~Bus() { close(); }

void Bus::close() {
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
    in_.clear();
}

bool Bus::fill(int timeoutMs) {
    struct pollfd p;
    p.fd = fd_;
    p.events = POLLIN;
    p.revents = 0;
    if (poll(&p, 1, timeoutMs) <= 0) return false;
    uint8_t buf[4096];
    const ssize_t got = recv(fd_, buf, sizeof(buf), MSG_DONTWAIT);
    if (got <= 0) return false;
    in_.insert(in_.end(), buf, buf + got);
    return in_.size() <= kMaxMessage;
}

bool Bus::writeAll(const uint8_t* p, size_t n, int timeoutMs) {
    const double deadline = nowMs() + timeoutMs;
    while (n) {
        const ssize_t w = send(fd_, p, n, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (w > 0) {
            p += w;
            n -= static_cast<size_t>(w);
            continue;
        }
        if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) return false;
        struct pollfd q;
        q.fd = fd_;
        q.events = POLLOUT;
        q.revents = 0;
        if (poll(&q, 1, leftMs(deadline)) <= 0) return false;
    }
    return true;
}

bool Bus::readLine(std::string* line, int timeoutMs) {
    const double deadline = nowMs() + timeoutMs;
    for (;;) {
        for (size_t i = 0; i + 1 < in_.size(); ++i) {
            if (in_[i] == '\r' && in_[i + 1] == '\n') {
                line->assign(in_.begin(), in_.begin() + static_cast<long>(i));
                in_.erase(in_.begin(), in_.begin() + static_cast<long>(i) + 2);
                return true;
            }
        }
        if (in_.size() > 4096 || !fill(leftMs(deadline))) return false;
    }
}

bool Bus::readReply(uint32_t serial, std::vector<uint8_t>* msg, int timeoutMs) {
    const double deadline = nowMs() + timeoutMs;
    for (;;) {
        const long size = messageSize(in_.empty() ? 0 : &in_[0], in_.size());
        if (size < 0) return false;
        if (size > 0 && in_.size() >= static_cast<size_t>(size)) {
            std::vector<uint8_t> m(in_.begin(), in_.begin() + size);
            in_.erase(in_.begin(), in_.begin() + size);
            Reply r;
            if (!parseMessage(&m[0], m.size(), &r)) return false;
            if ((r.type == 2 || r.type == 3) && r.replySerial == serial) {
                msg->swap(m);
                return true;
            }
            continue;  // a signal (NameAcquired...) or someone else's traffic
        }
        if (!fill(leftMs(deadline))) return false;
    }
}

bool Bus::open(int timeoutMs) {
    close();
    fd_ = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd_ < 0) return false;
    struct sockaddr_un a;
    memset(&a, 0, sizeof(a));
    a.sun_family = AF_UNIX;
    if (path_.size() >= sizeof(a.sun_path)) { close(); return false; }
    memcpy(a.sun_path, path_.c_str(), path_.size());
    if (connect(fd_, reinterpret_cast<struct sockaddr*>(&a), sizeof(a)) != 0) { close(); return false; }
    fcntl(fd_, F_SETFL, fcntl(fd_, F_GETFL, 0) | O_NONBLOCK);
    // SASL EXTERNAL: the credentials byte, then the uid as hex of its decimal digits.
    char uid[16];
    snprintf(uid, sizeof(uid), "%u", static_cast<unsigned>(geteuid()));
    std::string auth("\0AUTH EXTERNAL ", 15);
    for (const char* c = uid; *c; ++c) {
        char h[3];
        snprintf(h, sizeof(h), "%02x", static_cast<unsigned>(static_cast<unsigned char>(*c)));
        auth += h;
    }
    auth += "\r\n";
    std::string line;
    if (!writeAll(reinterpret_cast<const uint8_t*>(auth.data()), auth.size(), timeoutMs) ||
        !readLine(&line, timeoutMs) || line.compare(0, 3, "OK ") != 0) {
        close();
        return false;
    }
    static const char kBegin[] = "BEGIN\r\n";
    if (!writeAll(reinterpret_cast<const uint8_t*>(kBegin), sizeof(kBegin) - 1, timeoutMs)) { close(); return false; }
    // Hello first: the bus drops a connection that says anything else before it.
    const uint32_t s = ++serial_;
    std::vector<uint8_t> hello = methodCall(s, "org.freedesktop.DBus", "/org/freedesktop/DBus",
                                            "org.freedesktop.DBus", "Hello");
    std::vector<uint8_t> reply;
    Reply r;
    if (!writeAll(&hello[0], hello.size(), timeoutMs) || !readReply(s, &reply, timeoutMs) ||
        !parseMessage(&reply[0], reply.size(), &r) || r.type != 2) {
        close();
        return false;
    }
    return true;
}

int Bus::callBool(const char* dest, const char* path, const char* iface, const char* member, const char* arg,
                  int timeoutMs) {
    if (fd_ < 0 && !open(timeoutMs)) return -1;
    if (serial_ >= 0x7fffffff) serial_ = 0;
    const uint32_t s = ++serial_;
    std::vector<uint8_t> call = methodCall(s, dest, path, iface, member, arg);
    std::vector<uint8_t> reply;
    if (!writeAll(&call[0], call.size(), timeoutMs) || !readReply(s, &reply, timeoutMs)) {
        close();  // a lost or desynchronised connection: start over next time
        return -1;
    }
    Reply r;
    if (!parseMessage(&reply[0], reply.size(), &r)) { close(); return -1; }
    return replyBool(r);  // an error reply (no navigation service yet): -1, the connection stays
}

}  // namespace cpdbus
