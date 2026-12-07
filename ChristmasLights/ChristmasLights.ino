// Christmas Lights - modes, timer, saved settings and music quiz
// Board:   Raspberry Pi Pico 2W (Earle Philhower Arduino-Pico core)
// Library: Adafruit NeoPixel
// Tools > IP/Bluetooth Stack must include "Bluetooth".
//
// The lights are always in exactly one MODE. Choosing a mode switches to it
// straight away, whatever was running before.
//
// Commands come from the Serial Monitor (115200 baud) or from the phone page
// over Bluetooth (device name "Christmas Lights"):
//
//   Modes
//     a   Auto           changes effect every minute
//     f   Fireplace      right side red, top green, left side blue
//     C   Carol quiz     N   Nursery rhyme quiz
//     o   Off
//
//   In Auto (choosing a level also switches to Auto)
//     1-5 energy level: effects from that level, in turn
//     s   All: every effect from every level, in random order
//     n   next effect
//
//   In a quiz
//     p   play the tune (lights only)
//     r   reveal: play it on the lights while the phone plays the sound
//     x   next tune
//
//   Settings
//     +  -          brighter / dimmer
//     t             timer on/off
//     S16002300;    set timer: on 16:00, off 23:00 (GMT)
//     T<seconds>;   set the clock (the phone page does this automatically)
//     ?             show help and current status
//     R             restart now (to test the nightly restart)
//
// An optional push button on GP20 to GND steps to the next energy level.
//
// Nightly restart: once a night, 5 minutes after the timer switches the
// lights off (4 am if the timer is off), the Pico restarts itself to keep
// Bluetooth healthy. Settings and the time of day are kept. See config.h.

#include <Adafruit_NeoPixel.h>
#include <EEPROM.h>
#include "config.h"
#include "effects.h"
#include "levels.h"
#include "ble_control.h"
#include "schedule.h"
#include "quiz.h"
#include <hardware/watchdog.h>

Adafruit_NeoPixel strip(LED_COUNT, LED_PIN, LED_TYPE);

// ---- modes ----
enum Mode : uint8_t {
  MODE_AUTO = 0,     // effects change every minute (one level, or All)
  MODE_FIRE,         // fireplace check
  MODE_CAROL,        // carol quiz
  MODE_NURSERY,      // nursery rhyme quiz
  MODE_OFF,
  MODE_COUNT
};
const char *const MODE_NAMES[MODE_COUNT] = {
  "Auto", "Fireplace check", "Carol quiz", "Nursery rhyme quiz", "Off"
};

Mode     mode          = MODE_AUTO;
bool     allLevels     = false;  // Auto picks from all levels in random order

// ---- current state ----
uint8_t  currentLevel  = 0;      // index into LEVELS (0 = level 1)
uint8_t  currentEffect = 0;      // index into that level's effects
uint8_t  brightnessPct = DEFAULT_BRIGHTNESS_PCT;  // percent of BRIGHTNESS_CAP

bool     timerEnabled  = true;
uint16_t onMin         = DEFAULT_ON_MIN;   // minutes since midnight GMT
uint16_t offMin        = DEFAULT_OFF_MIN;
bool     timerPrimed   = false;  // has the timer applied its current state yet?
bool     timerWanted   = false;  // what the timer last asked for
uint32_t lastTimerCheck = 0;

uint32_t effectStart   = 0;
bool     firstFrame    = true;
uint32_t lastFrame     = 0;
bool     lastButton    = HIGH;

bool     saveNeeded    = false;
uint32_t changedAt     = 0;

uint32_t lastCommandAt = 0;      // millis() of the last command from the phone or Serial

// Shuffle all: a shuffled list of every (level, effect) pair.
// Each effect plays once before the list is reshuffled.
const uint8_t MAX_EFFECTS = 64;
uint8_t  bagLevel[MAX_EFFECTS];
uint8_t  bagEffect[MAX_EFFECTS];
uint8_t  bagSize       = 0;
uint8_t  bagPos        = 0;

// Command arguments (for S and T commands)
char     argCmd        = 0;
char     argBuf[16];
uint8_t  argLen        = 0;

bool isQuizMode(Mode m) { return m == MODE_CAROL || m == MODE_NURSERY; }

// ---------------------------------------------------------------------
// Saved settings (flash)
// ---------------------------------------------------------------------

