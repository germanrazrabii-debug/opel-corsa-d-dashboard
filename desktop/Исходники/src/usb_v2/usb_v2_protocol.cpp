#include "usb_v2_protocol.h"

#include <algorithm>
#include <cstring>

namespace {
using namespace usbv2;
std::uint16_t u16(const std::uint8_t* p) { return std::uint16_t(p[0]) | (std::uint16_t(p[1]) << 8); }
std::uint32_t u32(const std::uint8_t* p) { return std::uint32_t(p[0]) | (std::uint32_t(p[1]) << 8) | (std::uint32_t(p[2]) << 16) | (std::uint32_t(p[3]) << 24); }
std::uint64_t u64(const std::uint8_t* p) { std::uint64_t v = 0; for (int i = 0; i < 8; ++i) v |= std::uint64_t(p[i]) << (8 * i); return v; }
void put16(std::uint8_t* p, std::uint16_t v) { p[0] = std::uint8_t(v); p[1] = std::uint8_t(v >> 8); }
void put32(std::uint8_t* p, std::uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = std::uint8_t(v >> (8 * i)); }
void put64(std::uint8_t* p, std::uint64_t v) { for (int i = 0; i < 8; ++i) p[i] = std::uint8_t(v >> (8 * i)); }
bool roleBus(Role role, std::uint8_t bus) { return (role == Role::CanHigh && bus == 0) || (role == Role::CanMulti && (bus == 1 || bus == 2)); }
bool roleOk(Role role) { return role == Role::Host || role == Role::CanHigh || role == Role::CanMulti; }
bool typeOk(Type type) { auto n = std::uint8_t(type); return n >= 1 && n <= 6 && type != Type::CanRx; }
}

namespace usbv2 {
bool raw14Valid(const Raw14& r, bool canonical) {
    if ((r.flags & ~(kFlagExtended | kFlagRtr)) != 0 || r.dlc > 8) return false;
    const auto maxId = (r.flags & kFlagExtended) ? 0x1FFFFFFFu : 0x7FFu;
    if (r.id > maxId) return false;
    if (canonical) {
        const bool zero = (r.flags & kFlagRtr) != 0;
        for (std::size_t i = zero ? 0 : r.dlc; i < r.data.size(); ++i) if (r.data[i] != 0) return false;
    }
    return true;
}

std::uint32_t crc32(const std::uint8_t* data, std::size_t size) {
    std::uint32_t crc = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < size; ++i) { crc ^= data[i]; for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ ((crc & 1) ? 0xEDB88320u : 0); }
    return crc ^ 0xFFFFFFFFu;
}

bool encodeCanRx(const CanRx& f, std::array<std::uint8_t, kCanRxSize>& w) {
    if (!roleBus(f.role, f.bus) || !raw14Valid(f.raw, false)) return false;
    w.fill(0); w[0] = kCanMagic; w[1] = std::uint8_t((kVersion << 7) | (2u << 4) | (std::uint8_t(f.role) << 2) | f.bus);
    put16(w.data() + 2, f.sequence); put16(w.data() + 4, f.deltaTimeMs); put32(w.data() + 6, f.raw.id); w[10] = f.raw.flags; w[11] = f.raw.dlc;
    if (!(f.raw.flags & kFlagRtr)) std::copy_n(f.raw.data.begin(), f.raw.dlc, w.begin() + 12);
    put32(w.data() + 20, crc32(w.data(), 20)); return true;
}

bool decodeCanRx(const std::uint8_t* w, std::size_t size, CanRx& f) {
    if (!w || size != kCanRxSize || w[0] != kCanMagic || (w[1] >> 7) != kVersion || ((w[1] >> 4) & 7) != 2 || u32(w + 20) != crc32(w, 20)) return false;
    CanRx candidate; candidate.role = Role((w[1] >> 2) & 3); candidate.bus = w[1] & 3; candidate.sequence = u16(w + 2); candidate.deltaTimeMs = u16(w + 4);
    candidate.raw.id = u32(w + 6); candidate.raw.flags = w[10]; candidate.raw.dlc = w[11]; std::copy_n(w + 12, 8, candidate.raw.data.begin());
    if (!roleBus(candidate.role, candidate.bus) || !raw14Valid(candidate.raw, true)) return false;
    f = candidate;
    return true;
}

