#include "../firmware/03_obc_wifi_bridge/protocol_helpers.h"

#include <cassert>
#include <cstdio>
#include <vector>

static void testDecodeVarint() {
    uint64_t val = 0;
    size_t next = 0;

    // Single-byte varint
    const uint8_t b1[] = {0x7F};
    assert(ocbDecodeVarint(b1, sizeof(b1), 0, &val, &next));
    assert(val == 127 && next == 1);

    // Click v2 all-released active-low mask (0xFFFFFFFF -> 0xFFFF low 16 bits)
    const uint8_t allRel[] = {0x23, 0x08, 0xFF, 0xFF, 0xFF, 0xFF, 0x0F};
    assert(ocbDecodeVarint(allRel, sizeof(allRel), 2, &val, &next));
    assert((uint16_t)(val & 0xFFFFU) == 0xFFFFU && next == sizeof(allRel));

    // Press bit 8 (SHIFT_L(-)) -> 0xFEFF
    const uint8_t shiftL[] = {0x23, 0x08, 0xFF, 0xFD, 0xFF, 0xFF, 0x0F};
    assert(ocbDecodeVarint(shiftL, sizeof(shiftL), 2, &val, &next));
    assert((uint16_t)(val & 0xFFFFU) == 0xFEFFU);

    // Truncated varint
    const uint8_t trunc[] = {0x80};
    assert(!ocbDecodeVarint(trunc, sizeof(trunc), 0, &val, &next));

    // >63-bit overflow (10th byte with >1)
    const uint8_t overflow[] = {0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x02};
    assert(!ocbDecodeVarint(overflow, sizeof(overflow), 0, &val, &next));

    // Out of bounds / null
    assert(!ocbDecodeVarint(nullptr, 1, 0, &val));
    assert(!ocbDecodeVarint(b1, sizeof(b1), 1, &val));
}

static void testExtractChallengeF3Len() {
    auto makeChallenge = [](uint8_t f3len) {
        std::vector<uint8_t> f;
        f.push_back(0xFF);
        f.push_back(0x03);
        f.push_back(0x00);
        // field 1: tag 0x0a, len 33
        f.push_back(0x0A);
        f.push_back(33);
        f.insert(f.end(), 33, 0xAA);
        // field 2: tag 0x10, varint 33751040 (0x80 0x80 0x8c 0x10)
        f.push_back(0x10);
        f.push_back(0x80);
        f.push_back(0x80);
        f.push_back(0x8C);
        f.push_back(0x10);
        // field 3: tag 0x1a, len f3len
        f.push_back(0x1A);
        f.push_back(f3len);
        f.insert(f.end(), f3len, 0xBB);
        return f;
    };

    auto c40 = makeChallenge(40);
    assert(c40.size() == 85);
    assert(ocbExtractChallengeF3Len(c40.data(), c40.size()) == 40);

    auto c52 = makeChallenge(52);
    assert(ocbExtractChallengeF3Len(c52.data(), c52.size()) == 52);

    auto c58 = makeChallenge(58);
    assert(ocbExtractChallengeF3Len(c58.data(), c58.size()) == 58);

    // Truncated / non-challenge
    assert(ocbExtractChallengeF3Len(c40.data(), c40.size() - 1) == -1);
    const uint8_t bad[] = {0xFF, 0x05, 0x00, 0xEA, 0x05, 0x00};
    assert(ocbExtractChallengeF3Len(bad, sizeof(bad)) == -1);
    assert(ocbExtractChallengeF3Len(nullptr, 0) == -1);
}

static void testAllowedMaskForSlot() {
    assert(ocbAllowedMaskForSlot(0, true) == 0x0F0FU);
    assert(ocbAllowedMaskForSlot(1, true) == 0xF0F0U);
    assert(ocbAllowedMaskForSlot(0, false) == 0xFFFFU);
    assert(ocbAllowedMaskForSlot(1, false) == 0xFFFFU);
}

