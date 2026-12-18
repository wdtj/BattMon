#pragma once

#include "../../src/RestedVoltage.h"

static void test_rested_voltage_lookup() {
    using restedVoltage::percent;
    TEST_ASSERT_EQUAL_FLOAT(10, percent(0, 11.51f, 0));
    TEST_ASSERT_EQUAL_FLOAT(100, percent(0, 12.73f, 0));
    TEST_ASSERT_EQUAL_FLOAT(60, percent(0, 12.24f, 0));
    TEST_ASSERT_EQUAL_FLOAT(55, percent(0, 12.17f, -0.19f));
    TEST_ASSERT_EQUAL_FLOAT(0, percent(1, 11.64f, 0));
    TEST_ASSERT_EQUAL_FLOAT(100, percent(1, 12.84f, 0));
    TEST_ASSERT_EQUAL_FLOAT(50, percent(1, 12.24f, 0));
    TEST_ASSERT_EQUAL_FLOAT(62.5, percent(1, 12.39f, 0.19f));
    TEST_ASSERT_TRUE(isnan(percent(0, 11.509f, 0)));
    TEST_ASSERT_TRUE(isnan(percent(0, 12.731f, 0)));
    TEST_ASSERT_TRUE(isnan(percent(1, 11.639f, 0)));
    TEST_ASSERT_TRUE(isnan(percent(1, 12.841f, 0)));
    TEST_ASSERT_TRUE(isnan(percent(2, 12.24f, 0)));
    TEST_ASSERT_TRUE(isnan(percent(255, 12.24f, 0)));
    TEST_ASSERT_TRUE(isnan(percent(0, NAN, 0)));
    TEST_ASSERT_TRUE(isnan(percent(0, 12.24f, NAN)));
    TEST_ASSERT_TRUE(isnan(percent(0, 12.24f, 0.20f)));
    TEST_ASSERT_TRUE(isnan(percent(1, 12.24f, -0.20f)));
}
