#include "apex_runtime.hpp"

#include <assert.h>
#include <stdint.h>
#include <string.h>

namespace {

constexpr uint8_t KEY_SPACE = 0x2C;
constexpr uint8_t KEY_W = 0x1A;
constexpr uint8_t MOD_LSHIFT = 0x02;

void expect_report(uint8_t modifiers, uint8_t first)
{
    uint8_t report[8] = {};
    assert(apex_runtime_take_keyboard_report(report));
    assert(report[0] == modifiers);
    assert(report[1] == 0);
    assert(report[2] == first);
    for (size_t index = 3; index < sizeof(report); ++index) assert(report[index] == 0);
}

void expect_no_report()
{
    uint8_t report[8] = {};
    assert(!apex_runtime_take_keyboard_report(report));
}

void test_generated_sequence_holds_every_edge_for_six_milliseconds()
{
    apex_runtime_reset();
    apex_runtime_on_keyboard_binding(2, true);

    apex_runtime_tick(100);
    expect_report(0, KEY_SPACE);

    apex_runtime_tick(6099);
    expect_no_report();
    apex_runtime_tick(6100);
    expect_report(MOD_LSHIFT, KEY_SPACE);

    apex_runtime_tick(12099);
    expect_no_report();
    apex_runtime_tick(12100);
    expect_report(MOD_LSHIFT, KEY_W);

    apex_runtime_tick(18100);
    expect_report(0, 0);
    ApexRuntimeSnapshot snapshot = {};
    assert(apex_runtime_take_runtime_change(&snapshot));
    assert(snapshot.phase == 0);
    assert(snapshot.keys_released);
}

} // namespace

int main()
{
    test_generated_sequence_holds_every_edge_for_six_milliseconds();
    return 0;
}
