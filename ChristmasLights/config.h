// Christmas Lights - settings
// Change values here; everything else reads from this file.
#pragma once
#include <Arduino.h>
#include <Adafruit_NeoPixel.h>

// ---- LED string ----
const int LED_PIN   = 0;    // GP0 = physical pin 1
const int LED_COUNT = 50;   // Pimoroni 5 m RGB LED Wire (copper version)
#define LED_TYPE (NEO_GRB + NEO_KHZ800)   // colour order confirmed GRB

// ---- Bluetooth ----
// The name the phone sees when it looks for the lights.
const char *const BT_NAME = "Christmas Lights";

// ---- Mode button (optional) ----
// Button between this pin and GND steps to the next energy level.
// Safe to leave unconnected.
const int BUTTON_PIN = 20;  // GP20 = physical pin 26

// ---- Brightness ----
// The cap is the brightest the lights will ever go (0-255).
//   25  = about 10%, safe when powered from the PC's USB port
//   102 = about 40%, use once the external 5 V supply is connected
const uint8_t BRIGHTNESS_CAP = 25;
const uint8_t DEFAULT_BRIGHTNESS_PCT = 100;  // percent of the cap at start-up

// ---- Timing ----
const uint32_t FRAME_MS       = 33;      // about 30 frames per second
const uint32_t AUTO_ROTATE_MS = 60000;   // change effect every 60 s in auto mode

// ---- Timer defaults (GMT, used until changed from the phone) ----
const uint16_t DEFAULT_ON_MIN  = 16 * 60;   // 4 pm
const uint16_t DEFAULT_OFF_MIN = 23 * 60;   // 11 pm

// ---- Fireplace layout (used by the music quiz) ----
// The string starts at the bottom RIGHT, goes up the right side, across the
// top, and down the left side. Change these if the corners land in the wrong
// place when fitted (send 'f' to show each side in its own colour).
// FIRE_SKIP lights at EACH end of the string are never used (always off),
// because the fireplace is shorter than the string's sides.
// FIRE_SKIP x 2 + the three side numbers must add up to LED_COUNT.
const uint8_t FIRE_SKIP  = 4;    // unused LEDs at each end of the string
const uint8_t FIRE_RIGHT = 13;   // LEDs up the right side
const uint8_t FIRE_TOP   = 16;   // LEDs across the top
const uint8_t FIRE_LEFT  = 13;   // LEDs down the left side
const int LED_USED = LED_COUNT - 2 * FIRE_SKIP;   // lights round the fireplace

// ---- Nightly restart ----
// After running for days the Pico's Bluetooth can get stuck (the phone
// connects, then drops within a couple of seconds). To prevent this the Pico
// restarts itself once a night while the lights are off. It keeps its
// settings and the time, so nobody needs to reconnect.
const bool     NIGHTLY_RESTART       = true;
const uint16_t RESTART_AFTER_OFF_MIN = 5;        // minutes after the timer's off time
const uint16_t RESTART_NO_TIMER_MIN  = 4 * 60;   // 4 am, when the timer is switched off
const uint32_t RESTART_QUIET_MS      = 10UL * 60 * 1000;  // wait until the phone has been idle 10 min

// ---- Saved settings ----
// Changes are saved to flash a few seconds after the last command, so a
// burst of button presses only causes one write.
const uint32_t SAVE_DELAY_MS = 5000;
