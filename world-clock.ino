#include <Arduino.h>

//#define SUPPORT_DS3231
#define SUPPORT_DS3232
#define SUPPORT_ROTARY_ENCODER
#define SUPPORT_WEB_INTERFACE

// Optional startup LED self-test: green flashes first, then red.
// Comment out to disable in future builds.
#define ENABLE_STARTUP_LED_SELF_TEST

#if defined(SUPPORT_DS3231) && defined(SUPPORT_DS3232)
#error "Only one of SUPPORT_DS3231 or SUPPORT_DS3232 may be defined"
#endif

#if defined(SUPPORT_DS3231) || defined(SUPPORT_DS3232)
#define RTC_SUPPORT
#endif

#ifdef RTC_SUPPORT
#include <Wire.h>
#include <I2C_RTC.h>
#endif
#ifdef SUPPORT_ROTARY_ENCODER
#include <RotaryEncoder.h>
#endif
#include <WiFi.h>
#include <time.h>
#include <sntp.h>
#include <TM1637plus.h>

/* Other include header files for miscellaneous libraries */
#include <gatltick.h>

/* Local include header files */
#include "constdef.h"
#include "configuration.h"
#include "secrets.h"
#include "display.h"
#include "convert.h"
#include "types.h"
#include "mode.h"
#include "statusled.h"
#include "audio.h"
#ifdef SUPPORT_WEB_INTERFACE
#include "webinterface.h"
#endif

#define SNTP_SYNC_INTERVAL    60000  // 60 seconds

/* Interval definitions */
#define INTERVAL_WIFI_CONNECT  5000
#define INTERVAL_DISPLAY        100
#define INTERVAL_ALARM_CHECK    200

/* ESP32-WROOM-32 I2C Pins

  Pins defined in the esp32 code
  ------------------------------
  SDA:  GPIO 21
  SCL:  GPIO 22

*/

/* Wiring
   ======


  ESP32 Dev Kit C 32UE
  --------------------

    MCU          | Device
    -------------+---------------------
    SDA  GPIO 21 | DS3231  SDA        7
    SCL  GPIO 22 | DS3231  SCL        8
         GPIO 27 | DS3231  INT/SQW    9
         GPIO 13 | DISPLAY 1 CLK
         GPIO 14 | DISPLAY 1 DIO
         GPIO 16 | DISPLAY 2 CLK
         GPIO 17 | DISPLAY 2 DIO
         GPIO 18 | DISPLAY 3 CLK
         GPIO 19 | DISPLAY 3 DIO
         GPIO 15 | Rotary  CLK
         GPIO 32 | Rotary  DIO
         GPIO 33 | Rotary  SW
         GPIO 25 | DAC Audio
         GPIO 26 | Status LED
         GPIO  4 | Error LED


  ESP32 WROOM 32UE N4
  -------------------

    MCU               | Device
    ------------------+---------------------
    SDA  GPIO 21 | DS3231  SDA        7
    SCL  GPIO 22 | DS3231  SCL        8
         GPIO 27 | DS3231  INT/SQW    9
         GPIO 13 | DISPLAY 1 CLK
         GPIO 14 | DISPLAY 1 DIO
         GPIO 16 | DISPLAY 2 CLK
         GPIO 17 | DISPLAY 2 DIO
         GPIO 18 | DISPLAY 3 CLK
         GPIO 19 | DISPLAY 3 DIO
         GPIO 15 | Rotary  CLK
         GPIO 32 | Rotary  DIO
         GPIO 33 | Rotary  SW
         GPIO 25 | DAC Audio
         GPIO 26 | Status LED
         GPIO  4 | Error LED
*/

/* TM1637 display pins */
#define PIN_DISPLAY_1_CLK 13
#define PIN_DISPLAY_1_DIO 14
#define PIN_DISPLAY_2_CLK 16
#define PIN_DISPLAY_2_DIO 17
#define PIN_DISPLAY_3_CLK 18
#define PIN_DISPLAY_3_DIO 19

/* Rotary encoder pins */
#define PIN_ROTARY_CLK    15
#define PIN_ROTARY_DT     32
#define PIN_ROTARY_SW     33

/* DAC Audio output pin */
#define PIN_DAC_AUDIO     25

/* RTC alarm interrupt pin (INT/SQW on DS3232). */
#define PIN_RTC_ALARM_INT 27

/* Status and error LED pins */
#define PIN_STATUS_LED    4
#define PIN_ERROR_LED     26

