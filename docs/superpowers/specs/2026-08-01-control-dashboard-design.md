# Control dashboard redesign

## Goal

Make the native `CONTROL` page a stable, professional peripheral-control dashboard that restores its imported SARA state and exposes per-weapon configuration without horizontal clipping.

## Layout

- Header and four navigation tabs span the window width; every tab has identical width and height.
- At desktop width, the page uses a fixed 40/60 two-column grid with a minimum content width. Below that threshold, it collapses to one vertical column rather than clipping the right side.
- Left column: `DEVICE CONNECTION`, then `MACRO SETTINGS`.
- Right column: `PROFILE LIBRARY`, then `ACTIVE PROFILE MODULES` directly beneath it.
- The profile library is empty until a SARA script loads. Imported profiles use a consistent two-column card grid.

## Profile interaction

- Clicking any area of a profile card except its bind control selects that profile.
- Each card has a category icon, name, active state, and a `BIND` action.
- `BIND` enters capture mode. The next keyboard key or supported mouse button becomes the profile activation bind. Escape cancels capture.
- Captured bindings are shown in the card and saved immediately. Duplicate binds are rejected with an inline message.
- Runtime global input handling uses the stored bind mapping to switch the active SARA profile when the application window is not focused.

## Settings and persistence

- Global `MACRO SETTINGS`: sensitivity, ADS sensitivity, FOV, crouch enablement, crouch key capture, humanizer enablement and strength.
- Per-profile `ACTIVE PROFILE MODULES`: sight, silencer, and muzzle boost. They never appear in the global settings card.
- `%LOCALAPPDATA%\PeripheralManager\control-state.json` stores the SARA script path, selected profile, global settings, profile modules, and profile/crouch binds.
- On launch, a readable stored script path is reloaded and all persisted settings are restored. Missing or invalid paths keep the dashboard usable and show a non-blocking notice.

## Validation

- Unit tests cover state-file round-tripping, persisted profile settings, and bind normalization/duplicate rejection.
- Manual UI verification covers profile selection, capture cancellation, key/mouse capture, restart restoration, and narrow-window single-column layout.
