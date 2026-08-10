#include "apex_runtime.hpp"

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#ifdef _MSC_VER
#undef assert
#define assert(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "assertion failed at %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        exit(1); \
    } \
} while (0)
#endif

namespace {

constexpr uint8_t KEY_E = 0x08;
constexpr uint8_t KEY_W = 0x1A;
constexpr uint8_t KEY_C = 0x06;
constexpr uint8_t KEY_SPACE = 0x2C;
constexpr uint8_t MOD_LSHIFT = 0x02;

void expect_report(uint8_t modifiers, uint8_t first, uint8_t second = 0)
{
    uint8_t report[8] = {};
    assert(apex_runtime_take_keyboard_report(report));
    if (report[0] != modifiers || report[2] != first || report[3] != second) {
        fprintf(stderr, "report mismatch: got mod=%u first=%u second=%u; want mod=%u first=%u second=%u\n",
                report[0], report[2], report[3], modifiers, first, second);
        exit(1);
    }
    assert(report[0] == modifiers);
    assert(report[1] == 0);
    assert(report[2] == first);
    assert(report[3] == second);
    for (size_t index = 4; index < sizeof(report); ++index) assert(report[index] == 0);
}

void expect_no_report()
{
    uint8_t report[8] = {};
    assert(!apex_runtime_take_keyboard_report(report));
}

void tick_and_expect(int64_t now_us, uint8_t modifiers, uint8_t first,
                     uint8_t second = 0)
{
    apex_runtime_tick(now_us);
    expect_report(modifiers, first, second);
}

void reset_runtime_for_test()
{
    apex_runtime_reset();
    uint8_t release[8] = {};
    (void)apex_runtime_take_keyboard_report(release);
}

void test_repeated_e_runs_until_bind_release()
{
    reset_runtime_for_test();
    apex_runtime_on_keyboard_binding(1, true, 100);
    tick_and_expect(100, 0, KEY_E);

    apex_runtime_tick(4099);
    expect_no_report();
    tick_and_expect(4100, 0, 0);
    apex_runtime_tick(9099);
    expect_no_report();
    tick_and_expect(9100, 0, KEY_E);

    apex_runtime_on_keyboard_binding(1, false, 9200);
    expect_report(0, 0);
    apex_runtime_tick(20000);
    expect_no_report();
}

void test_movement_sequence_repeats_while_held()
{
    reset_runtime_for_test();
    apex_runtime_on_keyboard_binding(2, true, 0);
    tick_and_expect(0, 0, KEY_SPACE);
    tick_and_expect(4000, 0, 0);
    tick_and_expect(8000, MOD_LSHIFT, 0);
    tick_and_expect(12000, MOD_LSHIFT, KEY_W);
    tick_and_expect(16000, MOD_LSHIFT, 0);
    tick_and_expect(20000, MOD_LSHIFT, KEY_W);
    tick_and_expect(24000, MOD_LSHIFT, 0);
    tick_and_expect(28000, MOD_LSHIFT, KEY_W);
    tick_and_expect(32000, MOD_LSHIFT, 0);
    tick_and_expect(36000, 0, 0);
    tick_and_expect(40000, 0, KEY_SPACE);

    apex_runtime_on_keyboard_binding(2, false, 40100);
    expect_report(0, 0);
    apex_runtime_tick(50000);
    expect_no_report();
}

void test_superglide_orders_space_c_and_neutral()
{
    reset_runtime_for_test();
    apex_runtime_on_keyboard_binding(9, true, 100);
    tick_and_expect(100, 0, KEY_SPACE);
    tick_and_expect(4100, 0, KEY_SPACE, KEY_C);
    tick_and_expect(8100, 0, KEY_SPACE);
    tick_and_expect(12100, 0, 0);
    apex_runtime_tick(20000);
    expect_no_report();
}

void test_quick_rope_triggers_once_on_shift_e_press()
{
    reset_runtime_for_test();
    apex_runtime_on_keyboard_binding(5, true, 0);
    apex_runtime_on_keyboard_binding(6, true, 100);
    tick_and_expect(100, 0, KEY_SPACE);
    tick_and_expect(4100, 0, 0);
    tick_and_expect(8100, 0, KEY_SPACE);
    tick_and_expect(12100, 0, 0);
    tick_and_expect(16100, 0, KEY_SPACE);
    tick_and_expect(20100, 0, 0);

    apex_runtime_tick(30000);
    expect_no_report();
    apex_runtime_on_keyboard_binding(6, false, 30100);
    apex_runtime_tick(40000);
    expect_no_report();
}

void test_one_shot_preempts_and_held_action_resumes()
{
    reset_runtime_for_test();
    apex_runtime_on_keyboard_binding(1, true, 0);
    tick_and_expect(0, 0, KEY_E);

    apex_runtime_on_keyboard_binding(9, true, 100);
    expect_report(0, 0);
    apex_runtime_tick(4099);
    expect_no_report();
    tick_and_expect(4100, 0, KEY_SPACE);
    tick_and_expect(8100, 0, KEY_SPACE, KEY_C);
    tick_and_expect(12100, 0, KEY_SPACE);
    tick_and_expect(16100, 0, 0);
    tick_and_expect(20100, 0, KEY_E);
}

void test_context_reset_releases_generated_keys()
{
    reset_runtime_for_test();
    apex_runtime_on_keyboard_binding(1, true, 0);
    tick_and_expect(0, 0, KEY_E);
    apex_runtime_reset();
    expect_report(0, 0);

    ApexRuntimeSnapshot snapshot = {};
    assert(apex_runtime_take_runtime_change(&snapshot));
    assert(snapshot.phase == 0);
    assert(snapshot.keys_released);
}

} // namespace

int main()
{
    test_repeated_e_runs_until_bind_release();
    test_movement_sequence_repeats_while_held();
    test_superglide_orders_space_c_and_neutral();
    test_quick_rope_triggers_once_on_shift_e_press();
    test_one_shot_preempts_and_held_action_resumes();
    test_context_reset_releases_generated_keys();
    return 0;
}
