/*
 * SakuraBot ESP32-S3 HID controller with transactional Peripheral Manager state storage.
 * The PM1 protocol stores desktop configuration in LittleFS without changing USB HID behavior.
 */

#include <Arduino.h>
#include <LittleFS.h>
#include <Preferences.h>
#include <libb64/cdecode.h>
#include <libb64/cencode.h>
#include "USB.h"
#include "USBHID.h"
#include "USBHIDMouse.h"

USBHIDMouse Mouse;
Preferences preferences;

constexpr size_t CMD_BUF_SIZE = 384;
constexpr size_t PM1_MAX_DECODED_CHUNK = 180;
constexpr char SLOT_A[] = "/pm-state-a.json";
constexpr char SLOT_B[] = "/pm-state-b.json";

char cmd_buffer[CMD_BUF_SIZE];
size_t cmd_len = 0;
bool storage_ready = false;

enum UploadState { IDLE, RECEIVING };
UploadState upload_state = IDLE;
File upload_file;
char upload_slot = 'a';
uint32_t upload_expected_length = 0;
uint32_t upload_expected_crc = 0;
uint32_t upload_received = 0;

void sendError(const char* code, const char* detail) {
  Serial.print("PM1 ERROR ");
  Serial.print(code);
  Serial.print(" ");
  Serial.println(detail);
}

void skipSpaces(char*& value) {
  while (*value == ' ' || *value == '\t') value++;
}

bool parseUint32(char*& value, uint32_t& output) {
  skipSpaces(value);
  if (*value < '0' || *value > '9') return false;
  char* end = nullptr;
  unsigned long parsed = strtoul(value, &end, 10);
  if (end == value || parsed > UINT32_MAX) return false;
  value = end;
  output = static_cast<uint32_t>(parsed);
  return true;
}

const char* pathForSlot(char slot) {
  return slot == 'b' ? SLOT_B : SLOT_A;
}

const char* lengthKeyForSlot(char slot) {
  return slot == 'b' ? "b_len" : "a_len";
}

const char* crcKeyForSlot(char slot) {
  return slot == 'b' ? "b_crc" : "a_crc";
}

const char* versionKeyForSlot(char slot) {
  return slot == 'b' ? "b_ver" : "a_ver";
}

char configuredActiveSlot() {
  String slot = preferences.getString("active", "");
  return slot == "b" ? 'b' : 'a';
}

uint32_t crc32Update(uint32_t crc, uint8_t value) {
  crc ^= value;
  for (uint8_t index = 0; index < 8; ++index) {
    crc = (crc & 1) ? (crc >> 1) ^ 0xEDB88320UL : crc >> 1;
  }
  return crc;
}

uint32_t crc32File(const char* path) {
  File source = LittleFS.open(path, FILE_READ);
  if (!source) return 0;
  uint32_t crc = 0xFFFFFFFFUL;
  uint8_t buffer[128];
  while (source.available()) {
    size_t count = source.read(buffer, sizeof(buffer));
    for (size_t index = 0; index < count; ++index) {
      crc = crc32Update(crc, buffer[index]);
    }
  }
  source.close();
  return ~crc;
}

bool slotIsValid(char slot) {
  if (!storage_ready || preferences.getUChar(versionKeyForSlot(slot), 0) != 1) return false;
  uint32_t expected_length = preferences.getULong(lengthKeyForSlot(slot), 0);
  uint32_t expected_crc = preferences.getULong(crcKeyForSlot(slot), 0);
  File source = LittleFS.open(pathForSlot(slot), FILE_READ);
  if (!source) return false;
  uint32_t actual_length = source.size();
  source.close();
  return actual_length == expected_length && crc32File(pathForSlot(slot)) == expected_crc;
}

bool activeArchive(char& slot, uint32_t& length, uint32_t& crc) {
  slot = configuredActiveSlot();
  if (!slotIsValid(slot)) return false;
  length = preferences.getULong(lengthKeyForSlot(slot), 0);
  crc = preferences.getULong(crcKeyForSlot(slot), 0);
  return true;
}

void resetUpload(bool remove_file) {
  if (upload_file) upload_file.close();
  if (remove_file && storage_ready) LittleFS.remove(pathForSlot(upload_slot));
  upload_state = IDLE;
  upload_expected_length = 0;
  upload_expected_crc = 0;
  upload_received = 0;
}

