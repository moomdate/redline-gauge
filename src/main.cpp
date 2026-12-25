// REDLINE — racing dash for the CYD (ESP32-2432S028R family)
// Copyright (c) 2026 moomdate. PolyForm Noncommercial 1.0.0 — see LICENSE.md
//
//   core 0 : data task  — active DataSource (simulator / serial / OBD-II BT / custom) + serial commands
//   core 1 : loop()     — touch, GaugeModel, partial-redraw renderer, settings page, LED + buzzer
//
// Touch (gauge):  SETUP button or status bar -> settings page
//                 hold main area   -> throttle, in SIM TOUCH (further right = more throttle)
//                 long-press main  -> reset peak RPM (other sources)
// Serial: mode=sim|touch|serial|obd|custom  theme=ice|lime|amber  shift=7000  bright=80
//         beep=on|off  peak=reset  help    — plus data lines in SERIAL mode.
#include <Arduino.h>
#include <Preferences.h>
#include "ui/touch_cal_ui.h"
#include <TFT_eSPI.h>
#include "hw/xpt2046_touch.h"
#include <driver/gpio.h>

#include "config.h"
#include "settings.h"
#include "data/gauge_bus.h"
#include "data/sim_source.h"
#include "data/serial_source.h"
#include "data/obd_source.h"
#include "data/custom_source.h"
#include "data/honda_source.h"
#include "ui/link_ui.h"
#include "ui/dtc_ui.h"
#include "ui/scan_ui.h"
#include "ui/i18n.h"
#include "data/obd_source.h"
#include "ui/gauge_model.h"
#include "ui/gauge_ui.h"
#include "ui/v2/data_wave_ui.h"
#include "ui/v2/race_code_ui.h"
#include "ui/settings_ui.h"
#include "ui/splash_ui.h"
#include "ui/theme.h"
#include "ui/drag_timer.h"
#include "ui/timer_ui.h"

static TFT_eSPI  tft;
//                        CS CLK DIN DOUT  (bit-banged XPT2046, see hw/xpt2046_touch.h)
static Xpt2046Touch touch(33, 25, 32, 39);
static Preferences prefs;

// ---- touch calibration ------------------------------------------------------------------------
// BOOT button (or serial `touchcal`) opens the calibration screen; the result lives in NVS
// "touch"/"cal". Without one, the TOUCH_CAL_* build defaults (config.h / platformio.ini) apply.
static const int BOOT_BTN_PIN = 0;
static TouchCal touchCal = { TOUCH_CAL_XMIN, TOUCH_CAL_XMAX, TOUCH_CAL_YMIN, TOUCH_CAL_YMAX, TOUCH_CAL_AXIS };
static volatile bool touchCalRequested = false;

static void applyTouchCal() {
    touch.setCal(touchCal.xmin, touchCal.xmax, touchCal.ymin, touchCal.ymax, 320, 240, touchCal.axis);
}

static void loadTouchCal() {
    Preferences p;
    if (p.begin("touch", true)) {
        TouchCal c;
        if (p.getBytes("cal", &c, sizeof c) == sizeof c) touchCal = c;
        p.end();
    }
    applyTouchCal();
    Serial.printf("[touch] setCal(%d, %d, %d, %d, %d)  (BOOT button = calibrate)\n",
                  touchCal.xmin, touchCal.xmax, touchCal.ymin, touchCal.ymax, touchCal.axis);
}

static void saveTouchCal(bool clear = false) {
    Preferences p;
    if (!p.begin("touch", false)) return;
    if (clear) p.remove("cal");
    else p.putBytes("cal", &touchCal, sizeof touchCal);
    p.end();
}


// ---- data sources (order = SourceId in settings.h) -----------------------------------
static SimSource    simAuto(false);
static SimSource    simTouch(true);
static SerialSource serialSrc;
static ObdSource    obdSrc;
static CustomSource customSrc;
static HondaKSource hondaSrc;
static DataSource *const sources[SRC_COUNT] = { &simAuto, &simTouch, &serialSrc, &obdSrc, &customSrc, &hondaSrc };

static volatile int requestedSrc = SRC_SIM_AUTO;
static volatile int activeSrc = -1;
static volatile bool g_reinitSrc = false;    // restart the active source (e.g. HONDA K UART changed)

// ---- settings --------------------------------------------------------------------------
static Settings settings;

static void loadSettings() {
    prefs.begin("gauge", false);
    settings.theme      = prefs.getUChar("theme", settings.theme);
    settings.source     = prefs.getUChar("src", settings.source);
    settings.shiftRpm   = prefs.getUShort("shift", settings.shiftRpm);
    settings.brightness = prefs.getUChar("bright", settings.brightness);
    settings.beep       = prefs.getBool("beep", settings.beep);
    settings.panels     = prefs.getUChar("panels", settings.panels);
    settings.gearMode   = prefs.getUChar("gearm", settings.gearMode);
    settings.invert     = prefs.getBool("invert", settings.invert);
    uint8_t items[3];
    if (prefs.getBytesLength("pitems") == sizeof items && prefs.getBytes("pitems", items, sizeof items) == sizeof items)
        for (int i = 0; i < 3; i++) if (items[i] < PI_COUNT) settings.panelItem[i] = items[i];
    settings.klineUart = prefs.getUChar("kuart", settings.klineUart);
    if (settings.klineUart != 0 && settings.klineUart != 2) settings.klineUart = 2;
    settings.units = prefs.getUChar("units", settings.units) ? 1 : 0;
    settings.lang = prefs.getUChar("lang", settings.lang) ? 1 : 0;
    settings.hondaModel = prefs.getUChar("hmodel", settings.hondaModel);
    if (settings.hondaModel >= HM_COUNT) settings.hondaModel = HM_WAVE110;
    settings.hondaAuto = prefs.getBool("hauto", settings.hondaAuto);
    settings.skin = prefs.getUChar("skin", settings.skin);
    if (settings.skin >= SKIN_COUNT) settings.skin = SKIN_DEFAULT;
    settings.alerts = prefs.getBool("alerts", settings.alerts);
    settings.alertCoolant = prefs.getUChar("alcool", settings.alertCoolant);
    settings.alertVoltLo  = prefs.getUChar("alvlo", settings.alertVoltLo);
    settings.alertIat     = prefs.getUChar("aliat", settings.alertIat);
    settings.alertCoolant = constrain(settings.alertCoolant, Settings::kCoolMin, Settings::kCoolMax);
    settings.alertVoltLo  = constrain(settings.alertVoltLo, Settings::kVLoMin, Settings::kVLoMax);
    settings.alertIat     = constrain(settings.alertIat, Settings::kIatMin, Settings::kIatMax);
    if (settings.panels >= PANELS_COUNT) settings.panels = PANELS_AUTO;
    if (settings.gearMode >= GEARMODE_COUNT) settings.gearMode = GEARMODE_AUTO;
    if (settings.theme >= THEME_COUNT) settings.theme = 0;
    if (settings.source == SRC_COUNT) settings.source = SRC_HONDA;   // 1.6.9 and older: H TEST (gone)
    if (settings.source >= SRC_COUNT) settings.source = SRC_SIM_AUTO;
    settings.shiftRpm = constrain(settings.shiftRpm, Settings::kShiftMin, Settings::kShiftMax);
    settings.brightness = constrain(settings.brightness, Settings::kBrightMin, 100);
}