/* Serial Speed (if undefined no serial output will be generated) */
#define SERIAL_BAUD 115200

/* Serial Debugging include header file */
#ifdef SERIAL_BAUD
#include "serialdebug.h"
#endif

// use FOUR3 mode when CLK, DT signals are always HIGH in latch position.
// use FOUR0 mode when CLK, DT signals are always LOW in latch position.
// use TWO03 mode when CLK, DT signals are both LOW or HIGH in latch position.
#define ENCODER_LATCH_MODE RotaryEncoder::LatchMode::FOUR3

#define ENCODER_SW_DEBOUNCE_MS 25

/* Tick instances */
::gos::atl::Tick<> tick_wifi_connect(INTERVAL_WIFI_CONNECT);
::gos::atl::Tick<> tick_display(INTERVAL_DISPLAY);
::gos::atl::Tick<> tick_alarm_check(INTERVAL_ALARM_CHECK);

#ifdef SUPPORT_DS3231
/* RTC instance */
static DS3231 rtc;
#endif
#ifdef SUPPORT_DS3232
/* RTC instance */
static DS3232 rtc;
#endif

/* Current operating mode */
static Mode currentMode = Mode::ShowHourMinutes;

/* Brightness and alarm are device-wide settings accessible by both the
   rotary encoder and the web interface (whichever features are enabled). */
static uint8_t brightness = 7, lastReportedBrightness = 7;
static uint8_t alarmHour = 7, alarmMinute = 0, lastReportedAlarmHour = 7, lastReportedAlarmMinute = 0;
static uint8_t alarmSound = ALARM_SOUND_BEEP, lastReportedAlarmSound = ALARM_SOUND_BEEP;
static int32_t lastAlarmTriggerEpochMinute = -1;

#ifdef SUPPORT_DS3232
volatile bool rtcAlarmInterruptPending = false;
#endif

#ifdef SUPPORT_ROTARY_ENCODER
static RotaryEncoder *rotaryencoder = nullptr;
static bool buttonRawState = HIGH;
static bool buttonStableState = HIGH;
static unsigned long buttonLastChangeMs = 0;
#endif

/* Display instances */
Display display_1(PIN_DISPLAY_1_CLK, PIN_DISPLAY_1_DIO);
Display display_2(PIN_DISPLAY_2_CLK, PIN_DISPLAY_2_DIO);
Display display_3(PIN_DISPLAY_3_CLK, PIN_DISPLAY_3_DIO);

/* Time instances */
ClockTime currentTime;
LocalTime icelandLocalTime;
LocalTime houstonLocalTime;
LocalTime bangkokLocalTime;

/* General global variables */
unsigned long current;
unsigned int wifi_status = CONNECTION_STATUS_UNKNOWN;

#ifdef SUPPORT_ROTARY_ENCODER
IRAM_ATTR void encoderPositionChanged();
#endif
#ifdef SUPPORT_DS3232
IRAM_ATTR void rtcAlarmInterruptFired();
static void configure_ds3232_alarm();
#endif

/* SNTP callback function */
static void time_sync_available(struct timeval *tv);
static void initialize_sntp_if_needed();

static void start_alarm_playback();
static void check_alarm_trigger();
static void run_startup_led_self_test();

static bool is_rtc_available = false;
static bool is_sntp_initialized = false;
static uint32_t wifi_reconnect_attempts = 0;
static bool hardware_problem_detected = false;
static unsigned long last_wifi_connect_attempt_ms = 0;

/* Read RTC into currentTime when available. Returns true if time source is available. */
static bool refresh_current_time_from_rtc();

/* Convert UTC into all configured local timezones and render one of the two view modes. */
static void render_time_or_date_mode(bool showDate);

/* One-time initialization: serial debug output, TM1637 displays, I2C RTC,
   rotary encoder with interrupts, and non-blocking WiFi connect.
   SNTP is started lazily in loop() once WiFi is confirmed connected. */
