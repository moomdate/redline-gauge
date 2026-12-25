// The real UI code in a browser (WebAssembly): same screens and the same taps as src/main.cpp.
// Only the hardware is replaced: a pretend Honda ECU, Bluetooth adapter and touch panel.
//   tools/web_preview/run.sh  ->  tools/web_preview/out/redline.html
#include <emscripten.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "config.h"
#include "settings.h"
#include "data/gauge_bus.h"
#include "data/honda_dtc.h"
#include "data/honda_models.h"
#include "data/link_status.h"
#include "data/obd_source.h"
#include "data/sim_source.h"
#include "ui/canvas.h"
#include "ui/drag_timer.h"
#include "ui/dtc_ui.h"
#include "ui/gauge_model.h"
#include "ui/gauge_ui.h"
#include "ui/i18n.h"
#include "ui/link_ui.h"
#include "ui/scan_ui.h"
#include "ui/settings_ui.h"
#include "ui/splash_ui.h"
#include "ui/theme.h"
#include "ui/timer_ui.h"
#include "ui/v2/data_wave_ui.h"
#include "ui/v2/race_code_ui.h"

extern uint32_t g_host_ms;
static uint16_t fb[320 * 240];
static void push(int x, int y, int w, int h, const uint16_t *px) {
    for (int r = 0; r < h; r++) memcpy(&fb[(y + r) * 320 + x], px + r * w, w * 2);
}
static uint32_t now() { return g_host_ms; }

// ---- pretend Bluetooth adapter ------------------------------------------------------------------
static uint32_t s_btScanAt = 0;
void ObdSource::requestScan() { s_btScanAt = now(); }
int  ObdSource::scanState() { return !s_btScanAt ? 0 : now() - s_btScanAt < 2500 ? 1 : 2; }
int  ObdSource::scanResults(BtDevice *out, int max) {
    static const struct { const char *mac, *name; int rssi; bool obd; } dev[] = {
        { "00:1D:A5:00:00:01", "OBDII", -52, true }, { "00:1D:A5:00:00:02", "V-LINK", -67, true },
        { "00:1D:A5:00:00:03", "Headset", -78, false },
    };
    int n = 0;
    for (; n < 3 && n < max; n++) {
        out[n] = BtDevice();
        snprintf(out[n].mac, sizeof out[n].mac, "%s", dev[n].mac);
        snprintf(out[n].name, sizeof out[n].name, "%s", dev[n].name);
        out[n].rssi = dev[n].rssi;
        out[n].isObd = dev[n].obd;
    }
    return n;
}

// ---- pretend Honda ECU, set from the page ---------------------------------------------------------
static const uint8_t kIds[5][5] = {                  // Wave, Giorno+, Lead, PCX, not in the list
    { 0x01, 0x01, 0x88, 0x0D, 0x01 }, { 0x01, 0x05, 0x2A, 0x0D, 0x01 }, { 0x01, 0x04, 0x78, 0x0D, 0x01 },
    { 0x01, 0x03, 0xD0, 0x0D, 0x01 }, { 0x01, 0x03, 0xF9, 0x0D, 0x01 } };
static struct {
    int      bike = 0;
    bool     key = true, engine = true, stuckFault = false;
    float    throttle = 0, rpm = 0, speed = 0, temp = 34;
    uint32_t linkAt = 0, lastMs = 0, liveSince = 0;  // linkAt: when the current connect attempt began
    uint16_t connects = 0, drops = 0;
    HondaDtcList stored, shown;
    uint8_t  req = 0;                                // 1 = read, 2 = clear
    uint32_t reqAt = 0;
} ecu;

static bool ecuLive() { return ecu.key && now() - ecu.linkAt > 1500; }
static uint8_t ecuModel() { return ecuLive() ? hondaModelForId(kIds[ecu.bike]) : (uint8_t)HM_COUNT; }
static void ecuConnect() {
    if (ecu.liveSince) ecu.drops++;
    ecu.liveSince = 0; ecu.linkAt = now(); ecu.req = 0; ecu.shown = HondaDtcList();
    bus::clear();
}