static void saveSettings() {   // Preferences only writes keys whose value changed
    prefs.putUChar("theme", settings.theme);
    prefs.putUChar("src", settings.source);
    prefs.putUShort("shift", settings.shiftRpm);
    prefs.putUChar("bright", settings.brightness);
    prefs.putBool("beep", settings.beep);
    prefs.putUChar("panels", settings.panels);
    prefs.putUChar("gearm", settings.gearMode);
    prefs.putBool("invert", settings.invert);
    uint8_t items[3];
    if (prefs.getBytes("pitems", items, sizeof items) != sizeof items || memcmp(items, settings.panelItem, sizeof items))
        prefs.putBytes("pitems", settings.panelItem, sizeof settings.panelItem);
    prefs.putUChar("kuart", settings.klineUart);
    prefs.putUChar("units", settings.units);
    prefs.putUChar("lang", settings.lang);
    prefs.putUChar("hmodel", settings.hondaModel);
    prefs.putBool("hauto", settings.hondaAuto);
    prefs.putUChar("skin", settings.skin);
    prefs.putBool("alerts", settings.alerts);
    prefs.putUChar("alcool", settings.alertCoolant);
    prefs.putUChar("alvlo", settings.alertVoltLo);
    prefs.putUChar("aliat", settings.alertIat);
}

static void backlightBegin() {
#if BACKLIGHT_DIMMING
    // Explicit channel 8 (low-speed group: its own timers, apart from the speaker on ch0).
    // ESP32 LEDC latches one duty update per PWM period: a second ledcWrite inside the
    // same 200 us is lost. Attaching writes duty 0 itself, so wait a period before the
    // caller's setBacklight() - otherwise that write is dropped and the screen stays dark.
    ledcAttachChannel(TFT_BL, 5000, 8, 8);           // after tft.init() has driven TFT_BL HIGH
    delayMicroseconds(500);
#else
    pinMode(TFT_BL, OUTPUT);
    digitalWrite(TFT_BL, HIGH);                      // full on: this board can't dim with PWM
#endif
}

static void setBacklight(uint8_t pct) {
#if BACKLIGHT_DIMMING
    ledcWrite(TFT_BL, (uint32_t)pct * 255 / 100);
#else
    (void)pct;
#endif
}

// ---- serial commands --------------------------------------------------------------------------
// Read in loop() (core 1), NOT in the data task: the OBD source can sit in a blocking
// Bluetooth connect for 10+ s, and commands must still work meanwhile.
static void applySettings(const Settings &next, bool repaint = true);
static void skinSetTheme(uint8_t theme);
static void skinRender(const GaugeView &v);
static int  skinLastPushed();
static GaugeModel model;
static void printHelp() {
    Serial.println(F(
        "\n=== REDLINE " REDLINE_VERSION " — crafted by birdlab.th (birdlab.moomdate.tech) ===\n"
        "  mode=sim|touch|serial|obd|custom|honda   theme=ice|lime|amber   shift=7000\n"
        "  bright=20..100   beep=on|off   peak=reset   help\n"
        "  panels=auto|standard|hybrid   gearmode=auto|off   invert=on|off (panel colours)\n"
        "  touchcal (or BOOT button)   touchcal=reset   touchcal=xmin,xmax,ymin,ymax,axis\n"
        "  timer   timerlog   timerlog=clear   kdump (HONDA K raw tables)   klineinvert=on|off\n"
        "  klineuart=2|0 (HONDA K pins: 2=GPIO22/27, 0=GPIO3/1 USB header; 0 turns the USB log off)\n"
        "  hmodel=auto|wave|giorno|pcx (HONDA K bike; auto = from the ECU ID)\n"
        "  dtc (HONDA K: read the fault codes)   dtc=clear (ignition on, engine stopped)\n"
        "  units=kmh|mph (speed display)   lang=en|th (UI language)\n"
        "  obd=scan | obd=AA:BB:CC:DD:EE:FF   obdpin=1234|0000 (empty = auto)\n"
        "data (SERIAL mode):  rpm=3200 spd=86 clt=87 volt=13.9 iat=42 tps=30 fuel=65\n"
        "           or JSON:  {\"rpm\":3200,\"speed\":86,\"coolant\":87,\"voltage\":13.9}\n"
        "extra: fuelrate=2.4 stft=-1.5 ltft=2 map=34 ign=12.5 o2mv=450\n"));
}

static bool keyIs(const char *p, const char *key, const char **val) {
    size_t n = strlen(key);
    if (strncasecmp(p, key, n)) return false;
    p += n;
    if (*p != '=' && *p != ':' && *p != ' ') return false;
    while (*p == '=' || *p == ':' || *p == ' ') p++;
    *val = p;
    return true;
}

static void runBench();
static void openTimer();
static void printRunLog();
static void clearRunLog();