SequenceClass classifySequence(std::uint16_t previous, std::uint16_t current, bool first) {
    if (first) return SequenceClass::Anchor;
    const auto delta = std::uint16_t(current - previous);
    if (delta == 0) return SequenceClass::Duplicate;
    if (delta < 0x8000) return SequenceClass::Forward;
    if (delta == 0x8000) return SequenceClass::Ambiguous;
    return SequenceClass::Stale;
}

std::uint16_t deltaTimeMs(std::uint32_t previous, std::uint32_t current, bool first) {
    if (first) return 0;
    const auto delta = current - previous;
    return std::uint16_t(std::min<std::uint32_t>(delta, 0xFFFF));
}

bool encodeControl(const Control& c, std::array<std::uint8_t, kControlMaxSize>& w, std::size_t& size) {
    if (!typeOk(c.type) || !roleOk(c.role) || c.bus > 2 || c.payloadLength > kControlMaxPayload) return false;
    size = kControlHeaderSize + c.payloadLength + 4; w.fill(0); w[0] = kControlMagic; w[1] = std::uint8_t((kVersion << 7) | (std::uint8_t(c.type) << 4) | (std::uint8_t(c.role) << 2) | c.bus); put16(w.data() + 2, c.payloadLength);
    std::copy_n(c.payload.begin(), c.payloadLength, w.begin() + 4); put32(w.data() + size - 4, crc32(w.data(), size - 4)); return true;
}

bool decodeControl(const std::uint8_t* w, std::size_t size, Control& c) {
    if (!w || size < 8 || size > kControlMaxSize || w[0] != kControlMagic || (w[1] >> 7) != kVersion) return false;
    const auto payload = u16(w + 2); const auto total = std::size_t(8) + payload;
    if (payload > kControlMaxPayload || total != size || u32(w + size - 4) != crc32(w, size - 4)) return false;
    Control candidate; candidate.type = Type((w[1] >> 4) & 7); candidate.role = Role((w[1] >> 2) & 3); candidate.bus = w[1] & 3; candidate.payloadLength = payload;
    if (!typeOk(candidate.type) || !roleOk(candidate.role) || candidate.bus > 2) return false;
    std::copy_n(w + 4, payload, candidate.payload.begin());
    c = candidate;
    return true;
}

bool encodeHello(const Hello& h, std::array<std::uint8_t, kControlMaxSize>& w, std::size_t& size) {
    if ((h.role != Role::CanHigh && h.role != Role::CanMulti) || h.busCount > h.buses.size()) return false;
    Control c; c.type = Type::Hello; c.role = h.role; c.payloadLength = std::uint16_t(32 + 5 * h.busCount); put32(c.payload.data(), h.capabilities); put64(c.payload.data() + 4, h.bootEpoch); put64(c.payload.data() + 12, h.sessionToken); put64(c.payload.data() + 20, h.hardwareId); c.payload[28] = h.availableBusMask; c.payload[29] = h.busCount; put16(c.payload.data() + 30, 200);
    for (std::size_t i = 0; i < h.busCount; ++i) { if (!roleBus(h.role, h.buses[i].bus) || !(h.availableBusMask & (1u << h.buses[i].bus))) return false; c.payload[32 + 5 * i] = h.buses[i].bus; put32(c.payload.data() + 33 + 5 * i, h.buses[i].bitrate); }
    return encodeControl(c, w, size);
}

bool decodeHello(const Control& c, Hello& h) {
    if (c.type != Type::Hello || (c.role != Role::CanHigh && c.role != Role::CanMulti) || c.bus != 0 || c.payloadLength < 32) return false;
    const auto count = c.payload[29]; if (count > 3 || c.payloadLength != 32 + 5 * count || u16(c.payload.data() + 30) != 200) return false;
    Hello v; v.role = c.role; v.capabilities = u32(c.payload.data()); v.bootEpoch = u64(c.payload.data() + 4); v.sessionToken = u64(c.payload.data() + 12); v.hardwareId = u64(c.payload.data() + 20); v.availableBusMask = c.payload[28]; v.busCount = count;
    if (v.hardwareId == 0) return false;
    for (std::size_t i = 0; i < count; ++i) { v.buses[i].bus = c.payload[32 + 5 * i]; v.buses[i].bitrate = u32(c.payload.data() + 33 + 5 * i); if (!roleBus(v.role, v.buses[i].bus) || !(v.availableBusMask & (1u << v.buses[i].bus))) return false; }
    if (v.role == Role::CanHigh &&
        !(v.availableBusMask == 0x01 && v.busCount == 1 &&
          v.buses[0].bus == 0 && v.buses[0].bitrate == 500000)) return false;
    if (v.role == Role::CanMulti &&
        !(v.availableBusMask == 0x06 && v.busCount == 2 &&
          v.buses[0].bus == 1 && v.buses[0].bitrate == 95238 &&
          v.buses[1].bus == 2 && v.buses[1].bitrate == 33333)) return false;
    h = v; return true;
}

