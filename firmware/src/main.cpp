/// @file main.cpp
///
/// Main loop: buttons, leds, battery, config jumpers, auto-off and prompts.
///
/// @author UCSIG
/// @date March 11, 2024
///
#include <Arduino.h>
#include "build_info.h"
#include "main.h"
#include "debug.h"
#include "settings.h"
#include "ble_svc.h"
#include "command.h"
#include <Button2.h>
#include "soft_timer.h"
#include "keyreport.h"
#include "levels.h"
#include <string.h>
#define MODULE_NAME "[MAIN] "

/* --------------------------------- GLOBALS -------------------------------- */
static_assert(LEVELS_CONFIG_COUNT == CONFIG_NUM, "one jumper setting per config");

// Button objects.
static Button2 buttons[BUTTON_NUM] = {Button2(), Button2(), Button2()};

// Settings.
static struct settings* settings;

// BLE name: BLE_NAME, a space and the last 4 characters of the MCU id.
static char ble_name[sizeof(BLE_NAME) + 1 + 4];
static uint8_t config_cur = 0;

// Configs and mappings.
static uint8_t led_pin_mapping[LED_NUM] = {PIN_LED_1, PIN_LED_2, PIN_LED_3};

// The leds are always driven by PWM; it is stopped while all are off.
#define LED_PWM_TOKEN 0x4C454453 // "LEDS"
#define LED_ON        255
static HardwarePWM* const led_pwm = &HwPWM2;
static uint8_t led_level[LED_NUM];

// Auto-off time in s currently running (see refresh_autooff_timer).
static uint32_t autooff_s = 0;

// Timers.
static soft_timer_t timer_startup;
static soft_timer_t timer_battery;
static soft_timer_t timer_autooff;
static soft_timer_t timer_startup_key;

// Button that turned the device on; its click is sent once a host is ready (-1: none).
static int8_t startup_key_button = -1;

/* -------------------------------- FUNCTIONS ------------------------------- */
/* ----------------------------- GPIO AND CONFIG ---------------------------- */
static void init_gpios(void);
static uint32_t get_config_reading_adc(void);
static void adc_init(void);
static void adc_process(void);

/* ---------------------------- POWER AND BATTERY --------------------------- */
static void power_enable(bool enable);
static void voltage_divider_enable(bool enable);
static void onboard_leds_disable(void);
static float get_battery_voltage_mv(void);
static uint8_t battery_percent(float battery_voltage_mv);
static void reset_battery_timer(void);
static void set_startup_timer(void);

/* --------------------------------- DISPLAY -------------------------------- */
static void leds_init(void);
static void led_set(uint8_t led, uint8_t level);
static void led_enable(uint8_t led, bool enable);
static uint8_t battery_led_count(float battery_voltage_mv);
static void display_battery_level(void);
static void display_idle(void);
static bool auto_off_process(void);
static void display_battery_empty(void);
static void display_config_changed(void);
static void display_power_off(void);

/* ----------------------------- CLICK HANDLERS ----------------------------- */
static void pressed_handler(Button2& btn);
static void released_handler(Button2& btn);
static void single_click_handler(Button2& btn);
static void double_click_handler(Button2& btn);
static void triple_click_handler(Button2& btn);
static void long_press_handler(Button2& btn);
static void direct_long_press_handler(Button2& btn);
static void turn_off_by_button(Button2& btn);
static void startup_key_init(void);
static void startup_key_process(void);

/* -------------------------------- DEBUGGING ------------------------------- */
static void print_tapdancer_information(void);