static void ecuPoll() {
    const float dt = fminf((now() - ecu.lastMs) / 1000.0f, 0.1f);
    ecu.lastMs = now();
    const bool run = ecu.key && ecu.engine;
    const float target = run ? 1500 + ecu.throttle * 7800 : 0;
    ecu.rpm += (target - ecu.rpm) * (1 - expf(-dt / 0.35f));
    if (!run && ecu.rpm < 30) ecu.rpm = 0;
    const float v = run && ecu.throttle > 0.04f ? ecu.throttle * 115 : 0;
    ecu.speed += (v - ecu.speed) * (1 - expf(-dt / 3.0f));
    if (v == 0 && ecu.speed < 0.6f) ecu.speed = 0;
    ecu.temp += ((run ? 88 + ecu.throttle * 8 : 34) - ecu.temp) * (1 - expf(-dt / 12.0f));
    if (!ecuLive()) {
        bus::setLink(ecu.key ? Link::Connecting : Link::Error, ecu.key ? "K-LINE INIT" : "NO ECU");
        ecu.req = 0;
        return;
    }
    if (!ecu.liveSince) { ecu.liveSince = now(); ecu.connects++; }
    bus::setLink(Link::Live, "");
    bus::publish(CH_RPM, ecu.rpm);
    bus::publish(CH_THROTTLE, ecu.throttle * 100);
    bus::publish(CH_COOLANT, ecu.temp);
    bus::publish(CH_IAT, 36);
    bus::publish(CH_VOLTAGE, run ? 14.2f : 12.4f);
    if (ecu.bike != 0) bus::publish(CH_SPEED, ecu.speed);          // a Wave's ECU has no speed
    if (ecu.rpm > 500) {
        const float o2 = 0.45f + 0.3f * sinf(now() / 400.0f);
        bus::publish(CH_O2_MV, o2 * 1000);
        bus::publish(CH_AFR, 14.7f - (o2 - 0.45f) * 2.2f);
    }
    if (ecu.req && now() - ecu.reqAt > 1400) {                     // what HondaKSource::runDtc() does
        const bool clear = ecu.req == 2;
        ecu.req = 0;
        if (clear && ecu.rpm >= 100) { ecu.shown.state = HDTC_ENGINE_ON; return; }
        if (clear) {
            HondaDtcList left;
            if (ecu.stuckFault)
                for (uint8_t i = 0; i < ecu.stored.count; i++)
                    if (ecu.stored.code[i].now) left.add(ecu.stored.code[i].main, ecu.stored.code[i].sub, true);
            ecu.stored = left;
        }
        ecu.shown = ecu.stored;
        ecu.shown.state = HDTC_OK;
        ecu.shown.cleared = clear;
    }
}
static void requestDtc(bool clear) { if (!ecu.req) { ecu.req = clear ? 2 : 1; ecu.reqAt = now(); } }

// ---- the app: screens and taps as in src/main.cpp -------------------------------------------------
enum Screen { SCR_SPLASH, SCR_GAUGE, SCR_SETTINGS, SCR_TIMER, SCR_LOG, SCR_LINK, SCR_BTSCAN, SCR_DTC };
static Screen screen = SCR_SPLASH;
static Settings settings;
static GaugeModel model;
static GaugeView view;
static DragTimer dragTimer;
static RunLog runLog;
static SimSource sim(false), simTouch(true);
static bool dtcScanOnLink = false;
static uint32_t bootAt = 0, obdAt = 0;

static void skinSetTheme() {
    const Theme &t = kThemes[settings.theme];
    if (settings.skin == SKIN_DATA_WAVE) data_wave_ui::setTheme(t);
    else if (settings.skin == SKIN_RACE_CODE) race_code_ui::setTheme(t);
    else gauge_ui::setTheme(t);
}
static void showGauge() { screen = SCR_GAUGE; skinSetTheme(); }
static void startSource() {
    bus::clear();
    model.reset(now());
    if (settings.source == SRC_HONDA) ecuConnect();
    else if (settings.source == SRC_SIM_TOUCH) simTouch.begin();
    else if (settings.source != SRC_SERIAL) { sim.begin(); obdAt = now(); }
}
static void applySettings(const Settings &next) {
    const Settings prev = settings;
    settings = next;
    model.setShiftRpm(next.shiftRpm);
    model.setPanels(next.panels);
    model.setGearHidden(next.gearMode == GEARMODE_OFF);
    gauge_ui::setPanelItems(next.panelItem);
    gauge_ui::setUnits(next.units);
    data_wave_ui::setUnits(next.units);
    race_code_ui::setUnits(next.units);
    timer_ui::setUnits(next.units);
    dragTimer.setMph(next.units != 0);
    gauge_ui::setAlertsEnabled(next.alerts);
    gauge_ui::setTempIsOil(next.source == SRC_HONDA && next.hondaModel == HM_WAVE110);
    model.setAlertThresholds(next.alertCoolant, next.alertVoltLo / 10.0f, next.alertIat);
    i18n::set(next.lang);
    if (next.lang != prev.lang) gauge_ui::invalidate();
    SimSource::hybrid = next.panels == PANELS_HYBRID;
    if (next.source != prev.source) startSource();
    if (screen == SCR_GAUGE && (next.skin != prev.skin || next.theme != prev.theme)) skinSetTheme();
}