void setup() {
  /* Initalize general global variables */
  current = 0;

  currentTime.epochUtc = 0;
  currentTime.isAvailable = false;

#ifdef SERIAL_BAUD
  serial_debug_initiate(SERIAL_BAUD);
#endif

  status_led_begin(PIN_STATUS_LED, PIN_ERROR_LED);
  run_startup_led_self_test();

  audio_initialize(PIN_DAC_AUDIO);
  audio_set_sound(alarmSound);

  /* Initialize the displays */
  display_1.initiate();
  display_2.initiate();
  display_3.initiate();

  /* Initialize the RTC */
#ifdef RTC_SUPPORT
  #ifdef SERIAL_BAUD
  #ifdef SUPPORT_DS3232
    serial_debug_rtc_init_begin("DS3232");
  #elif defined(SUPPORT_DS3231)
    serial_debug_rtc_init_begin("DS3231");
  #else
    serial_debug_rtc_init_begin("RTC");
  #endif
  #endif
  rtc.begin();
    const bool rtcConnected = rtc.isConnected();
    bool rtcRunning = false;
    if (rtcConnected) {
      rtcRunning = rtc.isRunning();
    }
  #ifdef SERIAL_BAUD
    serial_debug_rtc_probe_result(rtcConnected, rtcRunning);
  #endif

    if (rtcConnected) {
      if (!rtcRunning) {
#ifdef SERIAL_BAUD
      serial_debug_rtc_not_running();
#endif
      rtc.startClock();
    }
    is_rtc_available = true;
    currentTime.epochUtc = rtc.getEpoch();
    currentTime.isAvailable = true;
  #ifdef SERIAL_BAUD
      serial_debug_rtc_epoch_read(currentTime.epochUtc);
  #endif
  } else {
    hardware_problem_detected = true;
#ifdef SERIAL_BAUD
      serial_debug_rtc_not_connected();
#endif
  }
#endif

#ifdef SUPPORT_DS3232
  pinMode(PIN_RTC_ALARM_INT, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(PIN_RTC_ALARM_INT), rtcAlarmInterruptFired, FALLING);
  configure_ds3232_alarm();
#endif

#ifdef SERIAL_BAUD
  serial_debug_startup_summary(
#ifdef RTC_SUPPORT
    true,
#else
    false,
#endif
    is_rtc_available,
#ifdef SUPPORT_ROTARY_ENCODER
    true,
#else
    false,
#endif
#ifdef SUPPORT_WEB_INTERFACE
    true
#else
    false
#endif
  );
#endif

#ifdef SUPPORT_ROTARY_ENCODER
  rotaryencoder = new RotaryEncoder(PIN_ROTARY_CLK, PIN_ROTARY_DT);
  rotaryencoder->setPosition(brightness);
  pinMode(PIN_ROTARY_SW, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(PIN_ROTARY_CLK), encoderPositionChanged, CHANGE);
  attachInterrupt(digitalPinToInterrupt(PIN_ROTARY_DT), encoderPositionChanged, CHANGE);
#endif

  /* Initalize the WiFi connection */
#ifdef SERIAL_BAUD
  serial_debug_wifi_connecting();
#endif

  // Do not block startup waiting for WiFi; loop() will maintain reconnect attempts.
  WiFi.mode(WIFI_STA);
  last_wifi_connect_attempt_ms = millis();
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  if (WiFi.status() == WL_CONNECTED) {
    wifi_status = CONNECTION_STATUS_CONNECTED;
    wifi_reconnect_attempts = 0;
    initialize_sntp_if_needed();
#ifdef SERIAL_BAUD
    serial_debug_wifi_connection_success(WiFi.localIP());
#endif
  } else {
    wifi_status = CONNECTION_STATUS_DISCONNECTED;
  }

  /* Start the HTTP web interface (listens on port 80). */
#ifdef SUPPORT_WEB_INTERFACE
  webinterface_initiate(
    &currentTime,
    &icelandLocalTime, &houstonLocalTime, &bangkokLocalTime,
    &alarmHour, &alarmMinute, &alarmSound,
    &brightness,
    &display_1, &display_2, &display_3);
#ifdef SERIAL_BAUD
  serial_debug_webinterface_started(80);
#endif
#endif

}

static void run_startup_led_self_test() {
#ifdef ENABLE_STARTUP_LED_SELF_TEST
  constexpr uint8_t LED_TEST_FLASH_COUNT = 3;
  constexpr uint8_t LED_TEST_DUTY = 220;
  constexpr unsigned long LED_TEST_ON_MS = 140;
  constexpr unsigned long LED_TEST_OFF_MS = 140;

  for (uint8_t i = 0; i < LED_TEST_FLASH_COUNT; ++i) {
    ledcWrite(PIN_STATUS_LED, LED_TEST_DUTY);
    ledcWrite(PIN_ERROR_LED, 0);
    delay(LED_TEST_ON_MS);
    ledcWrite(PIN_STATUS_LED, 0);
    delay(LED_TEST_OFF_MS);
  }

  for (uint8_t i = 0; i < LED_TEST_FLASH_COUNT; ++i) {
    ledcWrite(PIN_STATUS_LED, 0);
    ledcWrite(PIN_ERROR_LED, LED_TEST_DUTY);
    delay(LED_TEST_ON_MS);
    ledcWrite(PIN_ERROR_LED, 0);
    delay(LED_TEST_OFF_MS);
  }

  // Leave both channels off; normal status animation takes over in loop().
  ledcWrite(PIN_STATUS_LED, 0);
  ledcWrite(PIN_ERROR_LED, 0);
#endif
}