struct SavedSettings {
  uint32_t magic;          // marks valid data
  uint8_t  level;
  uint8_t  effect;
  uint8_t  brightnessPct;
  uint8_t  timerEnabled;
  uint16_t onMin;
  uint16_t offMin;
  uint8_t  off;            // 1 = lights were Off (quizzes and fireplace aren't saved)
  uint8_t  allLevels;
};
const uint32_t SETTINGS_MAGIC = 0x584D4156;  // change to reset saved settings

void loadSettings() {
  SavedSettings s;
  EEPROM.get(0, s);
  if (s.magic != SETTINGS_MAGIC) {
    Serial.println("No saved settings - using defaults");
    return;
  }
  if (s.level < LEVEL_COUNT) {
    currentLevel = s.level;
    if (s.effect < LEVELS[currentLevel].count) currentEffect = s.effect;
  }
  if (s.brightnessPct >= 10 && s.brightnessPct <= 100) brightnessPct = s.brightnessPct;
  timerEnabled = s.timerEnabled;
  if (s.onMin < 1440 && s.offMin < 1440) { onMin = s.onMin; offMin = s.offMin; }
  mode      = s.off == 1 ? MODE_OFF : MODE_AUTO;
  allLevels = s.allLevels == 1;
  Serial.println("Saved settings restored");
}

void saveSettings() {
  SavedSettings s;
  s.magic         = SETTINGS_MAGIC;
  s.level         = currentLevel;
  s.effect        = currentEffect;
  s.brightnessPct = brightnessPct;
  s.timerEnabled  = timerEnabled;
  s.onMin         = onMin;
  s.offMin        = offMin;
  // A quiz or fireplace check isn't restored after a power cut: the lights
  // come back in Auto instead.
  s.off           = mode == MODE_OFF;
  s.allLevels     = allLevels;
  EEPROM.put(0, s);
  EEPROM.commit();
  Serial.println("Settings saved");
}

// Ask for a save a few seconds from now (see SAVE_DELAY_MS).
void markChanged() {
  saveNeeded = true;
  changedAt  = millis();
}

// ---------------------------------------------------------------------
// Status
// ---------------------------------------------------------------------

void applyBrightness() {
  strip.setBrightness((uint16_t)BRIGHTNESS_CAP * brightnessPct / 100);
}

String hhmm(uint16_t minutes) {
  char buf[5];
  snprintf(buf, sizeof(buf), "%02u%02u", minutes / 60, minutes % 60);
  return String(buf);
}

void printStatus() {
  const Level& lv = LEVELS[currentLevel];
  Serial.print("Mode: ");
  Serial.print(MODE_NAMES[mode]);
  if (mode == MODE_AUTO && allLevels) Serial.print(" (All levels)");
  if (mode == MODE_AUTO) {
    Serial.print("  | Level ");
    Serial.print(currentLevel + 1);
    Serial.print(" (");
    Serial.print(lv.name);
    Serial.print(")  Effect: ");
    Serial.print(lv.effects[currentEffect].name);
  }
  Serial.print("  | Brightness ");
  Serial.print(brightnessPct);
  Serial.println("%");

  Serial.print("Timer ");
  Serial.print(timerEnabled ? "ON" : "OFF");
  Serial.print("  on ");
  Serial.print(hhmm(onMin));
  Serial.print(" off ");
  Serial.print(hhmm(offMin));
  Serial.print(" GMT  | Clock ");
  if (scheduleClockSet()) {
    Serial.println(hhmm(scheduleMinuteOfDay()));
  } else {
    Serial.println("not set (connect the phone)");
  }

  // Short status strings for the phone, e.g. "L3 E2 M1 B100"
  bleSetStatus("L" + String(currentLevel + 1) +
               " E" + String(currentEffect + 1) +
               " M" + String((int)mode) +
               " B" + String(brightnessPct) +
               " X" + String(allLevels ? 1 : 0));
  bleSetTimerStatus("T" + String(timerEnabled ? 1 : 0) +
                    " C" + String(scheduleClockSet() ? 1 : 0) +
                    " " + hhmm(onMin) + " " + hhmm(offMin));
}

void printHelp() {
  Serial.println();
  Serial.println("Christmas Lights - commands:");
  Serial.println("  Modes: a auto  f fireplace  C carol quiz  N nursery quiz  o off");
  Serial.print("  1-");
  Serial.print(LEVEL_COUNT);
  Serial.println(" energy level   s  all levels   n  next effect");
  Serial.println("  Quiz:  p play  r reveal  x next tune");
  Serial.println("  +  -  brighter / dimmer     t  timer on/off");
  Serial.println("  S16002300;  set timer on 16:00, off 23:00 (GMT)");
  Serial.println("  ?    this help     R  restart now (test)");
  printStatus();
}