static void testRepoSlugAndWifiPlaceholder() {
    assert(ocbIsValidRepoSlug("joshhills/openclick-bridge"));
    assert(ocbIsValidRepoSlug("owner-1/repo_2.test"));

    assert(!ocbIsValidRepoSlug(nullptr));
    assert(!ocbIsValidRepoSlug(""));
    assert(!ocbIsValidRepoSlug("noslash"));
    assert(!ocbIsValidRepoSlug("/leading"));
    assert(!ocbIsValidRepoSlug("trailing/"));
    assert(!ocbIsValidRepoSlug("a/b/c"));
    assert(!ocbIsValidRepoSlug("owner/repo with spaces"));
    assert(!ocbIsValidRepoSlug("../escape"));
    assert(!ocbIsValidRepoSlug("owner/.."));
    std::string tooLong = "owner/" + std::string(60, 'a');
    assert(!ocbIsValidRepoSlug(tooLong.c_str()));

    assert(ocbIsPlaceholderWifiSsid(nullptr));
    assert(ocbIsPlaceholderWifiSsid(""));
    assert(ocbIsPlaceholderWifiSsid("YOUR_WIFI_SSID"));
    assert(!ocbIsPlaceholderWifiSsid("HomeNetwork24"));
}

static void testUrlEncode() {
    assert(ocbUrlEncode("rider+test@example.com") == "rider%2Btest%40example.com");
    assert(ocbUrlEncode("Zwift Game Client") == "Zwift+Game+Client");
    assert(ocbUrlEncode("p@ss&w=rd%1! ") == "p%40ss%26w%3Drd%251%21+");
    assert(ocbUrlEncode("ABC_xyz-123.~") == "ABC_xyz-123.~");
}

static void testJsonExtractionAndAuthCodes() {
    const std::string tokenJson =
        "{\n"
        "  \"access_token\" : \"eyJhbGciOiJSUzI1NiJ9.payload\\\"escaped\\\\slash\",\n"
        "  \"expires_in\": 21600,\n"
        "  \"refresh_expires_in\" : 2592000,\n"
        "  \"refresh_token\": \"rt-123456\",\n"
        "  \"note\": \"fake \\\"access_token\\\": \\\"evil\\\"\",\n"
        "  \"neg\": -42\n"
        "}";

    assert(ocbJsonExtractString(tokenJson, "access_token") == "eyJhbGciOiJSUzI1NiJ9.payload\"escaped\\slash");
    assert(ocbJsonExtractString(tokenJson, "refresh_token") == "rt-123456");
    assert(ocbJsonExtractInt64(tokenJson, "expires_in") == 21600);
    assert(ocbJsonExtractInt64(tokenJson, "neg") == -42);
    assert(ocbJsonExtractString(tokenJson, "missing") == "");
    assert(ocbJsonExtractInt64(tokenJson, "missing") == 0);

    // Escaped key inside string value must NOT spoof lookup
    const std::string spoofJson = "{\"error_description\":\"looks like \\\"error\\\":\\\"invalid_grant\\\"\",\"error\":\"server_error\"}";
    assert(ocbJsonExtractString(spoofJson, "error") == "server_error");

    assert(ocbIsAuthRejectionCode("invalid_grant"));
    assert(ocbIsAuthRejectionCode("invalid_client"));
    assert(ocbIsAuthRejectionCode("unauthorized_client"));
    assert(!ocbIsAuthRejectionCode("server_error"));
    assert(!ocbIsAuthRejectionCode(""));
}

static void testComputePulseMask() {
    const uint32_t seqs[]   = {10, 11, 12, 13, 14, 15};
    const uint8_t  bits[]   = {0,  0,  8,  8,  12, 0xFF};
    const bool     pressed[]= {true, false, true, false, true, true};

    // Since seq 10: ignores seq 10, sees PRESS bits 8 (seq 12) and 12 (seq 14), ignores 0xFF
    uint16_t m = ocbComputePulseMask(seqs, bits, pressed, 6, 10);
    assert(m == ((1U << 8) | (1U << 12)));

    // sinceSeq == 0 disables pulse history replay
    assert(ocbComputePulseMask(seqs, bits, pressed, 6, 0) == 0);
    // sinceSeq >= latest yields 0
    assert(ocbComputePulseMask(seqs, bits, pressed, 6, 15) == 0);
}

int main() {
    testDecodeVarint();
    testExtractChallengeF3Len();
    testAllowedMaskForSlot();
    testRepoSlugAndWifiPlaceholder();
    testUrlEncode();
    testJsonExtractionAndAuthCodes();
    testComputePulseMask();
    std::printf("ALL_CPP_PROTOCOL_HELPER_TESTS_PASSED\n");
    return 0;
}