void setup() {
    // A soft reset or DFU leaves the watchdog running, so feed it during setup.
    watchdog_feed();

    // Clear the reset reason for the bootloader.
    NRF_POWER->RESETREAS = NRF_POWER->RESETREAS;

    Serial.begin(115200);

    // Init gpios and buttons.
    init_gpios();

    // Enable DC-DC converter
    NRF_POWER->DCDCEN = 1;

    // Start the startup timer.
    set_startup_timer();

    // Set up the adc.
    analogSampleTime(3); // 3 us sample time.
    analogReadResolution(12);
    analogReference(ADC_RANGE_OPT); // 0.6V Ref * 4 = 0..2.4V

    // Load the stored settings.
    settings_init();
    settings = settings_get_config_pointer();
    watchdog_feed();

    // Start the battery and config filters at the current readings.
    adc_init();
    if (settings_use_jumper_config()) {
        config_cur = levels_config_from_adc(get_config_reading_adc());
    } else {
        config_cur = settings->config_cur;
    }

    // Init buttons.
    init_button_behaviour();
    startup_key_init();

    display_battery_level();

    const char* mcu_unique_id = getMcuUniqueID();
    snprintf(ble_name, sizeof(ble_name), "%s %s", BLE_NAME, mcu_unique_id + strlen(mcu_unique_id) - 4);

    // Initialize ble.
    ble_init(ble_name, settings);
    watchdog_feed();

    // Print some debugging info.
    print_tapdancer_information();

    // Start auto-off timer.
    refresh_autooff_timer();

    // Start the command parser.
    cmd_init(settings);

    // Start the watchdog last; after a soft reset it is already running (fed above).
    NRF_WDT->CONFIG = 0x01;                    // Run WDT while the CPU is asleep
    NRF_WDT->CRV = WATCHDOG_TIMEOUT_S * 32769; // CRV = timeout * 32768 + 1
    NRF_WDT->RREN = 0x01;                      // Enable the RR[0] reload register
    NRF_WDT->TASKS_START = 1;                  // Start WDT
}

static void loop_once(void);

void loop() {
    loop_once();
    // Blocking lets the FreeRTOS idle task sleep the CPU until the next tick.
    delay(LOOP_SLEEP_MS);
}

static void loop_once(void) {
    static uint8_t connections_prev = 0;

    // Ignore buttons until all are released (after power-on and prompts).
    static bool wait_for_release = true;

    // The only regular feed: a hang anywhere in the loop trips the watchdog.
    watchdog_feed();

    // Keep onboard leds off to save power.
    onboard_leds_disable();

    /* ------------------------------- PROMPTS ------------------------------ */
    // Pairing confirmation and auto-off warning own the leds and buttons while active.
    if (ble_pairing_process() || auto_off_process()) {
        wait_for_release = true;
        return;
    }

    /* ------------------------------- BUTTONS ------------------------------ */
    if (wait_for_release && !any_button_pressed()) {
        wait_for_release = false;
    }
    if (!wait_for_release) {
        for (int button = 0; button < BUTTON_NUM; button++) {
            buttons[button].loop();
        }
    }

    /* ----------------------------- STARTUP KEY ---------------------------- */
    startup_key_process();

    /* --------------------------------- ADC -------------------------------- */
    adc_process();

    /* ------------------------------- BLE HID ------------------------------ */
    static soft_timer_t timer_key_release;
    if (timer_is_expired(&timer_key_release)) {
        timer_set_relative_ms(&timer_key_release, BLE_KEY_RELEASE_PERIOD_MS);
        ble_release_key_all();
    }

    /* --------------------------- BATTERY VOLTAGE -------------------------- */
    // Monitor battery voltage.
    if (timer_is_expired(&timer_battery)) {
        reset_battery_timer();

        // Get battery voltage and level.
        float battery_voltage_mv = get_battery_voltage_mv();
        uint8_t battery_level = battery_percent(battery_voltage_mv);
        static soft_timer_t timer_battery_notify;
        if (timer_is_expired(&timer_battery_notify)) {
            timer_set_relative_ms(&timer_battery_notify, BLE_BATTERY_NOTIFY_INTERVAL_MS);
            ble_notify_battery(battery_level);
        }

        if (battery_voltage_mv < BAT_EMPTY_THRSH_MV) {
            LOGW(MODULE_NAME, " Battery empty!");
            ble_disconnect_all();
            display_battery_empty();
            delay(500);

            power_off();
        }
    }

    // The auto-off time depends on whether anything is connected.
    uint8_t connections = ble_get_connected();
    if (connections != connections_prev) {
        connections_prev = connections;
        refresh_autooff_timer();
    }

    // Battery level after startup, fading battery leds while nothing is connected.
    if (!timer_is_expired(&timer_startup)) {
        display_battery_level();
    } else if (connections == 0) {
        display_idle();
    } else {
        leds_enable(false);
    }

    /* ------------------------------- CONFIG ------------------------------- */
    // Check if the config changed.
    if (settings_use_jumper_config()) {
        static uint8_t config_last_reading = 0;
        static soft_timer_t timer_config;
        uint8_t config_reading = levels_config_from_adc(get_config_reading_adc());

        if (config_reading != config_last_reading) {
            config_last_reading = config_reading;
            timer_set_relative_ms(&timer_config, CONFIG_STABLE_MS);
        }

        // Commit once the reading has held steady for the full window.
        if (timer_is_active(&timer_config) && timer_is_expired(&timer_config)) {
            if (config_reading != config_cur) {
                config_cur = config_reading;
                LOGD(MODULE_NAME, "Config changed: %d", config_cur);
                settings_print_user_config(config_cur);
                init_button_behaviour();
                display_config_changed();
                cmd_send_config(config_cur);
                refresh_autooff_timer();
            }
        }
    }

    // Handle incoming command frames; BLE frames are answered to their sender.
    ble_uart_process(cmd_handle_frame);
    while (Serial.available()) {
        cmd_digest((uint8_t)Serial.read());
    }

    // Tell other connected apps about config changes.
    cmd_process_sync();

    /* --------------------------- DEFERRED FLASH --------------------------- */
    if (cmd_task_pending() && !any_button_pressed()) {
        cmd_process_task();
    }
}