bool txAuthorized(const TxRequest& r,const Hello& h) {
    if(h.busCount>h.buses.size())return false;
    if (r.correlation == 0 || r.bootEpoch != h.bootEpoch ||
        r.sessionToken != h.sessionToken || !roleBus(h.role, r.bus) ||
        !raw14Valid(r.raw, true)) return false;
    const std::uint32_t requiredCapability = r.bus == 0
        ? kCapTxBus0 : r.bus==1?kCapTxBus1:kCapTxBus2;
    if ((h.capabilities & requiredCapability) == 0 ||
        (h.capabilities & kCapTxFlowControl) == 0) return false;
    // The host may only target a bus advertised by the device.  TX capability
    // bits are firmware-defined; the authoritative routing gate is the bus
    // descriptor and capability. A firmware whitelist is a device decision.
    bool advertised = false;
    for (std::size_t i = 0; i < h.busCount; ++i)
        if (h.buses[i].bus == r.bus) advertised = true;
    return advertised && (h.availableBusMask & (1U<<r.bus));
}
bool encodeTxRequest(const TxRequest& r, const Hello& h,
                     std::array<std::uint8_t, kControlMaxSize>& w,
                     std::size_t& size) {
    if(!txAuthorized(r,h))return false;
    Control c;
    c.type = Type::TxRequest;
    c.role = Role::Host;
    c.bus = r.bus;
    c.payloadLength = 34;
    put32(c.payload.data(), r.correlation);
    put64(c.payload.data() + 4, r.bootEpoch);
    put64(c.payload.data() + 12, r.sessionToken);
    put32(c.payload.data() + 20, r.raw.id);
    c.payload[24] = r.raw.flags;
    c.payload[25] = r.raw.dlc;
    std::copy(r.raw.data.begin(), r.raw.data.end(), c.payload.begin() + 26);
    return encodeControl(c, w, size);
}

bool decodeTxResult(const Control& c, TxResult& r) {
    if (c.type != Type::TxResult || c.payloadLength != 20 || !roleBus(c.role,c.bus)) return false;
    TxResult candidate;
    candidate.role=c.role;candidate.bus=c.bus;
    candidate.correlation = u32(c.payload.data());
    candidate.resultCode = c.payload[4];
    candidate.txBuffer = c.payload[5];
    if (u16(c.payload.data() + 6) != 0 || candidate.correlation == 0)
        return false;
    candidate.canId = u32(c.payload.data() + 8);
    candidate.timestampUs = u64(c.payload.data() + 12);
    if (candidate.canId > 0x1FFFFFFFu) return false;
    r = candidate;
    return true;
}

bool decodeError(const Control& c, ErrorRecord& e) {
    if (c.type != Type::Error || c.payloadLength != 20) return false;
    ErrorRecord candidate;
    candidate.bus = c.bus;
    candidate.event = c.payload[0];
    candidate.state = c.payload[1];
    if (u16(c.payload.data() + 2) != 0) return false;
    candidate.sequence = u32(c.payload.data() + 4);
    candidate.reason = u32(c.payload.data() + 8);
    candidate.timestampUs = u64(c.payload.data() + 12);
    e = candidate;
    return true;
}

bool decodeHealth(const Control& c, Health& health) {
    if (c.type != Type::Health || !roleBus(c.role, c.bus) ||
        ((c.payloadLength != 52 || c.payload[0] != 1) &&
         (c.payloadLength != 84 || c.payload[0] != 2)) ||
        c.payload[2] != 0 || c.payload[3] != 0 || (c.payload[1]&~7U)) return false;
    Health candidate;
    candidate.version = c.payload[0];
    candidate.stateFlags = c.payload[1];
    const std::size_t count = c.payloadLength == 84 ? 20 : 12;
    for (std::size_t i = 0; i < count; ++i)
        candidate.counters[i] = u32(c.payload.data() + 4 + i * 4);
    health = candidate;
    return true;
}