static void handleLine(char *line) {
    char *p = line;
    while (*p == ' ') p++;
    if (!*p) return;
    const char *v;

    Settings s = settings;
    bool changed = true;

    if (keyIs(p, "mode", &v)) {
        static const char *const keys[SRC_COUNT] = { "sim", "touch", "serial", "obd", "custom", "honda" };
        int found = -1;
        for (int i = 0; i < SRC_COUNT; i++) if (!strncasecmp(v, keys[i], strlen(keys[i]))) found = i;
        if (!strncasecmp(v, "auto", 4)) found = SRC_SIM_AUTO;
        if (!strncasecmp(v, "kline", 5)) found = SRC_HONDA;
        if (found < 0) { Serial.println("[gauge] unknown mode"); return; }
        s.source = found;
    } else if (keyIs(p, "theme", &v)) {
        int found = -1;
        for (int i = 0; i < THEME_COUNT; i++) if (!strncasecmp(v, kThemes[i].key, strlen(kThemes[i].key))) found = i;
        if (found < 0) { Serial.println("[gauge] themes: ice lime amber"); return; }
        s.theme = found;
    } else if (keyIs(p, "shift", &v)) {
        s.shiftRpm = constrain(atoi(v), Settings::kShiftMin, Settings::kShiftMax);
    } else if (keyIs(p, "bright", &v)) {
#if BACKLIGHT_DIMMING
        s.brightness = constrain(atoi(v), Settings::kBrightMin, 100);
#else
        Serial.println("[gauge] brightness is fixed: this board's backlight can't dim (BACKLIGHT_DIMMING 0)");
        return;
#endif
    } else if (keyIs(p, "panels", &v)) {
        if (!strncasecmp(v, "auto", 4)) s.panels = PANELS_AUTO;
        else if (!strncasecmp(v, "std", 3) || !strncasecmp(v, "standard", 8)) s.panels = PANELS_STANDARD;
        else if (!strncasecmp(v, "hyb", 3)) s.panels = PANELS_HYBRID;
        else { Serial.println("[gauge] panels=auto|standard|hybrid"); return; }
    } else if (!strncasecmp(p, "touchcal", 8)) {
        // touchcal              -> open the calibration screen (same as the BOOT button)
        // touchcal=reset        -> back to the build defaults
        // touchcal=x0,x1,y0,y1,axis -> set directly (numbers from another board / the screen)
        const char *eq = strchr(p, '=');
        if (!eq) { touchCalRequested = true; return; }
        if (!strncasecmp(eq + 1, "reset", 5)) {
            touchCal = { TOUCH_CAL_XMIN, TOUCH_CAL_XMAX, TOUCH_CAL_YMIN, TOUCH_CAL_YMAX, TOUCH_CAL_AXIS };
            saveTouchCal(true);
        } else {
            int x0, x1, y0, y1, ax = 1;
            if (sscanf(eq + 1, "%d,%d,%d,%d,%d", &x0, &x1, &y0, &y1, &ax) < 4) {
                Serial.println("[gauge] touchcal | touchcal=reset | touchcal=xmin,xmax,ymin,ymax,axis");
                return;
            }
            touchCal = { (int16_t)x0, (int16_t)x1, (int16_t)y0, (int16_t)y1, (uint8_t)(ax ? 1 : 0) };
            saveTouchCal();
        }
        applyTouchCal();
        Serial.printf("[touch] setCal(%d, %d, %d, %d, %d) saved\n", touchCal.xmin, touchCal.xmax,
                      touchCal.ymin, touchCal.ymax, touchCal.axis);
        return;
    } else if (keyIs(p, "invert", &v)) {
        s.invert = !strncasecmp(v, "on", 2) || *v == '1';
    } else if (keyIs(p, "gearmode", &v)) {           // not "gear=": that's a data key
        if (!strncasecmp(v, "auto", 4) || !strncasecmp(v, "on", 2)) s.gearMode = GEARMODE_AUTO;
        else if (!strncasecmp(v, "off", 3)) s.gearMode = GEARMODE_OFF;
        else { Serial.println("[gauge] gearmode=auto|off"); return; }
    } else if (keyIs(p, "beep", &v)) {
        s.beep = !strncasecmp(v, "on", 2) || *v == '1';
    } else if (keyIs(p, "obdpin", &v)) {
        char arg[32];
        snprintf(arg, sizeof arg, "pin=%s", v);
        ObdSource::command(arg);
        return;
    } else if (keyIs(p, "obd", &v)) {
        if (!ObdSource::command(v)) Serial.println("[gauge] obd=scan | obd=AA:BB:CC:DD:EE:FF | obdpin=1234");
        return;
    } else if (keyIs(p, "timerlog", &v)) {
        if (!strncasecmp(v, "clear", 5)) clearRunLog();
        else Serial.println("[gauge] timerlog | timerlog=clear");
        return;
    } else if (!strncasecmp(p, "timerlog", 8)) {
        printRunLog();
        return;
    } else if (!strncasecmp(p, "timer", 5)) {
        openTimer();
        return;
    } else if (keyIs(p, "units", &v)) {
        s.units = (!strncasecmp(v, "mph", 3)) ? 1 : 0;
    } else if (keyIs(p, "lang", &v)) {
        s.lang = (!strncasecmp(v, "th", 2)) ? 1 : 0;
    } else if (keyIs(p, "alerts", &v)) {
        s.alerts = (!strncasecmp(v, "on", 2) || *v == '1');
    } else if (keyIs(p, "hmodel", &v)) {
        s.hondaAuto = !strncasecmp(v, "auto", 4);
        if (!s.hondaAuto)
            s.setHondaModel((!strncasecmp(v, "gior", 4) || !strncasecmp(v, "lead", 4)) ? HM_GIORNO
                            : !strncasecmp(v, "pcx", 3)                                ? HM_PCX
                                                                                       : HM_WAVE110);
    } else if (keyIs(p, "skin", &v)) {
        s.skin = (!strncasecmp(v, "data", 4) || !strncasecmp(v, "wave", 4)) ? SKIN_DATA_WAVE
               : (!strncasecmp(v, "race", 4))                                ? SKIN_RACE_CODE
                                                                             : SKIN_DEFAULT;
    } else if (keyIs(p, "klineuart", &v)) {
        s.klineUart = (atoi(v) == 0) ? 0 : 2;          // applied below via applySettings
    } else if (keyIs(p, "klineinvert", &v)) {
        HondaKSource::setInvert(!strncasecmp(v, "on", 2) || *v == '1');
        Serial.printf("[gauge] K-line polarity %s (saved; applies on the next connect)\n",
                      HondaKSource::invert() ? "INVERTED (opto interface)" : "normal");
        return;
    } else if (!strncasecmp(p, "dtc", 3)) {              // dtc = read, dtc=clear = clear + read again
        LinkStatus link;
        const bool live = activeSrc == SRC_HONDA && sources[SRC_HONDA]->linkStatus(link) && link.state == LS_LIVE;
        if (live) HondaKSource::requestDtc(keyIs(p, "dtc", &v) && !strncasecmp(v, "clear", 5));
        else Serial.println("[gauge] fault codes need mode=honda and a connected ECU (ignition on)");
        return;
    } else if (!strncasecmp(p, "kdump", 5)) {
        HondaKSource::dumpOn = !HondaKSource::dumpOn;
        Serial.printf("[gauge] K-line table dump %s%s\n", HondaKSource::dumpOn ? "ON" : "OFF",
                      activeSrc == SRC_HONDA ? "" : " (needs mode=honda)");
        return;
    } else if (!strncasecmp(p, "bench", 5)) {
        runBench();
        return;
    } else if (!strncasecmp(p, "peak", 4)) {
        model.resetPeaks();
        Serial.println("[gauge] ok  peak reset");
        return;
    } else if (!strncasecmp(p, "help", 4) || *p == '?') {
        printHelp();
        return;
    } else {
        changed = false;
    }

    if (changed) {
        applySettings(s);
        // confirm, so someone typing into `pio device monitor` sees it worked
        static const char *const panelKeys[PANELS_COUNT] = { "auto", "standard", "hybrid" };
        Serial.printf("[gauge] ok  theme=%s shift=%u beep=%s panels=%s gearmode=%s source=%s",
                      kThemes[settings.theme].key, settings.shiftRpm, settings.beep ? "on" : "off",
                      panelKeys[settings.panels], settings.gearMode == GEARMODE_OFF ? "off" : "auto",
                      sources[settings.source]->name());
#if BACKLIGHT_DIMMING
        Serial.printf(" bright=%u%%", settings.brightness);
#endif
        Serial.println();
        return;
    }
    int n = SerialSource::feed(p, activeSrc == SRC_SERIAL);
    // An external board may stream 20 lines/s: each hint prints at most every 5 s.
    static uint32_t lastIgnored = 0, lastUnknown = 0;
    uint32_t now = millis();
    if (n && activeSrc != SRC_SERIAL && (!lastIgnored || now - lastIgnored > 5000)) {
        Serial.println("[gauge] data ignored — switch to SERIAL first (mode=serial)");
        lastIgnored = now;
    } else if (!n && (!lastUnknown || now - lastUnknown > 5000)) {
        Serial.printf("[gauge] ? unknown: '%.40s' — type help\n", p);
        lastUnknown = now;
    }
}