/* ---------------------------------- POWER --------------------------------- */
void power_off(void) {
    settings_flush();
    delay(50);

    power_enable(false);
}

/* --------------------------------- BUTTONS -------------------------------- */
static void init_gpios(void) {
    /// ~15ms bounce.
    buttons[PRIMARY_BUTTON].begin(PRIMARY_BUTTON_PIN, INPUT, (PRIMARY_BUTTON_ACTIVE_LEVEL == LOW) ? true : false);
    buttons[SECONDARY_BUTTON].begin(SECONDARY_BUTTON_PIN, INPUT, (SECONDARY_BUTTON_ACTIVE_LEVEL == LOW) ? true : false);
    buttons[TERTIARY_BUTTON].begin(TERTIARY_BUTTON_PIN, INPUT, (TERTIARY_BUTTON_ACTIVE_LEVEL == LOW) ? true : false);

    // Power and battery.
    pinMode(PIN_POWER_EN, OUTPUT);
    pinMode(PIN_VOLT_DIV_EN, OUTPUT);
    analogReadResolution(12);

    onboard_leds_disable();

    power_enable(true);
    voltage_divider_enable(true);
    leds_init();

    pinMode(PIN_DEBUG, OUTPUT);
    debug_pin_enable(false);
}

/* -------------------------------- WATCHDOG -------------------------------- */
void watchdog_feed(void) {
    // Reload the watchdog.
    NRF_WDT->RR[0] = WDT_RR_RR_Reload;
}

