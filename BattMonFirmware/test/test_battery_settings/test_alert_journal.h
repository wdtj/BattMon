#pragma once

// Reuse test_main.cpp's in-memory Preferences implementation and write counters.
namespace fixture {
#include "../../src/AlertJournal.h"
}

namespace {
using fixture::AlertJournal;

constexpr AlertJournal::Address phones[] = {
    {{1, 2, 3, 4, 5, 6}},
    {{1, 2, 3, 4, 5, 7}},
    {{1, 2, 3, 4, 5, 8}},
    {{1, 2, 3, 4, 5, 9}},
    {{1, 2, 3, 4, 5, 10}},
};

void test_fifth_device_keeps_pending_alert_after_others_acknowledge() {
    AlertJournal journal;
    TEST_ASSERT_TRUE(journal.restore());
    TEST_ASSERT_TRUE(journal.setPeers(phones, 5));
    TEST_ASSERT_TRUE(journal.update(1));
    uint32_t ids[3]{};
    TEST_ASSERT_TRUE(journal.pending(phones[4].bytes, ids));
    const uint32_t alert = ids[0];
    TEST_ASSERT_NOT_EQUAL(0, alert);
    for (size_t i = 0; i < 4; ++i) {
        TEST_ASSERT_TRUE(journal.acknowledge(phones[i].bytes, ids));
    }
    TEST_ASSERT_TRUE(journal.update(0));
    AlertJournal restored;
    TEST_ASSERT_TRUE(restored.restore());
    for (size_t i = 0; i < 5; ++i) {
        TEST_ASSERT_TRUE(restored.pending(phones[i].bytes, ids));
        TEST_ASSERT_EQUAL_UINT32(i == 4 ? alert : 0, ids[0]);
    }
    TEST_ASSERT_TRUE(restored.acknowledge(phones[4].bytes, ids));
    TEST_ASSERT_TRUE(restored.pending(phones[4].bytes, ids));
    TEST_ASSERT_EQUAL_UINT32(0, ids[0]);
}

void test_alerts_persist_independently_per_phone_and_type() {
    AlertJournal journal;
    TEST_ASSERT_TRUE(journal.restore());
    TEST_ASSERT_TRUE(journal.setPeers(phones, 2));
    TEST_ASSERT_TRUE(journal.update(3));  // Low charge and low voltage.
    uint32_t first[3]{};
    TEST_ASSERT_TRUE(journal.pending(phones[0].bytes, first));
    TEST_ASSERT_NOT_EQUAL(0, first[0]);
    TEST_ASSERT_NOT_EQUAL(0, first[1]);
    TEST_ASSERT_EQUAL_UINT32(0, first[2]);
    const uint32_t chargeOnly[3]{first[0], 0, 0};
    TEST_ASSERT_TRUE(journal.acknowledge(phones[0].bytes, chargeOnly));
    const unsigned writes = fixture::writes;
    TEST_ASSERT_TRUE(journal.acknowledge(phones[0].bytes, chargeOnly));
    TEST_ASSERT_TRUE(journal.update(3));
    const AlertJournal::Address reordered[]{phones[1], phones[0]};
    TEST_ASSERT_TRUE(journal.setPeers(reordered, 2));
    TEST_ASSERT_EQUAL_UINT(writes, fixture::writes);

    // Both phones disconnect. The two warnings clear and high voltage occurs.
    TEST_ASSERT_TRUE(journal.update(4));
    TEST_ASSERT_TRUE(journal.update(0));
    AlertJournal restored;
    TEST_ASSERT_TRUE(restored.restore());
    TEST_ASSERT_EQUAL_UINT8(0, restored.activeMask());
    uint32_t ids[3]{};
    TEST_ASSERT_TRUE(restored.pending(phones[0].bytes, ids));
    TEST_ASSERT_EQUAL_UINT32(0, ids[0]);
    TEST_ASSERT_EQUAL_UINT32(first[1], ids[1]);
    TEST_ASSERT_NOT_EQUAL(0, ids[2]);
    TEST_ASSERT_TRUE(restored.acknowledge(phones[0].bytes, ids));
    TEST_ASSERT_TRUE(restored.pending(phones[1].bytes, ids));
    TEST_ASSERT_EQUAL_UINT32(first[0], ids[0]);
    TEST_ASSERT_EQUAL_UINT32(first[1], ids[1]);
    TEST_ASSERT_NOT_EQUAL(0, ids[2]);
}

void test_recurrence_coalesces_and_stale_ack_cannot_clear_it() {
    AlertJournal journal;
    TEST_ASSERT_TRUE(journal.setPeers(phones, 1));
    TEST_ASSERT_TRUE(journal.update(4));
    uint32_t original[3]{};
    TEST_ASSERT_TRUE(journal.pending(phones[0].bytes, original));
    // A delayed ACK is still in flight when the disconnected warning recurs.
    TEST_ASSERT_TRUE(journal.update(0));
    TEST_ASSERT_TRUE(journal.update(4));
    TEST_ASSERT_TRUE(journal.acknowledge(phones[0].bytes, original));
    AlertJournal restored;
    TEST_ASSERT_TRUE(restored.restore());
    TEST_ASSERT_EQUAL_UINT8(4, restored.activeMask());
    uint32_t latest[3]{};
    TEST_ASSERT_TRUE(restored.pending(phones[0].bytes, latest));
    TEST_ASSERT_NOT_EQUAL(0, latest[2]);
    TEST_ASSERT_NOT_EQUAL(original[2], latest[2]);
    TEST_ASSERT_TRUE(restored.acknowledge(phones[0].bytes, latest));
    TEST_ASSERT_TRUE(restored.update(4));
    TEST_ASSERT_TRUE(restored.pending(phones[0].bytes, latest));
    TEST_ASSERT_EQUAL_UINT32(0, latest[2]);
}

void test_new_bond_gets_active_only_and_removed_bond_loses_pending() {
    AlertJournal journal;
    TEST_ASSERT_TRUE(journal.setPeers(phones, 1));
    TEST_ASSERT_TRUE(journal.update(1));
    TEST_ASSERT_TRUE(journal.update(2));
    TEST_ASSERT_TRUE(journal.setPeers(phones, 2));
    uint32_t ids[3]{};
    TEST_ASSERT_TRUE(journal.pending(phones[1].bytes, ids));
    TEST_ASSERT_EQUAL_UINT32(0, ids[0]);
    TEST_ASSERT_NOT_EQUAL(0, ids[1]);
    TEST_ASSERT_TRUE(journal.setPeers(phones + 1, 1));
    TEST_ASSERT_FALSE(journal.acknowledge(phones[0].bytes, ids));
    TEST_ASSERT_FALSE(journal.pending(phones[0].bytes, ids));
    TEST_ASSERT_TRUE(journal.update(0));
    TEST_ASSERT_TRUE(journal.setPeers(phones, 2));
    TEST_ASSERT_TRUE(journal.pending(phones[0].bytes, ids));
    TEST_ASSERT_EQUAL_UINT32(0, ids[0]);
    TEST_ASSERT_EQUAL_UINT32(0, ids[1]);
    TEST_ASSERT_TRUE(journal.pending(phones[1].bytes, ids));
    TEST_ASSERT_NOT_EQUAL(0, ids[1]);
}

void test_offline_removal_recovers_after_interrupted_journal_write() {
    AlertJournal journal;
    TEST_ASSERT_TRUE(journal.setPeers(phones, 2));
    TEST_ASSERT_TRUE(journal.update(1));
    TEST_ASSERT_TRUE(journal.update(0));
    uint32_t original[3]{};
    TEST_ASSERT_TRUE(journal.pending(phones[0].bytes, original));
    TEST_ASSERT_NOT_EQUAL(0, original[0]);

    // The controller deleted the first bond, but the journal write failed.
    // Simulate power loss before the removal handler can retry.
    fixture::failWrites = true;
    TEST_ASSERT_FALSE(journal.setPeers(phones + 1, 1));
    fixture::failWrites = false;

    // Startup reconciles the saved journal with the controller's remaining bond.
    AlertJournal restarted;
    TEST_ASSERT_TRUE(restarted.setPeers(phones + 1, 1));
    TEST_ASSERT_FALSE(restarted.acknowledge(phones[0].bytes, original));

    // Verify the cleanup survived another restart before the same phone re-pairs.
    AlertJournal restored;
    TEST_ASSERT_TRUE(restored.restore());
    TEST_ASSERT_EQUAL_UINT8(0, restored.activeMask());
    uint32_t ids[3]{};
    TEST_ASSERT_FALSE(restored.pending(phones[0].bytes, ids));
    TEST_ASSERT_TRUE(restored.setPeers(phones, 2));
    TEST_ASSERT_TRUE(restored.pending(phones[0].bytes, ids));
    const uint32_t empty[3]{};
    TEST_ASSERT_EQUAL_MEMORY(empty, ids, sizeof(ids));
    TEST_ASSERT_TRUE(restored.pending(phones[1].bytes, ids));
    TEST_ASSERT_EQUAL_MEMORY(original, ids, sizeof(ids));
}

void test_alert_journal_retries_failed_events_and_acks() {
    AlertJournal journal;
    TEST_ASSERT_TRUE(journal.setPeers(phones, 1));
    fixture::failWrites = true;
    TEST_ASSERT_FALSE(journal.update(1));
    TEST_ASSERT_FALSE(journal.update(0));
    uint32_t ids[3]{};
    TEST_ASSERT_FALSE(journal.pending(phones[0].bytes, ids));
    fixture::failWrites = false;
    TEST_ASSERT_TRUE(journal.update(0));
    TEST_ASSERT_TRUE(journal.pending(phones[0].bytes, ids));
    TEST_ASSERT_NOT_EQUAL(0, ids[0]);
    fixture::failWrites = true;
    TEST_ASSERT_FALSE(journal.acknowledge(phones[0].bytes, ids));
    uint32_t retry[3]{};
    TEST_ASSERT_TRUE(journal.pending(phones[0].bytes, retry));
    TEST_ASSERT_EQUAL_UINT32(ids[0], retry[0]);
    AlertJournal restarted;
    TEST_ASSERT_TRUE(restarted.restore());
    TEST_ASSERT_TRUE(restarted.pending(phones[0].bytes, retry));
    TEST_ASSERT_EQUAL_UINT32(ids[0], retry[0]);
    fixture::failWrites = false;
    TEST_ASSERT_TRUE(restarted.acknowledge(phones[0].bytes, retry));
    AlertJournal acknowledged;
    TEST_ASSERT_TRUE(acknowledged.restore());
    TEST_ASSERT_TRUE(acknowledged.pending(phones[0].bytes, retry));
    TEST_ASSERT_EQUAL_UINT32(0, retry[0]);
}

void runAlertJournalTests() {
    RUN_TEST(test_alerts_persist_independently_per_phone_and_type);
    RUN_TEST(test_fifth_device_keeps_pending_alert_after_others_acknowledge);
    RUN_TEST(test_recurrence_coalesces_and_stale_ack_cannot_clear_it);
    RUN_TEST(test_new_bond_gets_active_only_and_removed_bond_loses_pending);
    RUN_TEST(test_offline_removal_recovers_after_interrupted_journal_write);
    RUN_TEST(test_alert_journal_retries_failed_events_and_acks);
}
}  // namespace
