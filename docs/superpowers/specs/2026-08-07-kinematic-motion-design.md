# Extended Kinematic Motion Design

## Goal

Add a deterministic velocity/acceleration envelope to the ESP32-S3 trajectory
runtime while keeping the controller the only execution authority. The PC
preview uses the same scalar trajectory specification, but never sends motion
steps to the device.

## Motion model

Each shot keeps its existing target displacement `(target_x, target_y)` and
duration. The normalized progress `u` is transformed with a symmetric
smoothstep envelope `s(u) = u²(3 - 2u)`. The velocity envelope is the
derivative of that curve and therefore starts and ends at zero. Tremor is added
as a bounded, deterministic two-axis offset before converting the position to
integer HID deltas. At `u = 1`, the tremor offset is forced to zero and the
position is forced to the exact target, so every shot preserves its baseline
displacement.

The interpolation window is the complete `shot_period_ms`, not only the
weapon's `attack_ms`. The former attack/pause split is therefore converted into
one continuous path; the next shot begins on the next 1 ms cadence tick. The
desktop preview distributes any fractional remainder across neighboring
steps, so no single boundary step becomes a visible pause.

The envelope is enabled by the existing `humanizer_enabled` setting and its
bounded `humanizer_strength`. No random source, heap allocation, or additional
transport round trip is introduced.

## Accuracy and performance metrics

Host tests compare baseline and extended trajectories per shot:

- exact final displacement equality;
- bounded maximum intermediate deviation;
- unchanged shot count and timing;
- zero deviation when the setting is disabled.

The ESP32 runtime records the maximum calculation time in microseconds, number
of late ticks, and total measured ticks in RAM. `T` reports these values as
optional fields in `PM1 RUNTIME`; legacy clients ignore the extra fields. The
acceptance budget is a calculation below 100 µs per tick on ESP32-S3 with no
late tick at the configured 1 ms cadence in the deterministic benchmark.

## Target measurement

The flashed ESP32-S3 was measured with `KIN BENCH 512`: 512 iterations took
6168 microseconds in total, the slowest measured calculation was 76
microseconds, and zero iterations exceeded the 100 microsecond budget. The
benchmark checksum was 9216.079; it is retained to prevent the compiler from
removing the trajectory work.

## Compatibility

The existing PM1 commands and profile storage format remain unchanged. The
controller continues to apply all movement autonomously after configuration;
the PC and Android clients only mirror state and telemetry.