void init_button_behaviour(void) {
    // Set different button behaviour for every button.
    for (int button = 0; button < BUTTON_NUM; button++) {
        // The button id should be the same as @ref enum buttons.
        buttons[button].setID(button);

        buttons[button].setDebounceTime(BUTTON_DEBOUNCE_MS);
        buttons[button].setDoubleClickTime(settings->configs[config_cur].button_configs[button].timing_double_click_ms);
        buttons[button].setLongClickTime(settings->configs[config_cur].button_configs[button].timing_long_click_ms);

        // Set all handlers to nullptr first to avoid unintended behaviour when changing click timings.
        buttons[button].setPressedHandler(nullptr);
        buttons[button].setReleasedHandler(nullptr);
        buttons[button].setClickHandler(nullptr);
        buttons[button].setDoubleClickHandler(nullptr);
        buttons[button].setTripleClickHandler(nullptr);
        buttons[button].setLongClickDetectedHandler(nullptr);

        // Set button handler functions.
        // If the double click time is 0, the button is in direct mode with press and release.
        // A long press still turns off the device.
        if (settings->configs[config_cur].button_configs[button].timing_double_click_ms == 0) {
            buttons[button].setPressedHandler(pressed_handler);
            buttons[button].setReleasedHandler(released_handler);
            buttons[button].setLongClickDetectedHandler(direct_long_press_handler);
            buttons[button].setLongClickDetectedRetriggerable(false);
        } else {
            buttons[button].setClickHandler(single_click_handler);
            buttons[button].setDoubleClickHandler(double_click_handler);
            buttons[button].setTripleClickHandler(triple_click_handler);
            buttons[button].setLongClickDetectedHandler(long_press_handler);
            buttons[button].setLongClickDetectedRetriggerable(false);
        }
    }
}

bool any_button_pressed(void) {
    bool pressed = false;
    for (int button = 0; button < BUTTON_NUM; button++) {
        pressed = pressed || button_pressed((enum buttons)button);
    }
    return pressed;
}

bool button_pressed(enum buttons button) {
    bool pressed = false;
    switch (button) {
    case PRIMARY_BUTTON:
        pressed = digitalRead(PRIMARY_BUTTON_PIN) == PRIMARY_BUTTON_ACTIVE_LEVEL;
        break;
    case SECONDARY_BUTTON:
        pressed = digitalRead(SECONDARY_BUTTON_PIN) == SECONDARY_BUTTON_ACTIVE_LEVEL;
        break;
    case TERTIARY_BUTTON:
        pressed = digitalRead(TERTIARY_BUTTON_PIN) == TERTIARY_BUTTON_ACTIVE_LEVEL;
        break;
    case BUTTON_NUM:
        break;
    }
    return pressed;
}

/* ------------------------------- STARTUP KEY ------------------------------ */
static void startup_key_init(void) {
    for (int button = 0; button < BUTTON_NUM; button++) {
        if (!button_pressed((enum buttons)button)) {
            continue;
        }
        if (keyreport_is_empty(&settings->configs[config_cur].button_configs[button].keycodes[SINGLE_CLICK])) {
            return;
        }
        startup_key_button = (int8_t)button;
        timer_set_relative_ms(&timer_startup_key, STARTUP_KEY_TIMEOUT_MS);
        LOGD(MODULE_NAME, "Turned on by B%d, click pending.", button + 1);
        return;
    }
}

/// Sends the power-on click once a host receives keyboard reports.
static void startup_key_process(void) {
    static bool settling = false;
    static soft_timer_t timer_settle;

    if (startup_key_button < 0) {
        return;
    }
    if (timer_is_expired(&timer_startup_key)) {
        LOGD(MODULE_NAME, "No keyboard host in time, power-on click dropped.");
        startup_key_button = -1;
        return;
    }

    bool hid_ready = false;
    for (uint16_t conn_hdl = 0; conn_hdl < BLE_MAX_CONNECTION; conn_hdl++) {
        hid_ready = hid_ready || ble_hid_enabled(conn_hdl);
    }
    if (!hid_ready) {
        settling = false;
        return;
    }

    // Give the host a moment after enabling reports, or it may drop the first one.
    if (!settling) {
        settling = true;
        timer_set_relative_ms(&timer_settle, STARTUP_KEY_SETTLE_MS);
        return;
    }
    if (!timer_is_expired(&timer_settle)) {
        return;
    }

    uint8_t button = (uint8_t)startup_key_button;
    startup_key_button = -1;
    LOGD(MODULE_NAME, "B%u: power-on click", button + 1);
    ble_send_keyclick(&settings->configs[config_cur].button_configs[button].keycodes[SINGLE_CLICK]);
    cmd_send_keyclick((enum buttons)button, SINGLE_CLICK);
    refresh_autooff_timer();
}

