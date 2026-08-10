#include "hid_keyboard_bindings.h"

#include <stddef.h>

static const char *const LETTERS[] = {
    "A", "B", "C", "D", "E", "F", "G", "H", "I", "J", "K", "L", "M",
    "N", "O", "P", "Q", "R", "S", "T", "U", "V", "W", "X", "Y", "Z",
};

static const char *const DIGITS[] = {
    "1", "2", "3", "4", "5", "6", "7", "8", "9", "0",
};

static const char *const FUNCTION_KEYS[] = {
    "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "F11", "F12",
    "F13", "F14", "F15", "F16", "F17", "F18", "F19", "F20", "F21", "F22", "F23", "F24",
};

static const char *const NUMPAD_DIGITS[] = {
    "NumPad 1", "NumPad 2", "NumPad 3", "NumPad 4", "NumPad 5",
    "NumPad 6", "NumPad 7", "NumPad 8", "NumPad 9", "NumPad 0",
};

const char *pm_hid_keyboard_usage_label(uint8_t usage)
{
    if (usage >= 0x04 && usage <= 0x1D) {
        return LETTERS[usage - 0x04];
    }
    if (usage >= 0x1E && usage <= 0x27) {
        return DIGITS[usage - 0x1E];
    }
    if (usage >= 0x3A && usage <= 0x45) {
        return FUNCTION_KEYS[usage - 0x3A];
    }
    if (usage >= 0x59 && usage <= 0x62) {
        return NUMPAD_DIGITS[usage - 0x59];
    }
    if (usage >= 0x68 && usage <= 0x73) {
        return FUNCTION_KEYS[12 + usage - 0x68];
    }

    switch (usage) {
        case 0x28: return "Enter";
        case 0x29: return "Escape";
        case 0x2A: return "Backspace";
        case 0x2B: return "Tab";
        case 0x2C: return "Space";
        case 0x2D: return "Minus";
        case 0x2E: return "Equal";
        case 0x2F: return "Left Bracket";
        case 0x30: return "Right Bracket";
        case 0x31: return "Backslash";
        case 0x32: return "Non-US Hash";
        case 0x33: return "Semicolon";
        case 0x34: return "Apostrophe";
        case 0x35: return "Grave";
        case 0x36: return "Comma";
        case 0x37: return "Period";
        case 0x38: return "Slash";
        case 0x39: return "Caps Lock";
        case 0x46: return "Print Screen";
        case 0x47: return "Scroll Lock";
        case 0x48: return "Pause";
        case 0x49: return "Insert";
        case 0x4A: return "Home";
        case 0x4B: return "Page Up";
        case 0x4C: return "Delete";
        case 0x4D: return "End";
        case 0x4E: return "Page Down";
        case 0x4F: return "Right";
        case 0x50: return "Left";
        case 0x51: return "Down";
        case 0x52: return "Up";
        case 0x53: return "Num Lock";
        case 0x54: return "NumPad /";
        case 0x55: return "NumPad *";
        case 0x56: return "NumPad -";
        case 0x57: return "NumPad +";
        case 0x58: return "NumPad Enter";
        case 0x63: return "NumPad .";
        case 0x64: return "Non-US Backslash";
        case 0x65: return "Application";
        case 0x66: return "Power";
        case 0x67: return "NumPad Equal";
        case 0x74: return "Execute";
        case 0x75: return "Help";
        case 0x76: return "Menu";
        case 0x77: return "Select";
        case 0x78: return "Stop";
        case 0x79: return "Again";
        case 0x7A: return "Undo";
        case 0x7B: return "Cut";
        case 0x7C: return "Copy";
        case 0x7D: return "Paste";
        case 0x7E: return "Find";
        case 0x7F: return "Mute";
        case 0x80: return "Volume Up";
        case 0x81: return "Volume Down";
        case 0xE0: return "Left Ctrl";
        case 0xE1: return "Left Shift";
        case 0xE2: return "Left Alt";
        case 0xE3: return "Left GUI";
        case 0xE4: return "Right Ctrl";
        case 0xE5: return "Right Shift";
        case 0xE6: return "Right Alt";
        case 0xE7: return "Right GUI";
        default: return NULL;
    }
}
