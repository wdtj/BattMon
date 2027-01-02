#pragma once

#include "../../src/Pairings.h"

namespace {
using Directory = PhoneDirectory<fixture::AlertJournal::Address, 15>;
using Stage = PairingControls::Stage;

void test_directory_requires_known_caller_and_current_revision() {
    Directory list;
    list.update(phones, 2, 0xff030201, false);
    uint8_t packet[Directory::maxBytes]{};
    TEST_ASSERT_EQUAL(0, list.encode(nullptr, packet));
    TEST_ASSERT_EQUAL(13, list.encode(phones[0].bytes, packet));
    const uint8_t header[] = {1, 2, 1, 2, 3, 255, 0};
    TEST_ASSERT_EQUAL_MEMORY(header, packet, sizeof(header));
    uint8_t command[8]{1, 1, 2, 3, 255};
    memcpy(command + 5, packet + 10, 3);
    fixture::AlertJournal::Address target{};
    using Result = Directory::Result;
    list.update(phones, 2, 42, false);
    TEST_ASSERT_TRUE(list.select(nullptr, command, sizeof(command), target) == Result::Denied);
    TEST_ASSERT_TRUE(list.select(phones[1].bytes, command, sizeof(command), target) == Result::Denied);
    TEST_ASSERT_TRUE(list.select(phones[0].bytes, command, 7, target) == Result::Invalid);
    TEST_ASSERT_TRUE(list.select(phones[0].bytes, command, 8, target) == Result::Ok);
    TEST_ASSERT_EQUAL_MEMORY(&phones[1], &target, sizeof(target));
    list.update(phones, 2, 43, true); // Repaired with the same identity.
    TEST_ASSERT_TRUE(list.select(phones[0].bytes, command, 8, target) == Result::Stale);
    list.update(phones, 1, 44, false);
    TEST_ASSERT_EQUAL(0, list.encode(phones[1].bytes, packet));
    TEST_ASSERT_EQUAL(10, list.encode(phones[0].bytes, packet));
    list.update(phones, 0, 45, false);
    TEST_ASSERT_EQUAL(0, list.encode(phones[0].bytes, packet));
}

void test_ambiguous_codes_block_remote_management() {
    Directory list;
    uint8_t packet[Directory::maxBytes]{};
    const fixture::AlertJournal::Address duplicate[]{phones[0], phones[0]};
    list.update(duplicate, 2, 7, false);
    TEST_ASSERT_EQUAL(0, list.encode(phones[0].bytes, packet));
}

void test_recovery_needs_hold_release_and_separate_confirmation() {
    PairingControls keys;
    keys.consumeWake();
    keys.update(1, true, true, false);
    keys.update(5500, true, true, false);
    TEST_ASSERT_TRUE(keys.stage == Stage::Normal);
    keys.update(5600, false, false, false);
    keys.update(6000, true, true, false);
    TEST_ASSERT_TRUE(keys.stage == Stage::Holding);
    keys.update(10999, false, true, false);
    TEST_ASSERT_TRUE(keys.stage == Stage::Normal);
    keys.update(11000, false, false, false);
    keys.update(12000, true, true, false);
    keys.update(17000, true, true, false);
    TEST_ASSERT_TRUE(keys.stage == Stage::Release);
    TEST_ASSERT_FALSE(keys.update(17100, true, true, true));
    TEST_ASSERT_TRUE(keys.stage == Stage::Normal);
    keys.update(17200, false, false, false);
    keys.update(18000, true, true, false);
    keys.update(23000, true, true, false);
    keys.update(23100, false, false, false);
    TEST_ASSERT_TRUE(keys.stage == Stage::Confirm);
    TEST_ASSERT_TRUE(keys.update(23500, false, false, true));
    TEST_ASSERT_FALSE(keys.update(23600, false, false, true));
    TEST_ASSERT_TRUE(keys.stage == Stage::Working);
    keys.finish(true, 24000);
    TEST_ASSERT_TRUE(keys.stage == Stage::Cleared);
    keys.update(29000, false, false, false);
    TEST_ASSERT_TRUE(keys.stage == Stage::Normal);
}

void test_recovery_timeout_or_home_cancels_even_across_clock_rollover() {
    for (bool timeout : {false, true}) {
        PairingControls keys;
        keys.update(UINT32_MAX - 999, true, true, false);
        keys.update(4000, true, true, false);
        keys.update(4100, false, false, false);
        TEST_ASSERT_TRUE(keys.stage == Stage::Confirm);
        TEST_ASSERT_FALSE(keys.update(timeout ? 19000 : 4500, !timeout, false, timeout));
        TEST_ASSERT_TRUE(keys.stage == Stage::Normal);
    }
}

void test_five_devices_each_see_their_own_directory_index() {
    Directory list;
    list.update(phones, 5, 42, false);
    uint8_t packet[Directory::maxBytes]{};
    for (size_t i = 0; i < 5; ++i) {
        TEST_ASSERT_EQUAL(22, list.encode(phones[i].bytes, packet));
        TEST_ASSERT_EQUAL_UINT8(5, packet[1]);
        TEST_ASSERT_EQUAL_UINT8(i, packet[6]);
    }
}

void runPairingTests() {
    RUN_TEST(test_five_devices_each_see_their_own_directory_index);
    RUN_TEST(test_directory_requires_known_caller_and_current_revision);
    RUN_TEST(test_ambiguous_codes_block_remote_management);
    RUN_TEST(test_recovery_needs_hold_release_and_separate_confirmation);
    RUN_TEST(test_recovery_timeout_or_home_cancels_even_across_clock_rollover);
}
}  // namespace