// Collects one text line per input; USB and the external UART each keep their own
// buffer so interleaved bytes from the two can't corrupt each other.
struct LineReader {
    char   buf[160];
    size_t len = 0;
    void poll(Stream &in) {
        while (in.available()) {
            char c = (char)in.read();
            if (c == '\n' || c == '\r') {
                buf[len] = 0;
                if (len) handleLine(buf);
                len = 0;
            } else if (len < sizeof(buf) - 1) {
                buf[len++] = c;
            }
        }
    }
};

static void pollSerial() {
    static LineReader usb;
    if (!HondaKSource::ownsConsole()) usb.poll(Serial);   // UART0 is the K-line now
#if EXT_SERIAL_RX_PIN >= 0
    static LineReader ext;
    if (!HondaKSource::ownsUart) ext.poll(Serial2);  // HONDA K borrows the UART for K-line
#endif
}

static void dataTask(void *) {
    for (;;) {
        if (g_reinitSrc && activeSrc >= 0) {           // restart the current source in place
            g_reinitSrc = false;
            sources[activeSrc]->end();
            sources[activeSrc]->begin();
        }
        int req = requestedSrc;
        if (req != activeSrc) {
            if (activeSrc >= 0) sources[activeSrc]->end();
            bus::clear();
            Serial.printf("[gauge] source -> %s\n", sources[req]->name());
            sources[req]->begin();
            activeSrc = req;
        }
        sources[activeSrc]->poll();
        vTaskDelay(pdMS_TO_TICKS(4));
    }
}

// ---- outputs: RGB LED + speaker ---------------------------------------------------------
static uint32_t toneOffAt = 0;

// Speaker on LEDC channel 0, 10-bit. Frequency change and duty are separate single writes:
// ledcWriteTone() writes 50 % duty itself, and a second ledcWrite right after it falls in the
// same PWM period and is lost (the tone then played at full volume).
static void toneOn(uint32_t freq) {
    ledcChangeFrequency(PIN_SPEAKER, freq, 10);
    ledcWrite(PIN_SPEAKER, 512u * SPEAKER_VOLUME / 100);   // 512 = 50 % duty = loudest
}
static void toneOff() { ledcWrite(PIN_SPEAKER, 0); }

static void beep(uint32_t freq, uint32_t ms, bool force = false) {
    if (!settings.beep && !force) return;
    toneOn(freq);
    toneOffAt = millis() + ms;
}

// Touch feedback click: plays to the end BEFORE the screen redraws. A beep's current draw
// overlapping a big SPI push garbled the 80 MHz picture now and then (seen on a CYD with a
// PWM-dimmed backlight), so UI clicks never overlap drawing. Always plays, even with BEEP off.
static void click(uint32_t freq = 2400, uint32_t ms = 15) {
    toneOn(freq);
    delay(ms);
    toneOff();
    toneOffAt = 0;
}

static void setLed(bool r, bool g, bool b) {       // active LOW
    digitalWrite(PIN_LED_R, !r);
    digitalWrite(PIN_LED_G, !g);
    digitalWrite(PIN_LED_B, !b);
}

static void updateOutputs(const GaugeView *v) {
    static bool wasShift = false, wasCrit = false;
    static uint32_t nextCritBeep = 0;
    bool shift = v && v->shift;
    // Critical warnings (LED + beep) are gated by the ALERT setting, like the on-screen banner.
    bool crit = settings.alerts && v &&
                ((v->coolValid && v->coolLvl == LV_CRIT) || (v->voltValid && v->voltLvl == LV_CRIT) ||
                 (v->iatValid && v->iatLvl == LV_CRIT));

    if (shift)      setLed(v->shiftFlash, false, false);      // red strobe = shift now
    else if (crit)  setLed(v->blink, v->blink, false);         // amber blink = check a gauge
    else            setLed(false, false, false);

    if (shift && !wasShift) beep(3200, 70);
    // Beep on entering a critical state, then nag every 4 s while it persists (unless shifting).
    if (crit && !shift && (!wasCrit || (int32_t)(millis() - nextCritBeep) >= 0)) {
        beep(1100, 180);
        nextCritBeep = millis() + 4000;
    }
    wasShift = shift;
    wasCrit = crit;

    if (toneOffAt && (int32_t)(millis() - toneOffAt) >= 0) {
        toneOff();
        toneOffAt = 0;
    }
}

// ---- screens ------------------------------------------------------------------------------------
enum Screen { SCR_GAUGE, SCR_SETTINGS, SCR_TIMER, SCR_LOG, SCR_LINK, SCR_BTSCAN, SCR_DTC };
static Screen screen = SCR_GAUGE;

// ---- drag timer ---------------------------------------------------------------------------------
static DragTimer dragTimer;
static RunLog    runLog;

static void loadRunLog() {
    Preferences p;
    if (!p.begin("timer", false)) return;
    RunLog tmp;
    if (p.getBytesLength("log") == sizeof(RunLog) && p.getBytes("log", &tmp, sizeof tmp) == sizeof tmp &&
        tmp.version == runLog.version && tmp.count <= RunLog::kMax)
        runLog = tmp;
    p.end();
}

static void saveRunLog() {
    Preferences p;
    if (!p.begin("timer", false)) return;
    p.putBytes("log", &runLog, sizeof runLog);
    p.end();
}