void selectEffect(uint8_t level, uint8_t effect) {
  currentLevel  = level % LEVEL_COUNT;
  currentEffect = effect % LEVELS[currentLevel].count;
  effectStart   = millis();
  firstFrame    = true;
  printStatus();
}

// Fill the list with every effect from every level, then shuffle it.
void refillBag() {
  bagSize = 0;
  for (uint8_t l = 0; l < LEVEL_COUNT; l++) {
    for (uint8_t e = 0; e < LEVELS[l].count && bagSize < MAX_EFFECTS; e++) {
      bagLevel[bagSize]  = l;
      bagEffect[bagSize] = e;
      bagSize++;
    }
  }
  for (int i = bagSize - 1; i > 0; i--) {          // Fisher-Yates shuffle
    int j = random(i + 1);
    uint8_t tl = bagLevel[i];  bagLevel[i]  = bagLevel[j];  bagLevel[j]  = tl;
    uint8_t te = bagEffect[i]; bagEffect[i] = bagEffect[j]; bagEffect[j] = te;
  }
  // Don't start the new round with the effect that's showing now
  if (bagSize > 1 && bagLevel[0] == currentLevel && bagEffect[0] == currentEffect) {
    uint8_t tl = bagLevel[0];  bagLevel[0]  = bagLevel[1];  bagLevel[1]  = tl;
    uint8_t te = bagEffect[0]; bagEffect[0] = bagEffect[1]; bagEffect[1] = te;
  }
  bagPos = 0;
}

void shuffleNext() {
  if (bagPos >= bagSize) refillBag();
  uint8_t l = bagLevel[bagPos], e = bagEffect[bagPos];
  bagPos++;
  selectEffect(l, e);
}

// ---------------------------------------------------------------------
// Switching modes
// ---------------------------------------------------------------------

void setMode(Mode m) {
  if (m >= MODE_COUNT) return;
  if (m == mode && isQuizMode(m)) return;   // tapping the running quiz again does nothing

  if (isQuizMode(mode)) quizEnd();          // leaving a quiz
  mode = m;

  strip.clear();
  switch (m) {
    case MODE_AUTO:
      if (allLevels) { bagPos = bagSize = 0; shuffleNext(); }
      else selectEffect(currentLevel, currentEffect);
      break;
    case MODE_CAROL:   quizStart(QUIZ_CAROL); printStatus(); break;
    case MODE_NURSERY: quizStart(QUIZ_NURSERY); printStatus(); break;
    default:           selectEffect(currentLevel, currentEffect); break;
  }
  if (!isQuizMode(m)) quizStatus();         // tells the phone no quiz is running
  markChanged();
}

// ---------------------------------------------------------------------
// Timer
// ---------------------------------------------------------------------

// Called about once a second. The timer only acts when the schedule changes
// (e.g. at 16:00 and 23:00), so choosing a mode by hand lasts until the next
// scheduled change. At "off" time it switches to Off, at "on" time it goes
// back to Auto. A quiz in progress is left alone.
void checkTimer() {
  if (!timerEnabled || !scheduleClockSet() || onMin == offMin) {
    timerPrimed = false;
    return;
  }
  bool want = scheduleWantsOn(onMin, offMin, scheduleMinuteOfDay());
  if (!timerPrimed || want != timerWanted) {
    timerPrimed = true;
    timerWanted = want;
    if (want && mode == MODE_OFF) {
      Serial.println("Timer: lights ON");
      setMode(MODE_AUTO);
    } else if (!want && mode != MODE_OFF && !isQuizMode(mode)) {
      Serial.println("Timer: lights OFF");
      setMode(MODE_OFF);
    }
    printStatus();
  }
}

// ---------------------------------------------------------------------
// Nightly restart
// ---------------------------------------------------------------------
// The time of day is passed across the restart in the watchdog's scratch
// registers, which keep their values through a restart (not a power cut).

const uint32_t CLOCK_KEEP_MAGIC = 0x434C4B31;   // "CLK1"

