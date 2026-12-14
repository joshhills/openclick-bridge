#pragma once

#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

static inline bool ocbDecodeVarint(const uint8_t* buf, size_t len, size_t offset,
                                   uint64_t* outVal, size_t* nextOffset = nullptr) {
    if (!buf || !outVal || offset >= len) return false;
    uint64_t val = 0;
    uint8_t shift = 0;
    for (size_t i = offset; i < len; ++i) {
        uint8_t b = buf[i];
        if (shift == 63 && b > 1) {
            return false;  // Overflows uint64_t
        }
        val |= (uint64_t)(b & 0x7FU) << shift;
        if ((b & 0x80U) == 0) {
            *outVal = val;
            if (nextOffset) *nextOffset = i + 1;
            return true;
        }
        shift += 7;
        if (shift > 63) {
            return false;
        }
    }
    return false;
}

static inline int ocbExtractChallengeF3Len(const uint8_t* d, size_t len) {
    if (!d || len < 6 || d[0] != 0xFF || d[1] != 0x03) return -1;
    size_t pos = 3;
    while (pos < len) {
        uint64_t tag = 0;
        if (!ocbDecodeVarint(d, len, pos, &tag, &pos)) return -1;
        uint32_t fieldNum = (uint32_t)(tag >> 3);
        uint32_t wireType = (uint32_t)(tag & 0x07);
        if (wireType == 0) {
            uint64_t v = 0;
            if (!ocbDecodeVarint(d, len, pos, &v, &pos)) return -1;
        } else if (wireType == 2) {
            uint64_t flen = 0;
            if (!ocbDecodeVarint(d, len, pos, &flen, &pos)) return -1;
            if (fieldNum == 3) {
                return (pos + flen <= len) ? (int)flen : -1;
            }
            if (flen > len - pos) return -1;
            pos += (size_t)flen;
        } else {
            return -1;
        }
    }
    return -1;
}

static inline uint16_t ocbAllowedMaskForSlot(uint8_t slotIdx, bool bothConnected) {
    if (!bothConnected) return 0xFFFFU;
    return (slotIdx == 0) ? 0x0F0FU : 0xF0F0U;
}

static inline bool ocbIsValidRepoSlug(const char* s) {
    if (!s) return false;
    size_t len = std::strlen(s);
    if (len < 3 || len >= 64) return false;
    int slashIdx = -1;
    for (size_t i = 0; i < len; ++i) {
        char c = s[i];
        if (c == '/') {
            if (slashIdx >= 0 || i == 0 || i == len - 1) return false;
            slashIdx = (int)i;
        } else {
            bool ok = (c >= 'A' && c <= 'Z') ||
                      (c >= 'a' && c <= 'z') ||
                      (c >= '0' && c <= '9') ||
                      c == '-' || c == '_' || c == '.';
            if (!ok) return false;
        }
    }
    if (slashIdx <= 0) return false;
    // Reject empty or dot-only segments (., ..)
    if ((slashIdx == 1 && s[0] == '.') ||
        (slashIdx == 2 && s[0] == '.' && s[1] == '.')) return false;
    size_t repoLen = len - (size_t)(slashIdx + 1);
    const char* repo = s + slashIdx + 1;
    if ((repoLen == 1 && repo[0] == '.') ||
        (repoLen == 2 && repo[0] == '.' && repo[1] == '.')) return false;
    return true;
}

static inline bool ocbIsPlaceholderWifiSsid(const char* s) {
    return !s || s[0] == '\0' || std::strcmp(s, "YOUR_WIFI_SSID") == 0;
}