/* Main loop, called repeatedly by the Arduino runtime.
   Responsibilities (in order):
     1. Process any pending HTTP requests from the web interface.
     2. Debounce the rotary encoder push button and advance the display mode on press.
     3. Read the encoder value and apply it to the active setting (brightness / alarm).
     4. Monitor WiFi and trigger reconnect attempts on a timed interval.
     5. Refresh the three TM1637 displays on a 100 ms tick. */
void loop() {
  current = millis();

#ifdef SUPPORT_WEB_INTERFACE
  webinterface_handle();
#endif

  /* Sample the rotary encoder push button and debounce it */
#ifdef SUPPORT_ROTARY_ENCODER
  int buttonSample = digitalRead(PIN_ROTARY_SW);
  if (buttonSample != buttonRawState) {
    buttonRawState = buttonSample;
    buttonLastChangeMs = millis();
  }
  if ((millis() - buttonLastChangeMs) >= ENCODER_SW_DEBOUNCE_MS && buttonStableState != buttonRawState) {
    buttonStableState = buttonRawState;

    if (buttonStableState == LOW) {
      if (audio_is_playing()) {
        audio_stop_alarm();
      }

      currentMode = static_cast<Mode>((currentMode + 1) % ModeCount);
#ifdef SERIAL_BAUD
      serial_debug_mode_changed(currentMode);
#endif
      // Initialize encoder position for new mode
      if (currentMode == SetBrightness) {
        rotaryencoder->setPosition(brightness);
      } else if (currentMode == SetAlarmHour) {
        rotaryencoder->setPosition(alarmHour);
      } else if (currentMode == SetAlarmMinute) {
        rotaryencoder->setPosition(alarmMinute);
      } else if (currentMode == SetAlarmSound) {
        rotaryencoder->setPosition(alarmSound);
      }
    }
  }

  switch(currentMode) {
    case SetBrightness: {
      int rawPosition = rotaryencoder->getPosition();
      brightness = static_cast<uint8_t>(constrain(rawPosition, 0, 7));
      // Force encoder position back into valid range if it went out of bounds
      if (rawPosition != static_cast<int>(brightness)) {
        rotaryencoder->setPosition(brightness);
      }
      if (brightness != lastReportedBrightness) {
        lastReportedBrightness = brightness;
#ifdef SERIAL_BAUD
        serial_debug_brightness_changed(brightness);
#endif
        display_1.setBrightness(brightness);
        display_2.setBrightness(brightness);
        display_3.setBrightness(brightness);
      }
      break;
    }

    case SetAlarmHour: {
      int rawPosition = rotaryencoder->getPosition();
      alarmHour = static_cast<uint8_t>(constrain(rawPosition, 0, 23));
      if (rawPosition != static_cast<int>(alarmHour)) {
        rotaryencoder->setPosition(alarmHour);
      }
      if (alarmHour != lastReportedAlarmHour) {
        lastReportedAlarmHour = alarmHour;
#ifdef SERIAL_BAUD
        serial_debug_alarm_changed(alarmHour, alarmMinute);
#endif
#ifdef SUPPORT_DS3232
        configure_ds3232_alarm();
#endif
      }
      break;
    }

    case SetAlarmMinute: {
      int rawPosition = rotaryencoder->getPosition();
      alarmMinute = static_cast<uint8_t>(constrain(rawPosition, 0, 59));
      if (rawPosition != static_cast<int>(alarmMinute)) {
        rotaryencoder->setPosition(alarmMinute);
      }
      if (alarmMinute != lastReportedAlarmMinute) {
        lastReportedAlarmMinute = alarmMinute;
#ifdef SERIAL_BAUD
        serial_debug_alarm_changed(alarmHour, alarmMinute);
#endif
#ifdef SUPPORT_DS3232
        configure_ds3232_alarm();
#endif
      }
      break;
    }

    case SetAlarmSound: {
      const int maxSoundId = static_cast<int>(audio_get_sound_count()) - 1;
      int rawPosition = rotaryencoder->getPosition();
      alarmSound = static_cast<uint8_t>(constrain(rawPosition, 0, maxSoundId));
      if (rawPosition != static_cast<int>(alarmSound)) {
        rotaryencoder->setPosition(alarmSound);
      }
      if (alarmSound != lastReportedAlarmSound) {
        lastReportedAlarmSound = alarmSound;
        audio_set_sound(alarmSound);
#ifdef SERIAL_BAUD
        serial_debug_alarm_sound_changed(alarmSound);
#endif
      }
      break;
    }
  }
#endif

  /* Maintain the WiFi connection */
  if (WiFi.status() == WL_CONNECTED) {
    if (wifi_status != CONNECTION_STATUS_CONNECTED) {
#ifdef SERIAL_BAUD
      serial_debug_wifi_reestablished_connection(WiFi.localIP());
#endif
      wifi_status = CONNECTION_STATUS_CONNECTED;
      wifi_reconnect_attempts = 0;
    }
    initialize_sntp_if_needed();
  } else {
    if (wifi_status == CONNECTION_STATUS_CONNECTED) {
#ifdef SERIAL_BAUD
      serial_debug_wifi_lost_connection();
#endif
      wifi_status = CONNECTION_STATUS_DISCONNECTED;
    }
    if (tick_wifi_connect.is(current)) {
      wifi_reconnect_attempts++;
      last_wifi_connect_attempt_ms = current;
#ifdef SERIAL_BAUD
      serial_debug_wifi_reconnecting(wifi_reconnect_attempts, WiFi.status());
#endif
      WiFi.disconnect();
      WiFi.reconnect();
    }
  }

  status_led_update(
    current,
    WiFi.status() == WL_CONNECTED,
    hardware_problem_detected,
    last_wifi_connect_attempt_ms);

  if (tick_alarm_check.is(current)) {
    check_alarm_trigger();
  }
  audio_update();

  /* Update the Displays */
  if (tick_display.is(current)) {

    switch(currentMode) {
      case ShowHourMinutes:
        render_time_or_date_mode(false);
        break;

      case ShowDate:
        render_time_or_date_mode(true);
        break;

      case SetAlarmHour:
      case SetAlarmMinute:
        display_1.showAlarm(alarmHour, alarmMinute);
        // Indicate that alarm is being set on displays 2 and 3
        display_2.showUnavailable();
        display_3.showUnavailable();
        break;

      case SetAlarmSound:
        display_1.showNumber(static_cast<uint16_t>(alarmSound));
        // Show sound-id only on display 1.
        display_2.showUnavailable();
        display_3.showUnavailable();
        break;

      case SetBrightness:
        display_1.showBrightness(brightness);
        // Indicate that brightness is being set on displays 2 and 3
        display_2.showUnavailable();
        display_3.showUnavailable();
        break;

      case ShowWiFiStatus:
        if (WiFi.status() == WL_CONNECTED) {
          IPAddress ip = WiFi.localIP();
          // Page through the four IP octets: page 0 shows octets 1-3, page 1 shows octet 4.
          if ((millis() / 2000UL) % 2 == 0) {
            display_1.showNumber(ip[0]);
            display_2.showNumber(ip[1]);
            display_3.showNumber(ip[2]);
          } else {
            display_1.showNumber(ip[3]);
            display_2.showUnavailable();
            display_3.showUnavailable();
          }
        } else {
          // Show the raw wl_status_t code (0-6) on display 1 for troubleshooting.
          display_1.showNumber(static_cast<uint16_t>(WiFi.status()));
          display_2.showUnavailable();
          display_3.showUnavailable();
        }
        break;

      default:
        break;
    }
  }
}