void restoreClockAfterRestart() {
  uint32_t magic = watchdog_hw->scratch[0];
  uint32_t epoch = watchdog_hw->scratch[1];
  uint32_t check = watchdog_hw->scratch[2];
  watchdog_hw->scratch[0] = 0;                  // use it once only
  if (magic == CLOCK_KEEP_MAGIC && check == ~epoch && epoch >= 1600000000UL) {
    scheduleSetClock(epoch + 1);                // the restart takes about a second
    Serial.println("Clock kept through the nightly restart");
  }
}

void nightlyRestart() {
  Serial.println("Nightly restart (keeps settings and time)");
  if (saveNeeded) { saveNeeded = false; saveSettings(); }
  if (scheduleClockSet()) {
    uint32_t epoch = scheduleEpoch();
    watchdog_hw->scratch[1] = epoch;
    watchdog_hw->scratch[2] = ~epoch;
    watchdog_hw->scratch[0] = CLOCK_KEEP_MAGIC;
  }
  Serial.flush();
  delay(100);
  rp2040.reboot();
}

// Called about once a minute.
void checkNightlyRestart() {
  if (!NIGHTLY_RESTART) return;
  uint32_t up = millis();
  if (up < 3600000UL) return;                   // running under an hour: restarted recently
  if (isQuizMode(mode)) return;                 // don't interrupt a quiz
  if (lastCommandAt && up - lastCommandAt < RESTART_QUIET_MS) return;   // phone in use

  if (!scheduleClockSet()) {
    // Clock never set since a power cut: restart once a day of running.
    if (up >= 24UL * 3600000UL) nightlyRestart();
    return;
  }
  bool useTimer = timerEnabled && onMin != offMin;
  if (useTimer && mode != MODE_OFF) return;      // lights switched back on by hand: skip tonight
  uint16_t target = useTimer ? (offMin + RESTART_AFTER_OFF_MIN) % 1440 : RESTART_NO_TIMER_MIN;
  uint16_t now = scheduleMinuteOfDay();
  uint16_t late = (now + 1440 - target) % 1440;  // minutes since the target time
  if (late < 60) nightlyRestart();              // up to an hour late if the phone was in use
}

// ---------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------

// Commands with a number after them: S (set timer) and T (set clock).
void runArgCommand(char cmd, const char *arg) {
  if (cmd == 'T') {
    uint32_t epoch = strtoul(arg, nullptr, 10);
    if (epoch < 1600000000UL) return;           // not a sensible time
    bool wasSet = scheduleClockSet();
    scheduleSetClock(epoch);
    if (!wasSet) timerPrimed = false;           // first time: apply the timer now
    printStatus();
  } else if (cmd == 'S') {
    if (strlen(arg) != 8) { Serial.println("Timer format: S16002300;"); return; }
    uint16_t h1 = (arg[0] - '0') * 10 + (arg[1] - '0');
    uint16_t m1 = (arg[2] - '0') * 10 + (arg[3] - '0');
    uint16_t h2 = (arg[4] - '0') * 10 + (arg[5] - '0');
    uint16_t m2 = (arg[6] - '0') * 10 + (arg[7] - '0');
    if (h1 > 23 || m1 > 59 || h2 > 23 || m2 > 59) { Serial.println("Invalid time"); return; }
    onMin  = h1 * 60 + m1;
    offMin = h2 * 60 + m2;
    timerPrimed = false;                        // apply the new times now
    markChanged();
    printStatus();
  }
}