static inline std::string ocbUrlEncode(const std::string& in) {
    static const char HEX_DIGITS[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(in.size() * 2 + 8);
    for (size_t i = 0; i < in.size(); ++i) {
        uint8_t c = (uint8_t)in[i];
        bool unreserved = (c >= 'A' && c <= 'Z') ||
                          (c >= 'a' && c <= 'z') ||
                          (c >= '0' && c <= '9') ||
                          c == '-' || c == '_' || c == '.' || c == '~';
        if (unreserved) {
            out.push_back((char)c);
        } else if (c == ' ') {
            out.push_back('+');
        } else {
            out.push_back('%');
            out.push_back(HEX_DIGITS[(c >> 4) & 0x0F]);
            out.push_back(HEX_DIGITS[c & 0x0F]);
        }
    }
    return out;
}

static inline size_t ocbFindJsonValueStart(const std::string& json, const char* key) {
    if (!key || key[0] == '\0') return std::string::npos;
    size_t keyLen = std::strlen(key);
    size_t n = json.size();
    for (size_t i = 0; i < n; ) {
        if (json[i] != '"') {
            i++;
            continue;
        }
        size_t strStart = i + 1;
        size_t j = strStart;
        bool escaped = false;
        while (j < n) {
            char c = json[j];
            if (escaped) {
                escaped = false;
                j++;
            } else if (c == '\\') {
                escaped = true;
                j++;
            } else if (c == '"') {
                break;
            } else {
                j++;
            }
        }
        if (j >= n) return std::string::npos;
        bool keyMatch = ((j - strStart) == keyLen) && (json.compare(strStart, keyLen, key) == 0);
        size_t k = j + 1;
        while (k < n && std::isspace((unsigned char)json[k])) k++;
        if (keyMatch && k < n && json[k] == ':') {
            k++;
            while (k < n && std::isspace((unsigned char)json[k])) k++;
            return (k < n) ? k : std::string::npos;
        }
        i = j + 1;
    }
    return std::string::npos;
}

static inline std::string ocbJsonExtractString(const std::string& json, const char* key) {
    size_t v = ocbFindJsonValueStart(json, key);
    if (v == std::string::npos || v >= json.size() || json[v] != '"') return "";
    std::string out;
    out.reserve(128);
    for (size_t i = v + 1; i < json.size(); ++i) {
        char c = json[i];
        if (c == '"') return out;
        if (c == '\\' && i + 1 < json.size()) {
            char n = json[++i];
            switch (n) {
                case '"':  out.push_back('"');  break;
                case '\\': out.push_back('\\'); break;
                case '/':  out.push_back('/');  break;
                case 'n':  out.push_back('\n'); break;
                case 'r':  out.push_back('\r'); break;
                case 't':  out.push_back('\t'); break;
                default:   out.push_back(n);    break;
            }
        } else {
            out.push_back(c);
        }
    }
    return "";
}

static inline int64_t ocbJsonExtractInt64(const std::string& json, const char* key) {
    size_t v = ocbFindJsonValueStart(json, key);
    if (v == std::string::npos || v >= json.size()) return 0;
    bool neg = false;
    if (json[v] == '-') {
        neg = true;
        v++;
    }
    uint64_t acc = 0;
    bool any = false;
    while (v < json.size() && json[v] >= '0' && json[v] <= '9') {
        acc = acc * 10 + (uint64_t)(json[v] - '0');
        any = true;
        v++;
    }
    if (!any) return 0;
    return neg ? -(int64_t)acc : (int64_t)acc;
}

static inline bool ocbIsAuthRejectionCode(const std::string& code) {
    return code == "invalid_grant" || code == "invalid_client" || code == "unauthorized_client";
}

static inline uint16_t ocbComputePulseMask(const uint32_t* evSeqs, const uint8_t* evBits,
                                           const bool* evPressed, size_t count, uint32_t sinceSeq) {
    if (!evSeqs || !evBits || !evPressed || count == 0 || sinceSeq == 0) return 0;
    uint16_t mask = 0;
    for (size_t i = 0; i < count; ++i) {
        if (evPressed[i] && evBits[i] < 16 && evSeqs[i] > sinceSeq) {
            mask |= (uint16_t)(1U << evBits[i]);
        }
    }
    return mask;
}