bool isBase64Payload(const char* payload) {
  size_t length = strlen(payload);
  if (length == 0 || length % 4 != 0) return false;
  for (size_t index = 0; index < length; ++index) {
    char value = payload[index];
    if (!(value >= 'A' && value <= 'Z') && !(value >= 'a' && value <= 'z') &&
        !(value >= '0' && value <= '9') && value != '+' && value != '/' && value != '=') {
      return false;
    }
    if (value == '=' && index + 2 < length) return false;
  }
  return true;
}

void sendCapabilities() {
  if (!storage_ready) {
    sendError("STORAGE", "LittleFS unavailable");
    return;
  }
  char slot = 'a';
  uint32_t active_length = 0;
  uint32_t active_crc = 0;
  bool has_active = activeArchive(slot, active_length, active_crc);
  size_t total = LittleFS.totalBytes();
  size_t free_bytes = total - LittleFS.usedBytes();
  Serial.printf("PM1 CAPS %u %u %u %u\n",
    static_cast<unsigned>(total),
    static_cast<unsigned>(free_bytes),
    has_active ? static_cast<unsigned>(active_length) : 0U,
    has_active ? static_cast<unsigned>(active_crc) : 0U);
}

void startUpload(char* payload) {
  if (!storage_ready) {
    sendError("STORAGE", "LittleFS unavailable");
    return;
  }
  if (upload_state != IDLE) {
    sendError("STATE", "upload already active");
    return;
  }
  uint32_t length = 0;
  uint32_t crc = 0;
  if (!parseUint32(payload, length) || !parseUint32(payload, crc)) {
    sendError("ARGUMENT", "W requires length and crc");
    return;
  }
  skipSpaces(payload);
  if (*payload != '\0' || length == 0) {
    sendError("ARGUMENT", "invalid archive metadata");
    return;
  }
  size_t free_bytes = LittleFS.totalBytes() - LittleFS.usedBytes();
  if (length > free_bytes) {
    sendError("SPACE", "archive exceeds free storage");
    return;
  }

  char active = configuredActiveSlot();
  upload_slot = active == 'a' ? 'b' : 'a';
  LittleFS.remove(pathForSlot(upload_slot));
  upload_file = LittleFS.open(pathForSlot(upload_slot), FILE_WRITE);
  if (!upload_file) {
    sendError("WRITE", "cannot open inactive slot");
    return;
  }
  upload_expected_length = length;
  upload_expected_crc = crc;
  upload_received = 0;
  upload_state = RECEIVING;
  Serial.printf("PM1 READY %c\n", upload_slot);
}

void appendUpload(char* payload) {
  if (upload_state != RECEIVING || !upload_file) {
    sendError("STATE", "no upload active");
    return;
  }
  skipSpaces(payload);
  if (!isBase64Payload(payload)) {
    resetUpload(true);
    sendError("BASE64", "invalid data");
    return;
  }
  uint8_t decoded[PM1_MAX_DECODED_CHUNK + 1];
  int decoded_length = base64_decode_chars(payload, strlen(payload), reinterpret_cast<char*>(decoded));
  if (decoded_length <= 0 || decoded_length > static_cast<int>(PM1_MAX_DECODED_CHUNK)) {
    resetUpload(true);
    sendError("BASE64", "invalid decoded length");
    return;
  }
  if (upload_received > upload_expected_length || static_cast<uint32_t>(decoded_length) > upload_expected_length - upload_received) {
    resetUpload(true);
    sendError("LENGTH", "archive exceeds announced length");
    return;
  }
  if (upload_file.write(decoded, decoded_length) != static_cast<size_t>(decoded_length)) {
    resetUpload(true);
    sendError("WRITE", "cannot append archive");
    return;
  }
  upload_received += static_cast<uint32_t>(decoded_length);
  Serial.printf("PM1 NEXT %u\n", static_cast<unsigned>(upload_received));
}

void finalizeUpload() {
  if (upload_state != RECEIVING) {
    sendError("STATE", "no upload active");
    return;
  }
  upload_file.close();
  bool valid = upload_received == upload_expected_length && crc32File(pathForSlot(upload_slot)) == upload_expected_crc;
  if (!valid) {
    resetUpload(true);
    sendError("CRC", "archive validation failed");
    return;
  }

  preferences.putULong(lengthKeyForSlot(upload_slot), upload_expected_length);
  preferences.putULong(crcKeyForSlot(upload_slot), upload_expected_crc);
  preferences.putUChar(versionKeyForSlot(upload_slot), 1);
  preferences.putString("active", upload_slot == 'b' ? "b" : "a");

  uint32_t length = upload_expected_length;
  uint32_t crc = upload_expected_crc;
  resetUpload(false);
  Serial.printf("PM1 SAVED %u %u\n", static_cast<unsigned>(length), static_cast<unsigned>(crc));
}