/* --------------------------------- CONFIG --------------------------------- */
// Filtered ADC readings, updated by adc_process().
static float config_adc_filtered;
static float battery_adc_filtered;

static void adc_init(void) {
    // It takes ~10 ms for the readings to stabilize after power on.
    delay(15);
    config_adc_filtered = (float)analogRead(PIN_CONFIG_R2R);
    battery_adc_filtered = (float)analogRead(PIN_BATTERY_VOLT);
}

/// Sample at a fixed rate, so the filters don't depend on the loop rate.
static void adc_process(void) {
    static soft_timer_t timer_sample;
    if (!timer_is_expired(&timer_sample)) {
        return;
    }
    timer_set_relative_ms(&timer_sample, ADC_SAMPLE_INTERVAL_MS);
    config_adc_filtered += CONFIG_FILTER_COEFFICIENT * ((float)analogRead(PIN_CONFIG_R2R) - config_adc_filtered);
    battery_adc_filtered += BATTERY_FILTER_COEFFICIENT * ((float)analogRead(PIN_BATTERY_VOLT) - battery_adc_filtered);
}

static uint32_t get_config_reading_adc(void) {
    return (uint32_t)config_adc_filtered;
}

uint8_t get_current_config(void) {
    return config_cur;
}

void set_current_config(uint8_t config) {
    if (config >= CONFIG_NUM) {
        config = CONFIG_NUM - 1;
    }

    config_cur = config;
}

void debug_pin_enable(bool enable) {
    digitalWrite(PIN_DEBUG, enable ? HIGH : LOW);
}

void debug_pin_toggle(void) {
    digitalWrite(PIN_DEBUG, !digitalRead(PIN_DEBUG));
}

static void power_enable(bool enable) {
    digitalWrite(PIN_POWER_EN, enable ? HIGH : LOW);
}

static void voltage_divider_enable(bool enable) {
    digitalWrite(PIN_VOLT_DIV_EN, enable ? HIGH : LOW);
}

static void onboard_leds_disable(void) {
    // Set all led pins as input so that calling
    // digitalWrite has no effect.
    pinMode(LED_RED, INPUT);
    pinMode(LED_GREEN, INPUT);
    pinMode(LED_BLUE, INPUT);
}

/* --------------------------------- DISPLAY -------------------------------- */
static void leds_init(void) {
    if (!led_pwm->takeOwnership(LED_PWM_TOKEN)) {
        LOGE(MODULE_NAME, "LED PWM unavailable");
    }
    for (int led = 0; led < LED_NUM; led++) {
        led_pwm->addPin(led_pin_mapping[led]);
        // Off whenever the PWM is stopped (the leds are active low).
        digitalWrite(led_pin_mapping[led], HIGH);
        led_level[led] = 0;
    }
}

/// Set a led's brightness (0-255). The PWM, which keeps the 16 MHz clock
/// running, is stopped while all leds are off.
static void led_set(uint8_t led, uint8_t level) {
    if (led >= LED_NUM || led_level[led] == level) {
        return;
    }
    led_level[led] = level;

    // Inverted: the leds are active low. Starts the PWM if stopped.
    led_pwm->writePin(led_pin_mapping[led], level, true);

    for (int i = 0; i < LED_NUM; i++) {
        if (led_level[i] != 0) {
            return;
        }
    }
    led_pwm->stop();
}

static void led_enable(uint8_t led, bool enable) {
    led_set(led, enable ? LED_ON : 0);
}

/// Number of leds for the battery level: 3, 2, 1, or 0 when critical.
static uint8_t battery_led_count(float battery_voltage_mv) {
    if (battery_voltage_mv >= BAT_3_THRSH_MV) {
        return 3;
    }
    if (battery_voltage_mv >= BAT_2_THRSH_MV) {
        return 2;
    }
    if (battery_voltage_mv >= BAT_1_THRSH_MV) {
        return 1;
    }
    return 0;
}

void leds_enable(bool enable) {
    for (int led = 0; led < LED_NUM; led++) {
        led_enable(led, enable);
    }
}