static void printRunLog() {
    // segments are km/h splits (0-100 ..) for km/h runs and 0-60 / 60-80 / 80-100 / 0-120 / 100-120 mph for mph runs
    static const char *const names[SEG_COUNT] = { "split1", "split2", "split3", "full", "last" };
    Serial.printf("run,unit");
    for (const char *n : names) Serial.printf(",%s", n);
    Serial.println(",max_kmh,to_max_s");
    for (int i = runLog.count - 1; i >= 0; i--) {             // oldest first, like a spreadsheet
        const RunRecord &r = runLog.runs[i];
        Serial.printf("%u,%s", r.seq & 0x7FFF, (r.seq & RUN_MPH) ? "mph" : "kmh");
        for (int s = 0; s < SEG_COUNT; s++)
            if (r.cs[s] == RUN_NONE) Serial.print(",");
            else Serial.printf(",%u.%02u", r.cs[s] / 100, r.cs[s] % 100);
        Serial.printf(",%u,%u.%02u\n", r.maxKmh, r.toMaxCs / 100, r.toMaxCs % 100);
    }
}

static void clearRunLog() {
    runLog.clear();
    saveRunLog();
    Serial.println("[gauge] run log cleared");
    if (screen == SCR_LOG) timer_ui::drawLog(runLog);
}

static void openTimer() {
    screen = SCR_TIMER;
    SimSource::touchThrottle = 0;
    dragTimer.again();
    ObdSource::fastSpeed = true;
    SimSource::dragMode = true;                    // SIM AUTO drives launches from a stop
    SimSource::restartDrag = true;                 // … starting at the line, even if it was mid-run
    gauge_ui::setTheme(kThemes[settings.theme]);   // repaint the art; timer_ui draws on it
    timer_ui::invalidate();
}

static void openRunLog() {
    screen = SCR_LOG;
    timer_ui::drawLog(runLog);
}

static void backToTimer() {
    screen = SCR_TIMER;
    gauge_ui::setTheme(kThemes[settings.theme]);
    timer_ui::invalidate();
}

// Apply `next` over the current settings; only what actually changed is touched.
// repaint=false when the settings page already redrew itself (tap on the page).
static void applySettings(const Settings &next, bool repaint) {
    Settings prev = settings;
    settings = next;
    if (next.source != prev.source) {
        requestedSrc = next.source;
        if (activeSrc == SRC_OBD) Serial.println("[gauge] switching after the Bluetooth attempt finishes…");
    }
    if (next.brightness != prev.brightness) setBacklight(next.brightness);
    if (next.invert != prev.invert) {
        tft.invertDisplay(next.invert);
        Serial.printf("[gauge] colour inversion %s\n", next.invert ? "ON" : "OFF");
    }
    model.setShiftRpm(next.shiftRpm);
    model.setPanels(next.panels);
    model.setGearHidden(next.gearMode == GEARMODE_OFF);
    gauge_ui::setPanelItems(next.panelItem);
    gauge_ui::setUnits(next.units);
    data_wave_ui::setUnits(next.units);
    race_code_ui::setUnits(next.units);
    timer_ui::setUnits(next.units);
    dragTimer.setMph(next.units != 0);              // splits 0-60/60-80/80-100/0-120 mph
    gauge_ui::setAlertsEnabled(next.alerts);
    gauge_ui::setTempIsOil(next.source == SRC_HONDA && next.hondaModel == HM_WAVE110);   // Wave = air-cooled (OIL TEMP)
    HondaKSource::setPreferWave(next.hondaModel == HM_WAVE110);   // which main table to try first
    model.setAlertThresholds(next.alertCoolant, next.alertVoltLo / 10.0f, next.alertIat);
    if (next.lang != prev.lang) { i18n::set(next.lang); gauge_ui::invalidate(); }
    ObdSource::setShownItems(next.panelItem);
    if (next.klineUart != prev.klineUart) {
        HondaKSource::setUart(next.klineUart);
        if (activeSrc == SRC_HONDA) g_reinitSrc = true;   // reconnect on the new pins
    }
    SimSource::hybrid = next.panels == PANELS_HYBRID;
    if (screen == SCR_GAUGE) {
        if (next.skin != prev.skin || next.theme != prev.theme) skinSetTheme(next.theme);
    } else if (repaint) {
        settings_ui::draw(settings);
    }
    saveSettings();
}

static void openSettings() {
    screen = SCR_SETTINGS;
    SimSource::touchThrottle = 0;
    settings_ui::openMain();
    settings_ui::draw(settings);
}

static void repaintScreen();

static void runTouchCal() {
    SimSource::touchThrottle = 0;
    if (touch_cal_ui::run(tft, touch, touchCal, BOOT_BTN_PIN)) {
        saveTouchCal();
        beep(2600, 60, true);
    }
    applyTouchCal();
    repaintScreen();
}

static void openBtScan() {
    screen = SCR_BTSCAN;
    SimSource::touchThrottle = 0;
    scan_ui::open();
    ObdSource::requestScan();                      // the data task scans; the modal shows the list
}

static bool dtcScanOnLink = false;                 // FAULT CODES page: read once the ECU answers
static void openDtc() {
    screen = SCR_DTC;
    SimSource::touchThrottle = 0;
    dtcScanOnLink = true;
    dtc_ui::open();                                // drawn by loop()
}

static void openLink() {
    screen = SCR_LINK;
    SimSource::touchThrottle = 0;
    link_ui::invalidate();                         // drawn by loop() from the live link status
}

// ---- skin dispatch: the gauge screen renders via the selected skin --------------------------
static void skinSetTheme(uint8_t theme) {
    const Theme &t = kThemes[theme];
    switch (settings.skin) {                       // each skin paints its full screen
    case SKIN_DATA_WAVE: data_wave_ui::setTheme(t); break;
    case SKIN_RACE_CODE: race_code_ui::setTheme(t); break;
    default:             gauge_ui::setTheme(t);     break;
    }
}
static void skinRender(const GaugeView &v) {
    switch (settings.skin) {
    case SKIN_DATA_WAVE: data_wave_ui::render(v); break;
    case SKIN_RACE_CODE: race_code_ui::render(v); break;
    default:             gauge_ui::render(v);     break;
    }
}
static int skinLastPushed() {
    switch (settings.skin) {
    case SKIN_DATA_WAVE: return data_wave_ui::lastPushedRegions();
    case SKIN_RACE_CODE: return race_code_ui::lastPushedRegions();
    default:             return gauge_ui::lastPushedRegions();
    }
}

static void closeSettings() {
    screen = SCR_GAUGE;
    skinSetTheme(settings.theme);   // repaint the active skin's background + all regions
}

static void repaintScreen() {                      // after something drew over the whole screen
    switch (screen) {
        case SCR_SETTINGS: settings_ui::draw(settings); break;
        case SCR_TIMER:    backToTimer(); break;
        case SCR_LOG:      timer_ui::drawLog(runLog); break;
        case SCR_LINK:     link_ui::invalidate(); break;
        case SCR_BTSCAN:   scan_ui::invalidate(); break;
        case SCR_DTC:      dtc_ui::invalidate(); break;
        default:           skinSetTheme(settings.theme); break;
    }
}

