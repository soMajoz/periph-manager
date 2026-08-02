/*
 * ═══════════════════════════════════════════════════════════════════════════
 *  SakuraBot — ESP32-S3 High-Speed Recoil Compensation Engine & Corsair Stealth Mouse
 *  Hardware: ESP32-S3 DevKitC-1 (240MHz Dual-Core Architecture)
 *  Emulating: Corsair Katar Pro Gaming Mouse (VID: 0x1B1C, PID: 0x1B79)
 * ═══════════════════════════════════════════════════════════════════════════
 */

#include <Arduino.h>
#include "USB.h"
#include "USBHID.h"
#include "USBHIDMouse.h"

USBHIDMouse Mouse;

const int CMD_BUF_SIZE = 64;
char cmd_buffer[CMD_BUF_SIZE];
int  cmd_len = 0;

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
      // With ESP32-S3 240MHz processing speed, execute high-precision sub-stepping
      while (dx > 0 || dy > 0 || dx < 0 || dy < 0) {
        int step_x = (dx > 127) ? 127 : ((dx < -127) ? -127 : dx);
        int step_y = (dy > 127) ? 127 : ((dy < -127) ? -127 : dy);
        Mouse.move((int8_t)step_x, (int8_t)step_y, 0);
        dx -= step_x;
        dy -= step_y;
      }
    }
  }
  else if (cmd[0] == 'P' || cmd[0] == 'p') {
    Serial.println("OK_SAKURA_V2");
  }
  else if (cmd[0] == 'R' || cmd[0] == 'r') {
    Serial.println("OK");
  }
}

void setup() {
  // Initialize UART serial on COM port at high speed
  Serial.begin(115200);
  Serial.setTimeout(2);

  // Configure hardware USB descriptors to exactly mimic Corsair Katar Pro Gaming Mouse
  USB.VID(0x1B1C);
  USB.PID(0x1B79);
  USB.manufacturerName("Corsair");
  USB.productName("Corsair Katar Pro Gaming Mouse");
  USB.serialNumber("1B1B2024090001"); // Realistic Corsair hex serial pattern

  // Initialize Native USB HID Mouse service on the ESP32-S3 "USB / OTG" hardware port
  Mouse.begin();
  USB.begin();

  cmd_len = 0;
}

void loop() {
  while (Serial.available() > 0) {
    char c = Serial.read();
    if (c == '\n' || c == '\r') {
      if (cmd_len > 0) {
        cmd_buffer[cmd_len] = '\0';
        processCommand(cmd_buffer);
        cmd_len = 0;
      }
    } else {
      if (cmd_len < CMD_BUF_SIZE - 1) {
        cmd_buffer[cmd_len++] = c;
      } else {
        cmd_len = 0; // Buffer overflow protection
      }
    }
  }
}