/// Battery level on the leds; a low battery blinks its single led, faster when critical.
static void display_battery_level(void) {
    static soft_timer_t timer_blink;
    static bool toggle = true;

    uint8_t count = battery_led_count(get_battery_voltage_mv());
    if (count >= 2) {
        for (int led = 0; led < LED_NUM; led++) {
            led_enable(led, led < count);
        }
        return;
    }

    if (timer_is_expired(&timer_blink)) {
        timer_set_relative_ms(&timer_blink, count == 1 ? BATTERY_LOW_BLINK_MS : BATTERY_CRITICAL_BLINK_MS);
        toggle = !toggle;
    }
    led_enable(0, toggle);
    led_enable(1, false);
    led_enable(2, false);
}

/// While nothing is connected: the battery leds fade in and out (critical still blinks).
static void display_idle(void) {
    static soft_timer_t timer_step;

    uint8_t count = battery_led_count(get_battery_voltage_mv());
    if (count == 0) {
        display_battery_level();
        return;
    }
    if (!timer_is_expired(&timer_step)) {
        return;
    }
    timer_set_relative_ms(&timer_step, LED_FADE_STEP_MS);

    // Triangle wave, squared so the fade looks even to the eye.
    const uint32_t half = LED_FADE_PERIOD_MS / 2;
    uint32_t phase = millis() % LED_FADE_PERIOD_MS;
    uint32_t ramp = (phase < half ? phase : LED_FADE_PERIOD_MS - phase) * 255 / half;
    uint8_t brightness = (uint8_t)(ramp * ramp / 255);

    for (int led = 0; led < LED_NUM; led++) {
        led_set(led, led < count ? brightness : 0);
    }
}

/// Blink a warning once the auto-off timer expires, then power off; any
/// button press aborts it. Non-blocking. @return true while the warning runs.
static bool auto_off_process(void) {
    static bool active = false;
    static uint8_t toggles = 0;
    static soft_timer_t timer_blink;

    if (!active) {
        if (autooff_s == 0 || !timer_is_expired(&timer_autooff)) {
            return false;
        }
        active = true;
        toggles = 0;
        timer_set_relative_ms(&timer_blink, 0);
    }

    if (any_button_pressed()) {
        active = false;
        leds_enable(false);
        LOGI(MODULE_NAME, "Auto-off aborted!");
        refresh_autooff_timer();
        return true; // Consume this pass so the abort press isn't sent as a key.
    }

    if (!timer_is_expired(&timer_blink)) {
        return true;
    }
    if (toggles < AUTO_OFF_WARNING_TOGGLES) {
        leds_enable((toggles % 2) == 0);
        toggles++;
        timer_set_relative_ms(&timer_blink, AUTO_OFF_WARNING_BLINK_MS);
        return true;
    }

    active = false;
    leds_enable(false);
    LOGD(MODULE_NAME, "Auto-off timer expired after %lus, turning off if not connected to 5V USB.", autooff_s);
    delay(100);
    power_off();

    // Still running: powered by USB, so carry on.
    delay(100);
    power_enable(true);
    refresh_autooff_timer();
    return false;
}

static void display_battery_empty(void) {
    for (int i = 0; i < 5; i++) {
        leds_enable(true);
        delay(100);
        leds_enable(false);
        delay(100);
    }
}

void display_device_blink(void) {
    for (int i = 0; i < 4; i++) {
        leds_enable(true);
        delay(40);
        leds_enable(false);
        delay(60);
    }
}

static void display_config_changed(void) {
    for (int i = 0; i < 3; i++) {
        leds_enable(true);
        delay(40);
        leds_enable(false);
        delay(60);
    }
}

static void display_power_off(void) {
    for (int i = 0; i < 3; i++) {
        leds_enable(true);
        delay(80);
        leds_enable(false);
        delay(80);
    }
}

/* --------------------------------- BATTERY -------------------------------- */
static uint8_t battery_percent(float battery_voltage_mv) {
    return levels_battery_percent(battery_voltage_mv, BAT_EMPTY_THRSH_MV, BAT_FULL_MV);
}