void CanRxParser::discard(std::size_t n, bool noise) { n = std::min(n, size_); if (noise) noiseBytes_ += std::uint32_t(n); if (n < size_) std::memmove(buffer_.data(), buffer_.data() + n, size_ - n); size_ -= n; }
void CanRxParser::reset() { size_ = 0; started_ = false; sequenceValid_.fill(false); }
bool CanRxParser::expire(std::uint32_t now) { if (!started_ || std::uint32_t(now - startedMs_) <= kIncompleteTimeoutMs) return false; discard(size_, true); started_ = false; ++timeoutErrors_; return true; }
bool CanRxParser::feed(std::uint8_t b, std::uint32_t now, CanRx& out) {
    expire(now);
    if (size_ == buffer_.size()) { discard(1, true); ++framingErrors_; }
    buffer_[size_++] = b;
    for (;;)
    {
        while (size_ && buffer_[0] != kCanMagic)
        {
            std::size_t i = 1;
            while (i < size_ && buffer_[i] != kCanMagic) ++i;
            discard(i == size_ ? (size_ > 1 ? size_ - 1 : 1) : i, true);
            if (i < size_) ++framingErrors_;
        }
        if (size_ == 0) return false;
        if (!started_) { started_ = true; startedMs_ = now; }
        if (size_ < kCanRxSize) return false;
        if (decodeCanRx(buffer_.data(), kCanRxSize, out) &&
            out.role == expectedRole_)
        {
            discard(kCanRxSize, false);
            started_ = false;
            if (sequenceValid_[out.bus] && lastSequence_[out.bus] == out.sequence)
            {
                ++framingErrors_;
                continue;
            }
            sequenceValid_[out.bus] = true;
            lastSequence_[out.bus] = out.sequence;
            return true;
        }
        if (u32(buffer_.data() + 20) == crc32(buffer_.data(), 20))
            ++framingErrors_;
        else
            ++crcErrors_;
        // One-byte discard is mandated by the protocol; continuing the loop
        // immediately also preserves a complete next frame already buffered.
        discard(1, true);
        started_ = false;
    }
}

void ControlParser::discard(std::size_t n, bool noise) { n = std::min(n, size_); if (noise) noiseBytes_ += std::uint32_t(n); if (n < size_) std::memmove(buffer_.data(), buffer_.data() + n, size_ - n); size_ -= n; }
void ControlParser::reset() { size_ = 0; started_ = false; }
bool ControlParser::expire(std::uint32_t now) { if (!started_ || std::uint32_t(now - startedMs_) <= kIncompleteTimeoutMs) return false; discard(size_, true); started_ = false; ++timeoutErrors_; return true; }
bool ControlParser::feed(std::uint8_t b, std::uint32_t now, Control& out) {
    expire(now); if (size_ == buffer_.size()) { discard(1, true); ++framingErrors_; } buffer_[size_++] = b;
    while (size_ && buffer_[0] != kControlMagic) { std::size_t i = 1; while (i < size_ && buffer_[i] != kControlMagic) ++i; discard(i == size_ ? (size_ > 1 ? size_ - 1 : 1) : i, true); }
    if (size_ && !started_) { started_ = true; startedMs_ = now; } if (size_ < kControlHeaderSize) return false;
    const auto packed = buffer_[1];
    const auto type = (packed >> 4) & 7;
    if ((packed >> 7) != kVersion || type == 0 || type == 2 || type > 6 ||
        ((packed >> 2) & 3) > 2 || (packed & 3) > 2)
    {
        discard(1, true);
        started_ = false;
        ++framingErrors_;
        return false;
    }
    const auto payload = u16(buffer_.data() + 2); if (payload > kControlMaxPayload) { discard(1, true); started_ = false; ++framingErrors_; return false; }
    const auto total = std::size_t(8) + payload; if (size_ < total) return false;
    if (!decodeControl(buffer_.data(), total, out)) { if (u32(buffer_.data() + total - 4) == crc32(buffer_.data(), total - 4)) ++framingErrors_; else ++crcErrors_; discard(1, true); started_ = false; return false; }
    discard(total, false); started_ = false; ++validRecords_; return true;
}
}