static bool linkStatus(LinkStatus &k) {
    k = LinkStatus();
    auto row = [&](const char *key, const char *v, bool bad = false) {
        LinkRow &r = k.rows[k.rowCount++];
        snprintf(r.key, sizeof r.key, "%s", key);
        snprintf(r.value, sizeof r.value, "%s", v);
        r.bad = bad;
    };
    char v[14];
    if (settings.source == SRC_HONDA) {
        snprintf(k.title, sizeof k.title, "K-LINE");
        snprintf(k.subtitle, sizeof k.subtitle, "HONDA ECU LINK");
        k.connects = ecu.connects; k.drops = ecu.drops;
        row("K-LINE IDLE", "OK");
        if (ecuLive()) {
            k.state = LS_LIVE; k.liveSince = ecu.liveSince; k.lastReply = now(); k.rate = 18;
            const uint8_t m = ecuModel(), *id = kIds[ecu.bike];
            if (m < HM_COUNT) row("MODEL", hondaModelName(m));
            else { snprintf(v, sizeof v, "%02X%02X%02X%02X%02X", id[0], id[1], id[2], id[3], id[4]); row("ECU ID", v); }
            const float o2 = 0.45f + 0.3f * sinf((now() / 500 * 500) / 400.0f);
            snprintf(v, sizeof v, "%.2f V", o2); row("O2 SENSOR", ecu.rpm > 500 ? v : "--");
            snprintf(v, sizeof v, "%.1f", 14.7f - (o2 - 0.45f) * 2.2f); row("AFR (EST.)", ecu.rpm > 500 ? v : "--");
        } else {
            k.state = ecu.key ? LS_CONNECTING : LS_RETRY;
            snprintf(k.step, sizeof k.step, "WAKE-UP");
            snprintf(k.reason, sizeof k.reason, "NO ECU");
            snprintf(k.hint, sizeof k.hint, "Wiring OK, ECU silent: ignition ON?");
            k.retryAt = (now() / 2500 + 1) * 2500;
            row("ECHO", "YES"); row("O2 SENSOR", "--"); row("AFR (EST.)", "--");
        }
        return true;
    }
    if (settings.source == SRC_OBD) {
        snprintf(k.title, sizeof k.title, "OBD BT");
        snprintf(k.subtitle, sizeof k.subtitle, "BLUETOOTH ELM327");
        const bool live = now() - obdAt > 2500;
        k.state = live ? LS_LIVE : LS_CONNECTING;
        k.liveSince = obdAt + 2500; k.lastReply = live ? now() : 0; k.rate = live ? 22 : 0; k.connects = live;
        snprintf(k.step, sizeof k.step, "BT PAIRING");
        row("ADAPTER", "OBDII");
        return true;
    }
    return false;
}

static void openTimer() {
    screen = SCR_TIMER;
    dragTimer.again();
    SimSource::dragMode = SimSource::restartDrag = true;
    gauge_ui::setTheme(kThemes[settings.theme]);
    timer_ui::invalidate();
}
static void backToTimer() { screen = SCR_TIMER; gauge_ui::setTheme(kThemes[settings.theme]); timer_ui::invalidate(); }
static void openLog()     { screen = SCR_LOG; timer_ui::drawLog(runLog); }
static void openLink()    { screen = SCR_LINK; link_ui::invalidate(); }
static void openDtc()     { screen = SCR_DTC; dtcScanOnLink = true; dtc_ui::open(); }
static void openSettings() { screen = SCR_SETTINGS; settings_ui::openMain(); settings_ui::draw(settings); }

