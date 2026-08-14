# Rust Trajectory Humanization Design

## Goal

Add bounded trajectory variation to the ESP32-S3 Rust recoil runtime while
keeping the controller the only execution authority. The PC mirror exists for
verification and never sends trajectory steps to the device.

## Motion model

This is not the classic WindMouse algorithm and does not use its gravity/wind
cursor simulation. The active runtime uses cubic Hermite segments. The end
velocity of one recoil-table segment becomes the start velocity of the next,
which removes the artificial velocity reset at point boundaries. A bounded
10 Hz two-axis tremor is multiplied by an envelope that is exactly zero at
both ends, so it cannot change a segment endpoint.

The interpolation window is the complete `shot_period_ms`, not only the old
`attack_ms` window. The next segment begins on the next 1 ms cadence tick.

## Recoil-table endpoint randomization

Before each spray, the controller precomputes one two-axis offset per table
endpoint in a fixed 512-entry array. A point is sampled inside a disk; its
maximum radius is:

`(0.75 + 0.75 × strength) × (0.15 + 0.85 × smootherstep(spray progress))`

With the allowed strength range `0.1..2.0`, the late-spray radius is at most
2.25 integer HID units. Early points use only 15 percent of that bound.
Offsets are applied to absolute cumulative endpoints, not added to each shot's
delta, so they cannot accumulate into a random walk or progressively move the
whole table away from its baseline. A new seed is used for every spray.

Precomputation runs once in the existing start-delay window and never in the
1 ms motion tick. It uses fixed storage, xorshift32 and rejection sampling;
there is no heap allocation, system RNG call, or transport round trip.

## Accuracy and performance metrics

Host and native tests verify:

- exact Hermite segment endpoints and velocity continuity;
- bounded intermediate tremor;
- endpoint randomization within its per-shot disk;
- increasing statistical spread later in a spray;
- no cumulative random-walk drift;
- unchanged behavior when trajectory humanization is disabled.

The ESP32 runtime records tick time, late ticks and precomputation time in RAM.
`T` reports `kin_*` and `rand_prepare_*`; `KIN BENCH` also reports
`prepare_512_us`. The acceptance budget remains below 100 microseconds for an
active trajectory tick. Legacy clients ignore the extra fields.

The earlier benchmark measured a retired smootherstep helper and therefore is
not evidence for the active path. The current benchmark calls the same Hermite
function as live execution and separately times preparation of all 512 random
offsets. On-device values must be collected after flashing the current build.

## Compatibility

The existing PM1 commands and profile storage format remain unchanged. The
controller continues to apply all movement autonomously after configuration;
the PC and Android clients only mirror state and telemetry.