/* Configures and starts SNTP time synchronization against the configured NTP servers.
   Idempotent — safe to call on every loop iteration; exits immediately after the
   first successful initialization. WiFi must be connected before calling. */
static void initialize_sntp_if_needed() {
  if (is_sntp_initialized) {
    return;
  }

  if (WiFi.status() != WL_CONNECTED) {
#ifdef SERIAL_BAUD
    serial_debug_sntp_waiting_for_wifi();
#endif
    return;
  }

#ifdef SERIAL_BAUD
  serial_debug_sntp_initializing(NTP_SERVER_1, NTP_SERVER_2, SNTP_SYNC_INTERVAL);
#endif
  sntp_set_time_sync_notification_cb(time_sync_available);
  sntp_servermode_dhcp(1);
  sntp_set_sync_interval(SNTP_SYNC_INTERVAL);
  configTime(0, 0, NTP_SERVER_1, NTP_SERVER_2);
  is_sntp_initialized = true;
}

/* Interrupt Service Routine: fires on any CHANGE edge of the encoder CLK or DT pins.
   Must stay minimal — only forward the signal to the library's tick handler.
   IRAM_ATTR ensures the function is placed in IRAM so it is reachable during a cache miss. */
#ifdef SUPPORT_ROTARY_ENCODER
IRAM_ATTR void encoderPositionChanged() {
  rotaryencoder->tick();
}
#endif