static bool bootPressed() {                        // BOOT released after a press of >= 50 ms
    static uint32_t downAt = 0;
    bool down = digitalRead(BOOT_BTN_PIN) == LOW;
    if (down && !downAt) downAt = millis() | 1;
    if (!down && downAt) {
        bool ok = millis() - downAt >= 50;
        downAt = 0;
        return ok;
    }
    return false;
}

// ---- touch ------------------------------------------------------------------------------------
// Debounced touch. A held finger on a resistive panel can drop out for a frame (pressure dips
// under TOUCH_Z_MIN): each blip would be a release (a second tap: COLORS used to toggle several
// times per press) or cut a tap short. Here a press
// ends only after TOUCH_RELEASE_MS without a reading, and its position is the average of the
// readings once the pressure has settled (the first TOUCH_SETTLE_MS of a press land off target).
static const uint32_t TOUCH_RELEASE_MS = 60, TOUCH_SETTLE_MS = 20;

static bool readTouch(int &x, int &y) {
    static bool down = false;
    static uint32_t t0 = 0, lastSeen = 0;
    static long ax = 0, ay = 0;
    static int n = 0, px = 0, py = 0;
    uint32_t now = millis();
    if (touch.Pressed()) {
        int rx = touch.X(), ry = touch.Y();
        if (!down) { down = true; t0 = now; n = 0; ax = ay = 0; px = rx; py = ry; }
        lastSeen = now;
        if (now - t0 >= TOUCH_SETTLE_MS) {
            ax += rx; ay += ry; n++;
            px = ax / n; py = ay / n;
        } else if (!n) {
            px = rx; py = ry;                            // until settled: the latest reading
        }
    } else if (down && now - lastSeen > TOUCH_RELEASE_MS) {
        down = false;
    }
    x = px; y = py;
    return down;
}

static GaugeView g_view;                           // last frame's view (taps on the panels read it)

static void handleTouch() {
    static bool down = false, longDone = false;
    static uint32_t downAt = 0;
    static int sx = 0, sy = 0;

    int x, y;
    bool pressed = readTouch(x, y);
    if (pressed && !down) { down = true; longDone = false; downAt = millis(); }
    if (pressed) { sx = x; sy = y; }                     // settled average; taps act on release here

    if (screen == SCR_SETTINGS) {
        if (!pressed && down) {                  // act on release, at the press position
            down = false;
            Settings s = settings;
            switch (settings_ui::tap(sx, sy, s)) {
                case settings_ui::ACT_CHANGED:    click(); applySettings(s, false); break;
                case settings_ui::ACT_RESET_PEAK: click(1800, 40); model.resetPeaks(); break;
                case settings_ui::ACT_CLOSE:      click(); closeSettings(); break;
                case settings_ui::ACT_TIMER:      click(); openTimer(); break;
                case settings_ui::ACT_CODES:      click(); openDtc(); break;
                default: break;
            }
        }
        return;
    }

    if (screen == SCR_TIMER) {
        if (activeSrc == SRC_SIM_TOUCH)                  // SIM TOUCH: the whole left side is the pedal
            SimSource::touchThrottle = (pressed && sx < 215 && sy > 26 && sy < 215)
                                       ? 0.25f + 0.75f * constrain(x, 0, 215) / 215.0f : 0.0f;
        if (!pressed && down) {
            down = false;
            switch (timer_ui::tapTimer(sx, sy, dragTimer)) {
                case timer_ui::ACT_EXIT:
                    click();
                    ObdSource::fastSpeed = false;
                    SimSource::dragMode = false;
                    SimSource::touchThrottle = 0;
                    closeSettings();                     // back to the gauge
                    break;
                case timer_ui::ACT_ABORT:
                case timer_ui::ACT_AGAIN: click(1800, 30); dragTimer.again(); SimSource::restartDrag = true; break;
                case timer_ui::ACT_LOG:   click(); openRunLog(); break;
                default: break;
            }
        }
        return;
    }

    if (screen == SCR_LINK) {
        if (!pressed && down) {
            down = false;
            switch (link_ui::tap(sx, sy)) {
                case link_ui::ACT_BACK: click(); closeSettings(); break;
                case link_ui::ACT_SCAN: click(); openBtScan(); break;
                case link_ui::ACT_CODES: click(); openDtc(); break;
                default: break;
            }
        }
        return;
    }

    if (screen == SCR_DTC) {
        if (!pressed && down) {
            down = false;
            switch (dtc_ui::tap(sx, sy)) {
                case dtc_ui::ACT_BACK:   click(); closeSettings(); break;
                case dtc_ui::ACT_SCAN:   click(); HondaKSource::requestDtc(false); break;
                case dtc_ui::ACT_CLEAR:  click(900, 120); HondaKSource::requestDtc(true); break;
                case dtc_ui::ACT_REDRAW: click(); break;
                default: break;
            }
        }
        return;
    }

    if (screen == SCR_BTSCAN) {
        if (!pressed && down) {
            down = false;
            switch (scan_ui::tap(sx, sy)) {
                case scan_ui::ACT_CLOSE:  click(); openLink(); break;
                case scan_ui::ACT_RESCAN: click(); ObdSource::requestScan(); break;
                case scan_ui::ACT_PAIR:
                    click();
                    if (scan_ui::selectedMac()[0]) ObdSource::selectDevice(scan_ui::selectedMac());
                    openLink();
                    break;
                default: break;
            }
        }
        return;
    }

    if (screen == SCR_LOG) {
        if (!pressed && down) {
            down = false;
            switch (timer_ui::tapLog(sx, sy)) {
                case timer_ui::ACT_BACK:      click(); backToTimer(); break;
                case timer_ui::ACT_NEW_RUN:   click(); dragTimer.again(); SimSource::restartDrag = true; backToTimer(); break;
                case timer_ui::ACT_CLEAR_ASK: click(); timer_ui::drawLog(runLog); break;   // shows CONFIRM / CANCEL
                case timer_ui::ACT_CANCEL:    click(); timer_ui::drawLog(runLog); break;
                case timer_ui::ACT_CLEAR:     click(900, 120); clearRunLog(); break;       // redraws
                default: break;
            }
        }
        return;
    }

    if (activeSrc == SRC_SIM_TOUCH) {
        SimSource::touchThrottle = (pressed && gauge_ui::hitMain(sx, sy))
                                   ? 0.25f + 0.75f * constrain(x, 0, 215) / 215.0f : 0.0f;
    }

    if (pressed && !longDone && millis() - downAt > TOUCH_LONGPRESS_MS &&
        gauge_ui::hitMain(sx, sy) && activeSrc != SRC_SIM_TOUCH) {
        longDone = true;
        model.resetPeaks();
        click(1800, 40);
    }

    if (!pressed && down) {
        down = false;
        // DATA WAVE / RACE CODE have fixed panels and no link pill: only SETUP / the logo react.
        const bool dataWave = settings.skin != SKIN_DEFAULT;
        const bool setupHit = settings.skin == SKIN_RACE_CODE ? race_code_ui::hitSetup(sx, sy)
                                                              : gauge_ui::hitSetup(sx, sy);
        int panel = settings.skin == SKIN_DATA_WAVE ? data_wave_ui::hitRow(sx, sy)
                  : settings.skin == SKIN_RACE_CODE ? race_code_ui::hitTile(sx, sy)
                                                    : gauge_ui::hitPanel(sx, sy, g_view);
        if (!longDone && millis() - downAt < 600 && panel >= 0) {
            Settings s = settings;                       // tap a side panel: next value
            s.panelItem[panel] = gauge_ui::nextPanelItem(panel, g_view,
                                     activeSrc == SRC_OBD ? ObdSource::supportedItems() : 0);
            click();
            applySettings(s, false);
        } else if (!longDone && millis() - downAt < 600 && !dataWave && gauge_ui::hitLink(sx, sy)) {
            click();
            openLink();                                  // HONDA K / OBD BT: the pill opens the link page
        } else if (!longDone && millis() - downAt < 600 &&
                   (setupHit || gauge_ui::hitStatus(sx, sy))) {
            click();
            openSettings();
        }
    }
}