// Carry out one command character, from Serial or Bluetooth.
void handleCommand(char c) {
  // Collecting the digits of an S or T command?
  if (argCmd) {
    if (c >= '0' && c <= '9' && argLen < sizeof(argBuf) - 1) {
      argBuf[argLen++] = c;
      return;
    }
    argBuf[argLen] = 0;
    char cmd = argCmd;
    argCmd = 0;
    runArgCommand(cmd, argBuf);
    if (c == ';' || c == '\n' || c == '\r') return;
    // otherwise carry on and treat c as a new command
  }

  switch (c) {
    case 'S': case 'T': argCmd = c; argLen = 0; break;

    // modes
    case 'a': setMode(MODE_AUTO);    break;
    case 's':                                   // All levels
      allLevels = true;
      if (mode == MODE_AUTO) { bagPos = bagSize = 0; shuffleNext(); markChanged(); }
      else setMode(MODE_AUTO);
      break;
    case 'f': setMode(MODE_FIRE);    break;
    case 'C': setMode(MODE_CAROL);   break;
    case 'N': setMode(MODE_NURSERY); break;
    case 'o': setMode(MODE_OFF);     break;

    // effects
    case 'n':
      if (mode != MODE_AUTO) break;
      if (allLevels) shuffleNext();
      else selectEffect(currentLevel, currentEffect + 1);
      markChanged();
      break;

    // quiz
    case 'p': if (isQuizMode(mode)) quizPlay(false); break;
    case 'r': if (isQuizMode(mode)) quizPlay(true);  break;
    case 'x': if (isQuizMode(mode)) quizNext();      break;

    // settings
    case '+':
      brightnessPct = min(100, brightnessPct + 10);
      applyBrightness(); markChanged(); printStatus();
      break;
    case '-':
      brightnessPct = max(10, brightnessPct - 10);
      applyBrightness(); markChanged(); printStatus();
      break;
    case 't':
      timerEnabled = !timerEnabled;
      timerPrimed = false;                      // apply the timer now if switched on
      markChanged(); printStatus();
      break;
    case '?': printHelp(); break;
    case 'R': nightlyRestart(); break;          // test the nightly restart now

    default:
      if (c >= '1' && c <= '9') {               // energy level
        uint8_t level = c - '1';
        if (level >= LEVEL_COUNT) { Serial.println("No such level"); break; }
        currentLevel = level;
        currentEffect = 0;
        allLevels = false;
        // Choosing a level means "show me this level", switching to Auto if needed.
        if (mode == MODE_AUTO) selectEffect(level, 0);
        else setMode(MODE_AUTO);
        markChanged();
      }
      // anything else (including Enter) is ignored
      break;
  }
}

void handleInput() {
  while (Serial.available()) { lastCommandAt = millis(); handleCommand(Serial.read()); }
  char c;
  while (bleReadCommand(c)) { lastCommandAt = millis(); handleCommand(c); }
}

void handleButton() {
  bool button = digitalRead(BUTTON_PIN);
  if (button != lastButton) {
    delay(20);  // debounce
    button = digitalRead(BUTTON_PIN);
    if (button != lastButton) {
      lastButton = button;
      if (button == LOW) handleCommand('1' + (currentLevel + 1) % LEVEL_COUNT);   // next level
    }
  }
}

// ---------------------------------------------------------------------

void setup() {
  Serial.begin(115200);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  restoreClockAfterRestart();

  EEPROM.begin(256);
  loadSettings();

  strip.begin();
  applyBrightness();
  strip.clear();
  strip.show();

  bleSetup();

  randomSeed(rp2040.hwrand32());
  delay(1500);          // give the Serial Monitor a moment to connect
  printHelp();
  quizStatus();
  if (mode == MODE_AUTO && allLevels) shuffleNext();
  else selectEffect(currentLevel, currentEffect);
}

void loop() {
  handleInput();
  handleButton();

  uint32_t now = millis();

  // Daily timer
  if (now - lastTimerCheck >= 1000) {
    lastTimerCheck = now;
    checkTimer();
    static uint8_t seconds = 0;
    if (++seconds >= 60) { seconds = 0; checkNightlyRestart(); }
  }

  // Save settings once things have settled
  if (saveNeeded && now - changedAt >= SAVE_DELAY_MS) {
    saveNeeded = false;
    saveSettings();
  }

  // Change effect every AUTO_ROTATE_MS in Auto and Shuffle all.
  // (Not saved, to avoid wearing out the flash.)
  if (now - effectStart >= AUTO_ROTATE_MS) {
    if (mode == MODE_AUTO && allLevels) {
      shuffleNext();
    } else if (mode == MODE_AUTO && LEVELS[currentLevel].count > 1) {
      selectEffect(currentLevel, currentEffect + 1);
    }
  }

  // Draw a new frame about 30 times a second
  if (now - lastFrame >= FRAME_MS) {
    lastFrame = now;
    switch (mode) {
      case MODE_AUTO:
        LEVELS[currentLevel].effects[currentEffect].draw(now - effectStart, firstFrame);
        firstFrame = false;
        break;
      case MODE_FIRE:    fireplaceDraw(); break;
      case MODE_CAROL: case MODE_NURSERY: quizDraw(now); break;
      default:           strip.clear(); break;   // Off
    }
    // The unused lights at each end of the string always stay off.
    if (FIRE_SKIP) {
      strip.fill(0, 0, FIRE_SKIP);
      strip.fill(0, LED_COUNT - FIRE_SKIP, FIRE_SKIP);
    }
    strip.show();
  }
}
