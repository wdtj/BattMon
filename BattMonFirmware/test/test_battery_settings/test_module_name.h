#pragma once

namespace fixture {
#include "../../src/ModuleName.h"
}

namespace {
using fixture::ModuleName;

void test_module_name_round_trip_and_reset() {
    ModuleName name;
    TEST_ASSERT_TRUE(name.restore());
    TEST_ASSERT_EQUAL_STRING("", name.value());
    const uint8_t label[]{7, 'R', 'V', ' ', 'B', 'a', 'n', 'k'};
    TEST_ASSERT_TRUE(name.apply(label, sizeof(label)));
    TEST_ASSERT_EQUAL_STRING("RV Bank", name.value());
    TEST_ASSERT_TRUE(name.printableAscii());

    // A four-byte Unicode scalar at the exact packet boundary.
    uint8_t full[ModuleName::maxPacket]{24};
    memset(full + 1, 'A', 20);
    const uint8_t battery[]{0xf0, 0x9f, 0x94, 0x8b};
    memcpy(full + 21, battery, sizeof(battery));
    TEST_ASSERT_TRUE(name.apply(full, sizeof(full)));
    ModuleName restored;
    TEST_ASSERT_TRUE(restored.restore());
    TEST_ASSERT_FALSE(restored.printableAscii());
    TEST_ASSERT_EQUAL_UINT(24, strlen(restored.value()));
    uint8_t response[ModuleName::maxPacket]{};
    TEST_ASSERT_EQUAL_UINT(sizeof(full), restored.encode(response));
    TEST_ASSERT_EQUAL_MEMORY(full, response, sizeof(full));

    const uint8_t reset[]{0};
    TEST_ASSERT_TRUE(restored.apply(reset, sizeof(reset)));
    TEST_ASSERT_TRUE(name.restore());
    TEST_ASSERT_EQUAL_STRING("", name.value());
    TEST_ASSERT_EQUAL_UINT(1, name.encode(response));
    TEST_ASSERT_EQUAL_UINT8(0, response[0]);
}

void test_module_name_rejects_invalid_packets_and_failed_writes() {
    ModuleName name;
    const uint8_t original[]{1, 'A'};
    TEST_ASSERT_TRUE(name.apply(original, sizeof(original)));
    TEST_ASSERT_FALSE(name.apply(nullptr, 1));
    TEST_ASSERT_FALSE(name.apply(original, 0));
    uint8_t oversized[26]{25};
    memset(oversized + 1, 'A', 25);
    TEST_ASSERT_FALSE(name.apply(oversized, sizeof(oversized)));
    const std::vector<uint8_t> invalid[] = {
        {2, 'A'}, {0, 'A'}, {1, 0}, {3, 'A', '\n', 'B'}, {1, 0x7f}, {2, 0xc2, 0x85},
        {5, 'A', 0xe2, 0x80, 0xa8, 'B'}, {5, 'A', 0xe2, 0x80, 0xa9, 'B'},
        {2, ' ', 'A'}, {2, 'A', ' '}, {3, 0xc2, 0xa0, 'A'}, {4, 'A', 0xe3, 0x80, 0x80},
        {1, 0x80}, {2, 0xc2, 'A'}, {2, 0xc0, 0xaf}, {3, 0xe0, 0x80, 0x80},
        {3, 0xed, 0xa0, 0x80}, {3, 0xf0, 0x9f, 0x94}, {4, 0xf0, 0x80, 0x80, 0x81},
        {4, 0xf4, 0x90, 0x80, 0x80},
    };
    for (const auto& packet : invalid) {
        TEST_ASSERT_FALSE(name.apply(packet.data(), packet.size()));
    }
    TEST_ASSERT_EQUAL_UINT(1, fixture::writes);
    fixture::failWrites = true;
    const uint8_t reset[]{0};
    TEST_ASSERT_FALSE(name.apply(reset, sizeof(reset)));
    TEST_ASSERT_EQUAL_STRING("A", name.value());
    ModuleName restored;
    TEST_ASSERT_TRUE(restored.restore());
    TEST_ASSERT_EQUAL_STRING("A", restored.value());
    fixture::records["module-name-v1"] = {4, 'A'};
    TEST_ASSERT_FALSE(restored.restore());
    TEST_ASSERT_EQUAL_STRING("A", restored.value());
}

void runModuleNameTests() {
    RUN_TEST(test_module_name_round_trip_and_reset);
    RUN_TEST(test_module_name_rejects_invalid_packets_and_failed_writes);
}
}  // namespace