// ---- display ------------------------------------------------------------------------------------
static uint32_t g_pushUs = 0, g_pushPx = 0;   // bench counters

static void pushToTft(int x, int y, int w, int h, const uint16_t *px) {
    uint32_t t = micros();
    tft.pushImage(x, y, w, h, px);
    g_pushUs += micros() - t;
    g_pushPx += (uint32_t)w * h;
}

// `bench` over serial: render a fixed 0 -> RPM_MAX -> 0 rpm sweep as fast as possible and
// report where the time goes. Same workload every run, so tuning changes are comparable.
static void runBench() {
    GaugeSnapshot snap;
    bus::snapshot(snap);
    GaugeView v;
    model.update(snap, millis(), "BENCH", v);
    v.rpmValid = v.speedValid = v.coolValid = v.voltValid = v.iatValid = true;
    v.gear = 3;
    gauge_ui::invalidate();
    gauge_ui::render(v);                               // full draw first, not measured
    const int N = 300;
    uint32_t worst = 0;
    g_pushUs = g_pushPx = 0;
    uint32_t t0 = micros();
    for (int i = 0; i < N; i++) {
        float ph = (float)i / N, tri = ph < 0.5f ? ph * 2 : (1 - ph) * 2;
        v.rpmBar = tri * RPM_MAX;
        v.rpmText = (int)(v.rpmBar / RPM_DISPLAY_STEP) * RPM_DISPLAY_STEP;
        v.peakMarker = 0;
        v.sessionPeak = RPM_MAX;
        v.shift = v.rpmBar >= RPM_SHIFT;
        v.shiftFlash = (i / 4) & 1;
        v.speed = (int)(tri * 180);
        v.coolant = 85 + (i / 30) % 5;
        v.iat = 40 + (i / 40) % 3;
        v.volt = 13.8f + ((i / 25) % 3) * 0.1f;
        uint32_t f0 = micros();
        gauge_ui::render(v);
        uint32_t d = micros() - f0;
        if (d > worst) worst = d;
    }
    uint32_t total = micros() - t0;
    Serial.printf("[bench] %d frames: avg %.2f ms (max %.2f) = %.0f fps possible | push %.2f ms + compose %.2f ms"
                  " per frame | %.1f KB/frame\n", N, total / 1000.0f / N, worst / 1000.0f, 1e6f * N / total,
                  g_pushUs / 1000.0f / N, (total - g_pushUs) / 1000.0f / N, g_pushPx * 2 / 1024.0f / N);
    gauge_ui::invalidate();                            // repaint the real values next frame
}

void setup() {
    Serial.begin(SERIAL_BAUD);
#if EXT_SERIAL_RX_PIN >= 0
    Serial2.begin(EXT_SERIAL_BAUD, SERIAL_8N1, EXT_SERIAL_RX_PIN, -1);   // RX only
    gpio_pullup_en((gpio_num_t)EXT_SERIAL_RX_PIN);   // idle-high when nothing is plugged in (no noise)
#endif
    pinMode(PIN_LED_R, OUTPUT);
    pinMode(PIN_LED_G, OUTPUT);
    pinMode(PIN_LED_B, OUTPUT);
    setLed(false, false, false);
    ledcAttachChannel(PIN_SPEAKER, 2000, 10, 0);    // silent until toneOn()

    loadSettings();
    loadRunLog();

    tft.init();
    tft.invertDisplay(settings.invert);              // saved choice beats the build default
    tft.setRotation(1);
    tft.setSwapBytes(true);                          // canvas holds plain RGB565
#if defined(ST7789_DRIVER)
    Serial.printf("[tft] ST7789 %dx%d @ %d Hz\n", TFT_WIDTH, TFT_HEIGHT, SPI_FREQUENCY);
#else
    Serial.printf("[tft] ILI9341 %dx%d @ %d Hz\n", TFT_WIDTH, TFT_HEIGHT, SPI_FREQUENCY);
#endif
    backlightBegin();
    setBacklight(settings.brightness);
    pinMode(BOOT_BTN_PIN, INPUT_PULLUP);
    touch.begin();
    loadTouchCal();

    // Boot splash with the birdlab.th credit (required by NOTICE); its mini shift
    // bar fills as a progress bar. A tap skips it, but only after kSkipAfterMs.
    splash_ui::draw(pushToTft, kThemes[settings.theme]);
    for (uint32_t t0 = millis(), t; (t = millis() - t0) < splash_ui::kDurationMs;) {
        splash_ui::progress(pushToTft, kThemes[settings.theme], (float)t / splash_ui::kDurationMs);
        if (t > splash_ui::kSkipAfterMs && touch.Pressed()) break;
        delay(16);
    }
    splash_ui::progress(pushToTft, kThemes[settings.theme], 1.0f);
    beep(2600, 25);                                  // short "ready" chirp (if beep is on)
    delay(25);
    toneOff();
    toneOffAt = 0;
    delay(155);
    while (touch.Pressed()) delay(10);               // don't let the skip-tap reach the gauge

    gauge_ui::begin(pushToTft, kThemes[settings.theme]);
    data_wave_ui::begin(pushToTft, kThemes[settings.theme]);
    data_wave_ui::setUnits(settings.units);
    race_code_ui::begin(pushToTft, kThemes[settings.theme]);
    race_code_ui::setUnits(settings.units);
    skinSetTheme(settings.theme);                       // active skin paints the screen last
    model.setShiftRpm(settings.shiftRpm);
    model.setPanels(settings.panels);
    model.setGearHidden(settings.gearMode == GEARMODE_OFF);
    gauge_ui::setPanelItems(settings.panelItem);
    gauge_ui::setUnits(settings.units);
    timer_ui::setUnits(settings.units);
    dragTimer.setMph(settings.units != 0);
    gauge_ui::setAlertsEnabled(settings.alerts);
    gauge_ui::setTempIsOil(settings.source == SRC_HONDA && settings.hondaModel == HM_WAVE110);
    HondaKSource::setPreferWave(settings.hondaModel == HM_WAVE110);
    model.setAlertThresholds(settings.alertCoolant, settings.alertVoltLo / 10.0f, settings.alertIat);
    i18n::set(settings.lang);
    ObdSource::setShownItems(settings.panelItem);
    HondaKSource::setUart(settings.klineUart);
    SimSource::hybrid = settings.panels == PANELS_HYBRID;
    requestedSrc = settings.source;

    xTaskCreatePinnedToCore(dataTask, "data", 8192, nullptr, 2, nullptr, 0);
    printHelp();
    Serial.printf("[gauge] theme %s, source %s, shift %u, free heap %u\n", kThemes[settings.theme].name,
                  sources[settings.source]->name(), settings.shiftRpm, (unsigned)ESP.getFreeHeap());
}