static void tap(int x, int y, uint32_t held) {
    Settings s = settings;
    switch (screen) {
    case SCR_SETTINGS:
        switch (settings_ui::tap(x, y, s)) {
            case settings_ui::ACT_CHANGED:    applySettings(s); break;
            case settings_ui::ACT_RESET_PEAK: model.resetPeaks(); break;
            case settings_ui::ACT_CLOSE:      showGauge(); break;
            case settings_ui::ACT_CODES:      openDtc(); break;
            case settings_ui::ACT_TIMER:      openTimer(); break;
            default: break;
        }
        return;
    case SCR_TIMER:
        switch (timer_ui::tapTimer(x, y, dragTimer)) {
            case timer_ui::ACT_EXIT:  SimSource::dragMode = false; SimSource::touchThrottle = 0; showGauge(); break;
            case timer_ui::ACT_ABORT:
            case timer_ui::ACT_AGAIN: dragTimer.again(); SimSource::restartDrag = true; break;
            case timer_ui::ACT_LOG:   openLog(); break;
            default: break;
        }
        return;
    case SCR_LOG:
        switch (timer_ui::tapLog(x, y)) {
            case timer_ui::ACT_BACK:      backToTimer(); break;
            case timer_ui::ACT_NEW_RUN:   dragTimer.again(); SimSource::restartDrag = true; backToTimer(); break;
            case timer_ui::ACT_CLEAR_ASK:
            case timer_ui::ACT_CANCEL:    timer_ui::drawLog(runLog); break;
            case timer_ui::ACT_CLEAR:     runLog.clear(); timer_ui::drawLog(runLog); break;
            default: break;
        }
        return;
    case SCR_LINK:
        switch (link_ui::tap(x, y)) {
            case link_ui::ACT_BACK:  showGauge(); break;
            case link_ui::ACT_SCAN:  screen = SCR_BTSCAN; scan_ui::open(); ObdSource::requestScan(); break;
            case link_ui::ACT_CODES: openDtc(); break;
            default: break;
        }
        return;
    case SCR_DTC:
        switch (dtc_ui::tap(x, y)) {
            case dtc_ui::ACT_BACK:  showGauge(); break;
            case dtc_ui::ACT_SCAN:  requestDtc(false); break;
            case dtc_ui::ACT_CLEAR: requestDtc(true); break;
            default: break;
        }
        return;
    case SCR_BTSCAN:
        switch (scan_ui::tap(x, y)) {
            case scan_ui::ACT_CLOSE:  openLink(); break;
            case scan_ui::ACT_RESCAN: ObdSource::requestScan(); break;
            case scan_ui::ACT_PAIR:   obdAt = now(); openLink(); break;
            default: break;
        }
        return;
    case SCR_GAUGE: {
        if (held >= 600) return;
        const int panel = s.skin == SKIN_DATA_WAVE ? data_wave_ui::hitRow(x, y)
                        : s.skin == SKIN_RACE_CODE ? race_code_ui::hitTile(x, y) : gauge_ui::hitPanel(x, y, view);
        const bool setup = s.skin == SKIN_RACE_CODE ? race_code_ui::hitSetup(x, y) : gauge_ui::hitSetup(x, y);
        if (panel >= 0) { s.panelItem[panel] = gauge_ui::nextPanelItem(panel, view, 0); applySettings(s); }
        else if (s.skin == SKIN_DEFAULT && gauge_ui::hitLink(x, y)) openLink();
        else if (setup || gauge_ui::hitStatus(x, y)) openSettings();
        return;
    }
    default: return;
    }
}

static void touch(int x, int y, bool pressed) {
    static bool down = false, longDone = false;
    static uint32_t downAt = 0;
    static int sx = 0, sy = 0;
    if (pressed && !down) { down = true; longDone = false; downAt = now(); }
    if (pressed) { sx = x; sy = y; }
    if (settings.source == SRC_SIM_TOUCH) {
        const bool pedal = pressed && (screen == SCR_TIMER ? sx < 215 && sy > 26 && sy < 215
                                                           : screen == SCR_GAUGE && gauge_ui::hitMain(sx, sy));
        SimSource::touchThrottle = pedal ? 0.25f + 0.75f * fminf(sx, 215) / 215.0f : 0.0f;
    }
    if (pressed && !longDone && screen == SCR_GAUGE && now() - downAt > 800 && gauge_ui::hitMain(sx, sy)) {
        longDone = true;                             // hold the rpm: reset the peaks
        model.resetPeaks();
    }
    if (!pressed && down) { down = false; if (!longDone) tap(sx, sy, now() - downAt); }
}