#ifdef SUPPORT_DS3232
IRAM_ATTR void rtcAlarmInterruptFired() {
  rtcAlarmInterruptPending = true;
}

static void configure_ds3232_alarm() {
  if (!is_rtc_available) {
    return;
  }

  rtc.enableAlarmPin();
  rtc.disableAlarm1();
  rtc.clearAlarm1();
  rtc.setAlarm1(alarmHour, alarmMinute, 0);
  rtc.enableAlarm1();
#ifdef SERIAL_BAUD
  serial_debug_rtc_alarm_int_configured(PIN_RTC_ALARM_INT, alarmHour, alarmMinute);
#endif
}
#endif

/* SNTP callback: invoked by the ESP32 SNTP library when a new time is received from an
   NTP server. Updates the global epoch and writes the new time back to the RTC so that
   the RTC stays accurate even across reboots without network access. */
void time_sync_available(struct timeval *tv) {
  if (tv != nullptr) {
    currentTime.epochUtc = tv->tv_sec;
    currentTime.isAvailable = true;

#ifdef RTC_SUPPORT
    if (is_rtc_available) {
      rtc.setEpoch(currentTime.epochUtc);
    }
#endif
#ifdef SUPPORT_DS3232
    configure_ds3232_alarm();
#endif
#ifdef SERIAL_BAUD
    serial_debug_time_synced(currentTime);
#endif
  }
}

static void start_alarm_playback() {
  if (refresh_current_time_from_rtc()) {
    lastAlarmTriggerEpochMinute = static_cast<int32_t>(currentTime.epochUtc / 60UL);
  }

  audio_set_sound(alarmSound);
  audio_start_alarm();
#ifdef SERIAL_BAUD
  serial_debug_alarm_triggered(alarmHour, alarmMinute, alarmSound);
#endif
}

static void check_alarm_trigger() {
#ifdef SUPPORT_DS3232
  bool interruptPending = false;
  noInterrupts();
  interruptPending = rtcAlarmInterruptPending;
  rtcAlarmInterruptPending = false;
  interrupts();

  if (interruptPending) {
    start_alarm_playback();
    configure_ds3232_alarm();
    return;
  }
#endif

  if (!refresh_current_time_from_rtc()) {
    return;
  }

  const LocalTime alarmLocal = convertUtcToLocal(currentTime.epochUtc, TIMEZONE_HOUSTON);
  if (!alarmLocal.isAvailable) {
    return;
  }

  const int32_t epochMinute = static_cast<int32_t>(currentTime.epochUtc / 60UL);
  if (alarmLocal.hour == alarmHour && alarmLocal.minute == alarmMinute && epochMinute != lastAlarmTriggerEpochMinute) {
    lastAlarmTriggerEpochMinute = epochMinute;
    start_alarm_playback();
  }
}

static bool refresh_current_time_from_rtc() {
#ifdef RTC_SUPPORT
  if (is_rtc_available) {
    currentTime.epochUtc = rtc.getEpoch();
    currentTime.isAvailable = true;
  }
#endif
  return currentTime.isAvailable;
}

static void render_time_or_date_mode(bool showDate) {
  if (!refresh_current_time_from_rtc()) {
    display_1.showUnavailable();
    display_2.showUnavailable();
    display_3.showUnavailable();
    return;
  }

  icelandLocalTime = convertUtcToLocal(currentTime.epochUtc, TIMEZONE_ICELAND);
  houstonLocalTime = convertUtcToLocal(currentTime.epochUtc, TIMEZONE_HOUSTON);
  bangkokLocalTime = convertUtcToLocal(currentTime.epochUtc, TIMEZONE_BANGKOK);

  if (showDate) {
    display_1.showDate(houstonLocalTime);
    display_2.showDate(bangkokLocalTime);
    display_3.showDate(icelandLocalTime);
  } else {
    display_1.showTime(houstonLocalTime);
    display_2.showTime(bangkokLocalTime);
    display_3.showTime(icelandLocalTime);
  }
}

