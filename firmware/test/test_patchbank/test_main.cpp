// Testy volby patche po bankach (lib/patchbank). Bezi na PC: pio test -e native
#include <unity.h>
#include "patchbank.h"

namespace {

void test_initial_state() {
    PatchBank b;
    TEST_ASSERT_EQUAL(0, b.current());
    TEST_ASSERT_EQUAL(0, b.bank());
    TEST_ASSERT_FALSE(b.browsing());
    TEST_ASSERT_EQUAL(0, b.litPedal());
}

void test_select_in_bank() {
    PatchBank b;
    TEST_ASSERT_EQUAL(4, b.select(4));
    TEST_ASSERT_EQUAL(4, b.litPedal());
    TEST_ASSERT_EQUAL(4, b.select(10));  // neplatny pedal nic nezmeni
}

void test_browsing_keeps_patch_until_selected() {
    PatchBank b;
    b.select(3);
    b.bankUp();
    b.bankUp();
    TEST_ASSERT_TRUE(b.browsing());
    TEST_ASSERT_EQUAL(3, b.current());   // patch se nezmenil
    TEST_ASSERT_EQUAL(-1, b.litPedal()); // v cizi bance nesviti nic
    TEST_ASSERT_EQUAL(27, b.select(7));
    TEST_ASSERT_FALSE(b.browsing());
    TEST_ASSERT_EQUAL(7, b.litPedal());
}

void test_browse_back_to_own_bank() {
    PatchBank b;
    b.select(5);
    b.bankUp();
    b.bankDown();
    TEST_ASSERT_FALSE(b.browsing());
    TEST_ASSERT_EQUAL(5, b.litPedal());
}

void test_bank_wraps() {
    PatchBank b;
    b.bankDown();
    TEST_ASSERT_EQUAL(9, b.bank());
    TEST_ASSERT_EQUAL(99, b.select(9));
    b.bankUp();
    TEST_ASSERT_EQUAL(0, b.bank());
}

void test_set_program_from_outside() {
    PatchBank b;
    b.bankUp();
    TEST_ASSERT_TRUE(b.setProgram(42));
    TEST_ASSERT_EQUAL(42, b.current());
    TEST_ASSERT_EQUAL(4, b.bank());
    TEST_ASSERT_EQUAL(2, b.litPedal());
    TEST_ASSERT_FALSE(b.setProgram(100));  // mimo 100 uzivatelskych patchu
    TEST_ASSERT_FALSE(b.setProgram(127));
    TEST_ASSERT_EQUAL(42, b.current());
}

}  // namespace

void setUp() {}
void tearDown() {}

int main(int, char **) {
    UNITY_BEGIN();
    RUN_TEST(test_initial_state);
    RUN_TEST(test_select_in_bank);
    RUN_TEST(test_browsing_keeps_patch_until_selected);
    RUN_TEST(test_browse_back_to_own_bank);
    RUN_TEST(test_bank_wraps);
    RUN_TEST(test_set_program_from_outside);
    return UNITY_END();
}
