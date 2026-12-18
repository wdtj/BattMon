#pragma once

#include <Arduino.h>
#include <Preferences.h>
#include <cstring>

/// Owner-assigned display name. An empty name selects the factory identifier.
class ModuleName {
public:
    static constexpr size_t maxPacket = 25;  // One length byte plus up to 24 UTF-8 bytes.

    bool restore() {
        Preferences storage;
        if (!storage.begin("battmon", false)) return false;
        if (!storage.isKey(key())) {
            name[0] = '\0';
            return true;
        }
        uint8_t packet[maxPacket];
        const size_t length = storage.getBytesLength(key());
        if (!length || length > maxPacket ||
            storage.getBytes(key(), packet, length) != length || !valid(packet, length)) {
            return false;
        }
        accept(packet);
        return true;
    }

    /// A failed write leaves the current name and readback unchanged.
    bool apply(const uint8_t* packet, size_t length) {
        if (!valid(packet, length)) return false;
        Preferences storage;
        if (!storage.begin("battmon", false) ||
            storage.putBytes(key(), packet, length) != length) return false;
        accept(packet);
        return true;
    }

    const char* value() const { return name; }

    /// Caller provides maxPacket bytes. The wire value omits the trailing NUL.
    size_t encode(uint8_t* dest) const {
        const size_t length = strlen(name);
        dest[0] = static_cast<uint8_t>(length);
        memcpy(dest + 1, name, length);
        return length + 1;
    }

    /// The TFT's built-in font can display only printable ASCII reliably.
    bool printableAscii() const {
        for (const char* p = name; *p; ++p) {
            if (static_cast<uint8_t>(*p) > 0x7e) return false;
        }
        return true;
    }

private:
    char name[maxPacket]{};
    static const char* key() { return "module-name-v1"; }

    void accept(const uint8_t* packet) {
        memcpy(name, packet + 1, packet[0]);
        name[packet[0]] = '\0';
    }

    // C0, C1, DEL and line/paragraph separators are rejected everywhere.
    static bool space(uint32_t c) {
        return c == 0x20 || c == 0xa0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200a) ||
               c == 0x202f || c == 0x205f || c == 0x3000 || c == 0xfeff;
    }

    static bool valid(const uint8_t* packet, size_t length) {
        if (!packet || !length || length > maxPacket || packet[0] != length - 1) return false;
        for (size_t i = 1; i < length;) {
            const bool first = i == 1;
            uint32_t c = packet[i++];
            if (c >= 0x80) {
                if (c < 0xc2 || c > 0xf4) return false;
                const unsigned extra = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
                if (i + extra > length) return false;
                c &= 0x3f >> extra;
                for (unsigned j = 0; j < extra; ++j) {
                    const uint8_t next = packet[i++];
                    if ((next & 0xc0) != 0x80) return false;
                    c = (c << 6) | (next & 0x3f);
                }
                // Reject overlong sequences, UTF-16 surrogates and non-scalars.
                if ((extra == 2 && c < 0x800) || (extra == 3 && c < 0x10000) ||
                    (c >= 0xd800 && c <= 0xdfff) || c > 0x10ffff) return false;
            }
            if (c < 0x20 || (c >= 0x7f && c <= 0x9f) || c == 0x2028 || c == 0x2029 ||
                ((first || i == length) && space(c))) return false;
        }
        return true;
    }
};
