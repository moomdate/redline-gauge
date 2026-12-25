#include "ui/dtc_ui.h"
#include "ui/canvas.h"
#include "ui/gauge_ui.h"
#include "ui/i18n.h"
#include "ui/theme.h"
#include "fonts/font_ui.h"
#include "fonts/font_small.h"
#include <stdio.h>
#include <string.h>

namespace dtc_ui {

struct Rect { int x, y, w, h; };
static const Rect R_DONE   = { 250, 4, 64, 22 };
static const Rect R_SCAN   = { 180, 4, 64, 22 };
static const Rect R_CLEAR  = { 8, 208, 100, 24 };      // asks first, then becomes the YES button
static const Rect R_CANCEL = { 116, 208, 84, 24 };
static const Rect R_PREV   = { 220, 208, 28, 24 };
static const Rect R_NEXT   = { 284, 208, 28, 24 };
static const int  ROWS = 5, ROW_Y = 55, ROW_H = 29;

#define C_TEXT   0xd9e2e7
#define C_MUTED  0x8796a0
#define C_PANEL  0x10161b
#define C_EDGE   0x34434e
#define C_CRIT   0xff2e2e

static int  s_page = 0;
static bool s_confirm = false;
static char s_key[64];
// what the last render() showed: taps act on that
static uint8_t s_count = 0;
static bool s_busy = false, s_connected = false;

static inline uint16_t C(uint32_t rgb) { return rgb565(rgb); }
static bool inside(const Rect &r, int x, int y) {
    return x >= r.x - 3 && x < r.x + r.w + 3 && y >= r.y - 3 && y < r.y + r.h + 3;
}
static int pages() { return s_count ? (s_count + ROWS - 1) / ROWS : 1; }

void open() { s_page = 0; s_confirm = false; s_key[0] = 0; }
void invalidate() { s_key[0] = 0; }

static void button(Canvas &cv, const Rect &r, const char *label, uint32_t colour, bool on) {
    const uint16_t edge = C(on ? colour : C_EDGE);
    cv.fillRect(r.x, r.y, r.w, r.h, on ? blend565(90, C(colour), C(0x141b21)) : C(C_PANEL));
    cv.fillRect(r.x, r.y, r.w, 1, edge);
    cv.fillRect(r.x, r.y + r.h - 1, r.w, 1, edge);
    cv.fillRect(r.x, r.y, 1, r.h, edge);
    cv.fillRect(r.x + r.w - 1, r.y, 1, r.h, edge);
    const GaugeFont &font = (uint8_t)label[0] < 0x80 ? font_ui : i18n::font(font_ui);   // no "+" in the Thai font
    cv.text(font, r.x + r.w / 2, r.y + r.h / 2 + 6, label, C(on ? C_TEXT : C_MUTED), ALIGN_CENTER);
}

// The line under the title: what is going on, or what to do next.
static const char *message(const HondaDtcList &l, uint32_t &colour, char *buf, size_t n) {
    using i18n::T;
    colour = C_TEXT;
    if (s_busy) return T("Reading the ECU...", "กำลังอ่านจาก ECU...");
    if (!s_connected) { colour = C_CRIT; return T("ECU not connected: turn the ignition on", "ยังไม่ต่อกับ ECU: บิดกุญแจ ON"); }
    if (s_confirm) { colour = C_CRIT; return T("Clear all codes? Ignition on, engine stopped", "ลบโค้ดทั้งหมด: บิดกุญแจ ON และดับเครื่องก่อน"); }
    switch (l.state) {
    case HDTC_NO_REPLY:     colour = C_CRIT; return T("The ECU didn't answer: scan again", "ECU ไม่ตอบ: ลองสแกนใหม่");
    case HDTC_ENGINE_ON:    colour = C_CRIT; return T("Not cleared: stop the engine, ignition on", "ยังไม่ได้ลบ: ดับเครื่อง แล้วบิดกุญแจ ON");
    case HDTC_CLEAR_FAILED: colour = C_CRIT; return T("The ECU didn't clear the codes: try again", "ECU ไม่ยอมลบโค้ด: ลองอีกครั้ง");
    case HDTC_OK:
        if (!l.count) return "";
        if (l.cleared) { colour = C_CRIT; return T("Cleared, but these are still reported", "ลบแล้ว แต่ ECU ยังแจ้งโค้ดเหล่านี้"); }
        snprintf(buf, n, T("Now %u   Past %u", "ตอนนี้ %u   อดีต %u"), l.nowCount(), l.count - l.nowCount());
        return buf;
    default: return "";
    }
}

static void codeRow(Canvas &cv, const HondaDtc &d, int y) {
    const uint32_t colour = d.now ? C_CRIT : C_MUTED;
    cv.blendRect(8, y, 304, ROW_H - 4, C(C_PANEL), 220);
    cv.fillRect(8, y, 3, ROW_H - 4, C(colour));
    char code[8], text[112];
    snprintf(code, sizeof code, "%u-%u", d.main, d.sub);
    cv.text(font_ui, 18, y + 18, code, C(C_TEXT), ALIGN_LEFT, 1);
    const HondaDtcPart *p = hondaDtcPart(d.main);
    if (p) snprintf(text, sizeof text, "%s %s", i18n::T(p->en, p->th), hondaDtcFault(*p, d.sub, i18n::lang));
    else snprintf(text, sizeof text, "%s", i18n::T("No name for this code", "ไม่มีชื่อของโค้ดนี้"));
    cv.text(i18n::font(font_small), 62, y + 16, text, C(p ? C_TEXT : C_MUTED));
    cv.text(i18n::font(font_small), 306, y + 16, d.now ? i18n::T("NOW", "ตอนนี้") : i18n::T("PAST", "อดีต"), C(colour), ALIGN_RIGHT);
}

static void compose(Canvas &cv, const HondaDtcList &l, const Theme &t) {
    for (int i = 0; i < cv.w * cv.h; i++) cv.px[i] = blend565(215, 0, cv.px[i]);   // darkened art
    cv.text(i18n::font(font_ui), 12, 20, i18n::T("FAULT CODES", "โค้ดปัญหา"), C(t.accentBright), ALIGN_LEFT, 2);
    button(cv, R_SCAN, i18n::T("SCAN", "สแกน"), t.accent, s_connected && !s_busy);
    button(cv, R_DONE, i18n::T("DONE", "ปิด"), t.accent, true);
    for (int x = 8; x < 312; x++) cv.blendPixel(x, 30, C(t.accent), (uint8_t)(255 - (x - 8) * 200 / 304));

    char buf[64];
    uint32_t colour;
    const char *msg = message(l, colour, buf, sizeof buf);
    cv.text(i18n::font(font_small), 12, 46, msg, C(colour));

    if (l.state == HDTC_OK && !l.count && !s_busy)
        cv.text(i18n::font(font_ui), 160, 124, l.cleared ? i18n::T("CLEARED, NO CODES LEFT", "ลบแล้ว ไม่เหลือโค้ด")
                                                         : i18n::T("NO FAULT CODES", "ไม่พบโค้ดปัญหา"),
                C(t.good), ALIGN_CENTER, 1);
    for (int r = 0; r < ROWS && s_page * ROWS + r < l.count; r++) codeRow(cv, l.code[s_page * ROWS + r], ROW_Y + r * ROW_H);

    if (s_confirm) {
        button(cv, R_CLEAR, i18n::T("YES, CLEAR", "ยืนยันลบ"), C_CRIT, true);
        button(cv, R_CANCEL, i18n::T("CANCEL", "ยกเลิก"), t.accent, true);
    } else {
        button(cv, R_CLEAR, i18n::T("CLEAR", "ลบโค้ด"), C_CRIT, l.count && s_connected && !s_busy);
    }
    if (pages() > 1) {
        snprintf(buf, sizeof buf, "%d/%d", s_page + 1, pages());
        button(cv, R_PREV, "-", t.accent, s_page > 0);
        cv.text(font_small, (R_PREV.x + R_PREV.w + R_NEXT.x) / 2, 224, buf, C(C_TEXT), ALIGN_CENTER);
        button(cv, R_NEXT, "+", t.accent, s_page + 1 < pages());
    }
}

void render(const HondaDtcList &list, bool connected, const Settings &s) {
    s_count = list.count;
    s_busy = list.state == HDTC_BUSY;
    s_connected = connected;
    if (s_busy || !connected) s_confirm = false;
    if (s_page >= pages()) s_page = pages() - 1;
    uint16_t sum = 0;                                   // the codes themselves
    for (uint8_t i = 0; i < list.count; i++) sum = sum * 31 + list.code[i].main * 5 + list.code[i].sub * 3 + list.code[i].now;
    char key[sizeof s_key];
    snprintf(key, sizeof key, "%u|%u|%u|%u|%d|%d|%d|%u|%u", list.state, list.count, sum, list.cleared,
             connected, s_page, s_confirm, s.theme, s.lang);
    if (!strcmp(key, s_key)) return;
    strcpy(s_key, key);

    const Theme &t = kThemes[s.theme];
    Canvas &cv = gauge_ui::canvas();
    PushFn push = gauge_ui::pushFn();
    for (int y = 0; y < 240; y += 40) {                 // 40-row strips, like the link page
        cv.begin(0, y, 320, 40, t.background);
        compose(cv, list, t);
        push(0, y, 320, 40, cv.px);
    }
}

Action tap(int x, int y) {
    if (inside(R_DONE, x, y)) return ACT_BACK;
    if (s_page > 0 && inside(R_PREV, x, y)) { s_page--; return ACT_REDRAW; }
    if (s_page + 1 < pages() && inside(R_NEXT, x, y)) { s_page++; return ACT_REDRAW; }
    if (s_busy || !s_connected) return ACT_NONE;
    if (inside(R_SCAN, x, y)) { s_confirm = false; return ACT_SCAN; }
    if (s_confirm) {
        if (inside(R_CLEAR, x, y)) { s_confirm = false; return ACT_CLEAR; }
        if (inside(R_CANCEL, x, y)) { s_confirm = false; return ACT_REDRAW; }
    } else if (s_count && inside(R_CLEAR, x, y)) {
        s_confirm = true;
        return ACT_REDRAW;
    }
    return ACT_NONE;
}

}  // namespace dtc_ui