extern "C" {
EMSCRIPTEN_KEEPALIVE uint16_t *app_fb() { return fb; }

EMSCRIPTEN_KEEPALIVE void app_boot(uint32_t ms) {
    g_host_ms = ms;
    Settings s;
    s.source = SRC_HONDA;
    s.lang = 1;
    s.setHondaModel(HM_WAVE110);
    gauge_ui::begin(push, kThemes[s.theme]);
    data_wave_ui::begin(push, kThemes[s.theme]);
    race_code_ui::begin(push, kThemes[s.theme]);
    ecu.stored.add(7, 1, true); ecu.stored.add(21, 1, true); ecu.stored.add(54, 2, false);
    applySettings(s);
    screen = SCR_SPLASH;
    bootAt = ms;
    splash_ui::draw(push, kThemes[s.theme]);
}

EMSCRIPTEN_KEEPALIVE void app_tick(uint32_t ms, int x, int y, int pressed) {
    g_host_ms = ms;
    if (screen == SCR_SPLASH) {
        const float p = (float)(ms - bootAt) / splash_ui::kDurationMs;
        splash_ui::progress(push, kThemes[settings.theme], p > 1 ? 1 : p);
        if (p >= 1) { startSource(); showGauge(); }
        return;
    }
    if (settings.source == SRC_HONDA) ecuPoll();
    else if (settings.source == SRC_SIM_TOUCH) simTouch.poll();
    else if (settings.source == SRC_SERIAL) bus::setLink(Link::Idle, "");
    else if (settings.source == SRC_OBD && ms - obdAt < 2500) bus::setLink(Link::Connecting, "BT PAIRING");
    else { sim.poll(); bus::setLink(settings.source == SRC_OBD ? Link::Live : Link::Simulated, ""); }

    touch(x, y, pressed);

    if (settings.source == SRC_HONDA) {
        Settings s = settings;
        if (s.followHondaEcu(ecuModel())) { applySettings(s); if (screen == SCR_SETTINGS) settings_ui::draw(settings); }
    }
    GaugeSnapshot snap;
    bus::snapshot(snap);
    static const char *const names[SRC_COUNT] = { "SIM AUTO", "SIM TOUCH", "SERIAL", "OBD BT", "CUSTOM", "HONDA K" };
    model.update(snap, ms, names[settings.source], view);
    static LinkStatus link;
    const bool hasLink = linkStatus(link);
    gauge_ui::setLink(hasLink ? &link : nullptr, ms);
    switch (screen) {
    case SCR_DTC: {
        const bool live = link.state == LS_LIVE;
        if (live && dtcScanOnLink) { dtcScanOnLink = false; requestDtc(false); }
        HondaDtcList l = ecu.shown;
        if (ecu.req) l.state = HDTC_BUSY;
        dtc_ui::render(l, live, settings);
        break;
    }
    case SCR_LINK:   link_ui::render(link, ms, settings); break;
    case SCR_BTSCAN: scan_ui::render(ms, settings); break;
    case SCR_GAUGE:
        if (settings.skin == SKIN_DATA_WAVE) data_wave_ui::render(view);
        else if (settings.skin == SKIN_RACE_CODE) race_code_ui::render(view);
        else gauge_ui::render(view);
        break;
    case SCR_TIMER: {
        const TimerEvent e = dragTimer.update(snap.value[CH_SPEED], snap.stamp[CH_SPEED], ms, runLog);
        if (e == TE_FINISH || e == TE_SAVED) runLog.add(dragTimer.record());
        timer_ui::render(dragTimer, runLog, ms, view.speedValid);
        break;
    }
    default: break;
    }
}

// the controls next to the screen
EMSCRIPTEN_KEEPALIVE void ecu_bike(int b)        { ecu.bike = b; ecuConnect(); }
EMSCRIPTEN_KEEPALIVE void ecu_key(int on)        { ecu.key = on; ecuConnect(); }
EMSCRIPTEN_KEEPALIVE void ecu_engine(int on)     { ecu.engine = on; }
EMSCRIPTEN_KEEPALIVE void ecu_throttle(float t)  { ecu.throttle = t; }
EMSCRIPTEN_KEEPALIVE void ecu_stuck(int on)      { ecu.stuckFault = on; }
EMSCRIPTEN_KEEPALIVE void ecu_fault(int main, int sub, int present) { ecu.stored.add(main, sub, present); }
EMSCRIPTEN_KEEPALIVE int  app_source()           { return settings.source; }
}