static float get_battery_voltage_mv(void) {
    return (battery_adc_filtered / 4096.0f) * ADC_RANGE_MV * VOLTAGE_DIVIDER_FACTOR;
}

/* ----------------------------- CLICK HANDLERS ----------------------------- */
static void pressed_handler(Button2& btn) {
    LOGD(MODULE_NAME, "B%d: press", btn.getID() + 1);
    ble_send_keypress(&settings->configs[config_cur].button_configs[btn.getID()].keycodes[SINGLE_CLICK], true);
    cmd_send_keypress((enum buttons)btn.getID(), true);
    refresh_autooff_timer();
}

static void released_handler(Button2& btn) {
    LOGD(MODULE_NAME, "B%d: release", btn.getID() + 1);
    ble_send_keypress(&settings->configs[config_cur].button_configs[btn.getID()].keycodes[SINGLE_CLICK], false);
    cmd_send_keypress((enum buttons)btn.getID(), false);
    refresh_autooff_timer();
}

static void single_click_handler(Button2& btn) {
    LOGD(MODULE_NAME, "B%d: single", btn.getID() + 1);
    ble_send_keyclick(&settings->configs[config_cur].button_configs[btn.getID()].keycodes[SINGLE_CLICK]);
    cmd_send_keyclick((enum buttons)btn.getID(), SINGLE_CLICK);
    refresh_autooff_timer();
}

static void double_click_handler(Button2& btn) {
    LOGD(MODULE_NAME, "B%d: double", btn.getID() + 1);
    ble_send_keyclick(&settings->configs[config_cur].button_configs[btn.getID()].keycodes[DOUBLE_CLICK]);
    cmd_send_keyclick((enum buttons)btn.getID(), DOUBLE_CLICK);
    refresh_autooff_timer();
}

static void triple_click_handler(Button2& btn) {
    LOGD(MODULE_NAME, "B%d: triple", btn.getID() + 1);
    ble_send_keyclick(&settings->configs[config_cur].button_configs[btn.getID()].keycodes[TRIPLE_CLICK]);
    cmd_send_keyclick((enum buttons)btn.getID(), TRIPLE_CLICK);
    refresh_autooff_timer();

    // Debug print info.
    print_tapdancer_information();

    // Display battery voltage.
    set_startup_timer();
}

static void long_press_handler(Button2& btn) {
    LOGD(MODULE_NAME, "B%d: long press", btn.getID() + 1);

    // Check whether to send a keycode or to turn off the device.
    if (keyreport_is_empty(&settings->configs[config_cur].button_configs[btn.getID()].keycodes[LONG_PRESS])) {
        turn_off_by_button(btn);
    } else {
        ble_send_keyclick(&settings->configs[config_cur].button_configs[btn.getID()].keycodes[LONG_PRESS]);
        cmd_send_keyclick((enum buttons)btn.getID(), LONG_PRESS);
        refresh_autooff_timer();
    }
}

static void direct_long_press_handler(Button2& btn) {
    LOGD(MODULE_NAME, "B%d: long press (direct)", btn.getID() + 1);

    // Release the held key so the host isn't left with a stuck key.
    ble_send_keypress(&settings->configs[config_cur].button_configs[btn.getID()].keycodes[SINGLE_CLICK], false);
    cmd_send_keypress((enum buttons)btn.getID(), false);
    turn_off_by_button(btn);
}

static void turn_off_by_button(Button2& btn) {
    LOGD(MODULE_NAME, "Turning off device...");

    cmd_send_keyclick((enum buttons)btn.getID(), LONG_PRESS);
    refresh_autooff_timer();

    ble_disconnect_all();
    display_power_off();
    power_off();

    // On USB power the watchdog restarts the device, which is intended.
    while (true) {
        if (Serial) {
            NVIC_SystemReset();
        }
        delay(100);
    }
}

