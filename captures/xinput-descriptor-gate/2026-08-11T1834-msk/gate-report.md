# XInput descriptor gate — 2026-08-11 18:34 MSK

## Firmware image

- Source: `firmware/rp2040_mouse_bridge/build/rp2040_mouse_bridge.uf2`
- Size: 78,848 bytes
- BOOTSEL target: the only mounted `RPI-RP2` volume, verified through `INFO_UF2.TXT`
- Device identity: `VID_046D&PID_C08B&REV_2704`, serial `1578325AA64B`

## Get-PnpDevice

```text
Status  Class         Instance
OK      HIDClass      USB\VID_046D&PID_C08B&MI_00\6&6045CFA&0&0000
OK      HIDClass      USB\VID_046D&PID_C08B&MI_01\6&6045CFA&0&0001
OK      HIDClass      USB\VID_046D&PID_C08B&MI_02\6&6045CFA&0&0002
OK      XnaComposite  USB\VID_046D&PID_C08B&MI_03\6&6045CFA&0&0003
OK      HIDClass      USB\VID_046D&PID_C08B&IG_01\7&2FE41E72&0&01
```

No present child device exists for MI_04, MI_05, or MI_06; the IAD groups
MI_03..MI_06 into the one XInput function above.

## pnputil XnaComposite

```text
Instance ID:         USB\VID_046D&PID_C08B&MI_03\6&6045cfa&0&0003
Device Description:  Xbox 360 Controller for Windows
Class Name:          XnaComposite
Manufacturer Name:   Microsoft
Status:              Started
Driver Name:         xusb22.inf
Hardware ID:         USB\VID_046D&PID_C08B&REV_2704&MI_03
Compatible ID:       USB\MS_COMP_XUSB10
Service:             xusb22
Problem code:        0
Driver version:      10.0.26100.8737
Driver provider:     Microsoft
Driver stack:        xusb22, usbccgp
```

## pnputil HIDClass

```text
USB\VID_046D&PID_C08B&MI_00\6&6045cfa&0&0000  Started  input.inf
USB\VID_046D&PID_C08B&MI_01\6&6045cfa&0&0001  Started  hidserv.inf
USB\VID_046D&PID_C08B&MI_02\6&6045cfa&0&0002  Started  input.inf
USB\VID_046D&PID_C08B&IG_01\7&2fe41e72&0&01    Started  input.inf
```

## USB descriptor dump

```text
device_descriptor LENGTH=18
0000: 12 01 00 02 00 00 00 40 6D 04 8B C0 04 27 01 02
0010: 03 01

configuration_descriptor LENGTH=243
0000: 09 02 F3 00 07 01 04 A0 96 09 04 00 00 01 03 01
0010: 02 00 09 21 11 01 00 01 22 49 00 07 05 81 03 08
0020: 00 01 09 04 01 00 02 03 00 00 00 09 21 11 01 00
0030: 01 22 BB 00 07 05 02 03 14 00 01 07 05 82 03 14
0040: 00 01 09 04 02 00 01 03 01 01 00 09 21 11 01 00
0050: 01 22 3F 00 07 05 83 03 08 00 01 08 0B 03 04 FF
0060: 5D 01 00 09 04 03 00 02 FF 5D 01 00 11 21 00 01
0070: 01 25 84 14 00 00 00 00 13 04 08 00 00 07 05 04
0080: 03 20 00 08 07 05 84 03 20 00 01 09 04 04 00 04
0090: FF 5D 03 00 1B 21 00 01 01 01 85 40 01 05 20 16
00A0: 86 00 00 00 00 00 00 16 06 00 00 00 00 00 00 07
00B0: 05 05 03 20 00 04 07 05 85 03 20 00 02 07 05 06
00C0: 03 20 00 10 07 05 86 03 20 00 40 09 04 05 00 01
00D0: FF 5D 02 00 09 21 00 01 01 22 87 03 00 07 05 87
00E0: 03 20 00 10 09 04 06 00 00 FF FD 13 00 06 41 00
00F0: 01 01 03

pm_ms_os_10_compat_id_descriptor LENGTH=40
0000: 28 00 00 00 00 01 04 00 01 00 00 00 00 00 00 00
0010: 03 01 58 55 53 42 31 30 00 00 00 00 00 00 00 00
0020: 00 00 00 00 00 00 00 00
```

## Runtime gate

```text
XInputGetState: index=0, samples=250, non-neutral=0
PM1 hidden capability/command loop: PASS
Mouse/Joystick switch: PASS
Rust/Apex switch and event-stream soak: PASS
PnP instances before/after all switches: 25/25, diff=0
```

Final ESP host counters after flashing the gated RP2040 image:

```text
ready=1 active=1 kbd_active=1 kbd_sources=3
mouse_reports=10146 kbd_reports=496
mouse_q_drop=0 keyboard_q_drop=0 transfer_err=0
kbd_boot_err=0 kbd_nkro_err=0 kbd_led_ok=19 kbd_led_fail=0
hid_tx_ready=1 hid_link_ready=1
```

No third-party INF, filter, virtual device, or Windows driver was installed.