void sendActiveArchive() {
  if (!storage_ready) {
    sendError("STORAGE", "LittleFS unavailable");
    return;
  }
  char slot = 'a';
  uint32_t length = 0;
  uint32_t crc = 0;
  if (!activeArchive(slot, length, crc)) {
    Serial.println("PM1 EMPTY");
    return;
  }
  File source = LittleFS.open(pathForSlot(slot), FILE_READ);
  if (!source) {
    sendError("READ", "active archive cannot open");
    return;
  }
  Serial.printf("PM1 DATA %u %u\n", static_cast<unsigned>(length), static_cast<unsigned>(crc));
  uint8_t raw[PM1_MAX_DECODED_CHUNK];
  while (source.available()) {
    size_t count = source.read(raw, sizeof(raw));
    char encoded[base64_encode_expected_len(count) + 1];
    int encoded_length = base64_encode_chars(reinterpret_cast<const char*>(raw), count, encoded);
    encoded[encoded_length] = '\0';
    Serial.print("D ");
    Serial.println(encoded);
  }
  source.close();
  Serial.println("PM1 END");
}

void processCommand(char* cmd) {
  if (cmd[0] == '\0') return;

  if (cmd[0] == 'M' || cmd[0] == 'm') {
    long dx = 0;
    long dy = 0;
    char* ptr = &cmd[1];
    while (*ptr == ' ' || *ptr == '\t') ptr++;
    dx = strtol(ptr, &ptr, 10);
    while (*ptr == ' ' || *ptr == '\t') ptr++;
    dy = strtol(ptr, &ptr, 10);
    if (dx != 0 || dy != 0) {
      while (dx > 0 || dy > 0 || dx < 0 || dy < 0) {
        int step_x = (dx > 127) ? 127 : ((dx < -127) ? -127 : dx);
        int step_y = (dy > 127) ? 127 : ((dy < -127) ? -127 : dy);
        Mouse.move(static_cast<int8_t>(step_x), static_cast<int8_t>(step_y), 0);
        dx -= step_x;
        dy -= step_y;
      }
    }
  } else if (strcmp(cmd, "P") == 0 || strcmp(cmd, "p") == 0) {
    Serial.println("OK_SAKURA_V2");
  } else if (strcmp(cmd, "R") == 0 || strcmp(cmd, "r") == 0) {
    Serial.println("OK");
  } else if (strcmp(cmd, "Q") == 0 || strcmp(cmd, "q") == 0) {
    sendCapabilities();
  } else if (cmd[0] == 'W' || cmd[0] == 'w') {
    startUpload(&cmd[1]);
  } else if (cmd[0] == 'D' || cmd[0] == 'd') {
    appendUpload(&cmd[1]);
  } else if (strcmp(cmd, "E") == 0 || strcmp(cmd, "e") == 0) {
    finalizeUpload();
  } else if (strcmp(cmd, "G") == 0 || strcmp(cmd, "g") == 0) {
    sendActiveArchive();
  } else {
    sendError("COMMAND", "unsupported");
  }
}

void setup() {
  Serial.begin(115200);
  Serial.setTimeout(2);
  storage_ready = LittleFS.begin(false, "/littlefs", 10, "spiffs");
  preferences.begin("periphmgr", false);

  USB.VID(0x1B1C);
  USB.PID(0x1B79);
  USB.manufacturerName("Corsair");
  USB.productName("Corsair Katar Pro Gaming Mouse");
  USB.serialNumber("1B1B2024090001");

  Mouse.begin();
  USB.begin();
  cmd_len = 0;
}

void loop() {
  while (Serial.available() > 0) {
    char value = static_cast<char>(Serial.read());
    if (value == '\n' || value == '\r') {
      if (cmd_len > 0) {
        cmd_buffer[cmd_len] = '\0';
        processCommand(cmd_buffer);
        cmd_len = 0;
      }
    } else if (cmd_len < CMD_BUF_SIZE - 1) {
      cmd_buffer[cmd_len++] = value;
    } else {
      cmd_len = 0;
      sendError("LINE", "command too long");
    }
  }
}