void loop() {
    GaugeView &view = g_view;
    static int shownSrc = -2;
    static uint32_t nextFrame = 0, statAt = 0, frames = 0, pushes = 0;

    uint32_t now = millis();
    if ((int32_t)(now - nextFrame) < 0) { delay(1); return; }
    nextFrame = now + 1000 / UI_FPS;

    pollSerial();

    if (touchCalRequested || bootPressed()) { touchCalRequested = false; runTouchCal(); }
    handleTouch();

    int src = activeSrc;
    if (src != shownSrc) { model.reset(now); shownSrc = src; }

    if (src == SRC_HONDA) {                          // HONDA MODEL on AUTO: follow the ECU ID
        Settings s = settings;
        if (s.followHondaEcu(HondaKSource::detectedModel())) {
            Serial.printf("[gauge] HONDA model AUTO -> %s, shift %u\n", hondaModelName(s.hondaModel), s.shiftRpm);
            applySettings(s, screen == SCR_SETTINGS);
        }
    }

    GaugeSnapshot snap;
    bus::snapshot(snap);
    now = millis();          // read AFTER the snapshot: no stamp in it can be newer than `now`
    model.update(snap, now, src >= 0 ? sources[src]->name() : "", view);

    static LinkStatus link;
    bool hasLink = src >= 0 && sources[src]->linkStatus(link);
    gauge_ui::setLink(hasLink ? &link : nullptr, now);
    if (screen == SCR_LINK && !hasLink) closeSettings();  // source changed over serial

    if (screen == SCR_BTSCAN && !hasLink) closeSettings();   // source changed away from OBD

    if (screen == SCR_DTC && src != SRC_HONDA) closeSettings();   // source changed away from HONDA K

    if (screen == SCR_DTC) {
        const bool live = link.state == LS_LIVE;
        if (live && dtcScanOnLink) { dtcScanOnLink = false; HondaKSource::requestDtc(false); }
        static HondaDtcList codes;
        HondaKSource::dtcList(codes);
        dtc_ui::render(codes, live, settings);
        updateOutputs(nullptr);
    } else if (screen == SCR_LINK) {
        link_ui::render(link, now, settings);
        updateOutputs(nullptr);
    } else if (screen == SCR_BTSCAN) {
        scan_ui::render(now, settings);
        updateOutputs(nullptr);
    } else if (screen == SCR_GAUGE) {
        skinRender(view);
        updateOutputs(&view);
        pushes += skinLastPushed();
    } else if (screen == SCR_TIMER) {
        // Timer sounds play even with BEEP off: they are the feedback this screen is for.
        static const char *const segNames[4] = { "0-100", "100-120", "120-160", "0-200" };
        static const Seg segIds[4] = { SEG_0_100, SEG_100_120, SEG_120_160, SEG_0_200 };
        static bool announced[4];                    // split boxes already printed this run
        auto printSplits = [&]() {
            for (int i = 0; i < 4; i++)
                if (!announced[i] && dragTimer.segDone(segIds[i])) {
                    announced[i] = true;
                    Serial.printf("[timer] %s stamped %.2f s\n", segNames[i], dragTimer.segTime(segIds[i], now));
                }
        };
        switch (dragTimer.update(snap.value[CH_SPEED], snap.stamp[CH_SPEED], now, runLog)) {
            case TE_ARMED: beep(1500, 40, true); Serial.println("[timer] READY"); break;
            case TE_START:
                beep(2200, 50, true);
                memset(announced, 0, sizeof announced);
                Serial.printf("[timer] START at %.1f km/h\n", snap.value[CH_SPEED]);
                break;
            case TE_SPLIT: beep(2800, 70, true); printSplits(); break;
            case TE_FINISH:
            case TE_SAVED: {
                bool best = false;
                for (int s = 0; s < SEG_COUNT; s++) best |= dragTimer.newBest(s);
                printSplits();                       // 200 stamps 0-200 in the same sample
                runLog.add(dragTimer.record());
                saveRunLog();
                beep(best ? 3400 : 2600, best ? 400 : 200, true);
                const RunRecord &r = runLog.runs[0];
                Serial.printf("[timer] run %u saved: top %u km/h in %u.%02u s, 0-100 %s, 0-200 %s%s\n", r.seq,
                              r.maxKmh, r.toMaxCs / 100, r.toMaxCs % 100,
                              r.cs[SEG_0_100] == RUN_NONE ? "--" : String(r.cs[SEG_0_100] / 100.0f, 2).c_str(),
                              r.cs[SEG_0_200] == RUN_NONE ? "--" : String(r.cs[SEG_0_200] / 100.0f, 2).c_str(),
                              best ? "  NEW BEST" : "");
                break;
            }
            case TE_DISCARD: beep(900, 150, true); Serial.printf("[timer] run discarded (top %.0f km/h)\n", dragTimer.maxKmh()); break;
            default: break;
        }
        timer_ui::render(dragTimer, runLog, now, view.speedValid);
        updateOutputs(nullptr);
    } else {
        updateOutputs(nullptr);                      // quiet while in settings
    }

    frames++;
    if (now - statAt > 10000) {
        Serial.printf("[gauge] %s  rpm=%d spd=%d clt=%d v=%.1f iat=%d  ui %.1f fps, %.1f regions/frame, heap %u\n",
                      src >= 0 ? sources[src]->name() : "-", view.rpmText, view.speed, view.coolant,
                      view.volt, view.iat, frames * 1000.0f / (now - statAt), (float)pushes / frames,
                      (unsigned)ESP.getFreeHeap());
        statAt = now; frames = 0; pushes = 0;
    }
}