/* --------------------------------- TIMERS --------------------------------- */
static void reset_battery_timer() {
    timer_set_relative_ms(&timer_battery, BAT_MEASUREMENT_INTERVAL_MS);
}

void refresh_autooff_timer(void) {
    // Nothing connected: turn off sooner, unless the config's time is shorter.
    uint32_t seconds = settings->configs[config_cur].time_autooff_s;
    if (ble_get_connected() == 0 && AUTO_OFF_UNCONNECTED_S > 0 && (seconds == 0 || seconds > AUTO_OFF_UNCONNECTED_S)) {
        seconds = AUTO_OFF_UNCONNECTED_S;
    }
    autooff_s = seconds;
    timer_set_relative_s(&timer_autooff, seconds);
}

static void set_startup_timer() {
    timer_set_relative_ms(&timer_startup, TIME_DISPLAY_BATTERY_VOLTAGE_MS);
}

/* ---------------------------------- DEBUG --------------------------------- */
static void print_tapdancer_information(void) {
    // Retrieve relevant information.
    const char* bootloader_version = getBootloaderVersion();
    const char* mcu_unique_id = getMcuUniqueID();

    // Print information.
    LOGI(MODULE_NAME, "------------------- TAPDANCER -------------------");
    LOGI(MODULE_NAME, "Software:       %s - %s", SOFTWARE_VERSION, BUILD_TIME);
    LOGI(MODULE_NAME, "Hardware:       %s", HARDWARE_REVISION);
    LOGI(MODULE_NAME,
         "Battery:        %.2fmV / %d%%",
         get_battery_voltage_mv(),
         battery_percent(get_battery_voltage_mv()));
    LOGI(MODULE_NAME, "BLE Name:       %s", ble_name);
    LOGI(MODULE_NAME, "Bootloader:     %s", bootloader_version);
    LOGI(MODULE_NAME, "MCU ID:         %s", mcu_unique_id);

    // BLE_GAP_ADDR_TYPE_PUBLIC                        0x00 ///< Public (identity) address.
    // BLE_GAP_ADDR_TYPE_RANDOM_STATIC                 0x01 ///< Random static (identity) address.
    // BLE_GAP_ADDR_TYPE_RANDOM_PRIVATE_RESOLVABLE     0x02 ///< Random private resolvable address.
    // BLE_GAP_ADDR_TYPE_RANDOM_PRIVATE_NON_RESOLVABLE 0x03 ///< Random private non-resolvable address.
    // BLE_GAP_ADDR_TYPE_ANONYMOUS                     0x7F ///< An advertiser may advertise without its address.
    uint8_t mac_address[6] = {0};
    uint8_t address_type = 0;
    address_type = ble_get_address(mac_address);
    LOGNI(MODULE_NAME, "BLE address:    ");
    for (uint8_t b = 0; b < 6; b++) {
        if (b != 5) {
            LOGNI("", "%02lX:", mac_address[5 - b]);
        } else {
            LOGNI("", "%02lX", mac_address[5 - b]);
        }
    }
    LOGNI("", " ");
    switch (address_type) {
    case BLE_GAP_ADDR_TYPE_PUBLIC:
        LOGI("", "public");
        break;
    case BLE_GAP_ADDR_TYPE_RANDOM_STATIC:
        LOGI("", "random static");
        break;
    case BLE_GAP_ADDR_TYPE_RANDOM_PRIVATE_RESOLVABLE:
        LOGI("", "random private resolvable");
        break;
    case BLE_GAP_ADDR_TYPE_RANDOM_PRIVATE_NON_RESOLVABLE:
        LOGI("", "random private non resolvable");
        break;
    case BLE_GAP_ADDR_TYPE_ANONYMOUS:
        LOGI("", "anonymous");
        break;
    default:
        break;
    }

    LOGI(MODULE_NAME, "TX Power:       %d dB", ble_get_tx_power());
    ble_print_connected_devices();
    ble_print_bond_list();
    settings_print_config(config_cur);

    LOGI(MODULE_NAME, "----------------------------------------------------");
    LOGI(MODULE_NAME, "");
}
