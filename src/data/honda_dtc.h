#pragma once
// Honda fault codes (DTC) over K-line: frames, decoding and the names shown - no hardware, unit-tested.
//   read now / past   72 05 74 <page> / 72 05 73 <page>, page 1..11
//                     -> 02 <len> <74|73> <page> <status> (main, sub)... <cs>, main 00 = empty slot
//   clear             72 05 60 03 -> 02 <len> 60 00 ... = done
// Every code the ECU reports is listed, also one without a name here. Names merged from two
// published tables, not checked against a Honda service manual.
#include "data/honda_kline.h"

static const uint8_t HK_DTC_NOW = 0x74, HK_DTC_PAST = 0x73, HK_DTC_CLEAR = 0x60, HK_DTC_CLEAR_ARG = 0x03;
static const uint8_t HK_DTC_PAGES = 11;

struct HondaDtc { uint8_t main, sub; bool now; };   // now = present, else stored from before

enum HondaDtcState : uint8_t {
    HDTC_NONE,           // not read yet
    HDTC_BUSY,
    HDTC_OK,
    HDTC_NO_REPLY,
    HDTC_ENGINE_ON,      // clear refused: the engine is running
    HDTC_CLEAR_FAILED,
};

struct HondaDtcList {
    static const uint8_t kMax = 66;                  // 11 pages x 3 codes, now + past
    HondaDtc      code[kMax];
    uint8_t       count = 0;
    HondaDtcState state = HDTC_NONE;
    bool          cleared = false;                   // read again right after a clear

    void add(uint8_t main, uint8_t sub, bool now) {  // a past code that is also present stays "now"
        for (uint8_t i = 0; i < count; i++)
            if (code[i].main == main && code[i].sub == sub) return;
        if (count < kMax) code[count++] = { main, sub, now };
    }
    uint8_t nowCount() const {
        uint8_t n = 0;
        for (uint8_t i = 0; i < count; i++) n += code[i].now;
        return n;
    }
};

inline void hkRequest(uint8_t service, uint8_t arg, uint8_t out[5]) {
    out[0] = 0x72; out[1] = 0x05; out[2] = service; out[3] = arg;
    out[4] = hkChecksum(out, 4);
}

// Adds the codes of one page. False = not the reply to that page.
inline bool hkDecodeDtcPage(const uint8_t *f, size_t n, uint8_t service, uint8_t page, HondaDtcList &list) {
    if (!hkFrameOk(f, n) || n < 5 || f[0] != 0x02 || f[2] != service || f[3] != page) return false;
    for (size_t i = 5; i + 2 < n; i += 2)
        if (f[i] != 0x00 && f[i] != 0xFF) list.add(f[i], f[i + 1], service == HK_DTC_NOW);
    return true;
}

inline bool hkClearOk(const uint8_t *f, size_t n) {
    return hkFrameOk(f, n) && n >= 5 && f[0] == 0x02 && f[2] == HK_DTC_CLEAR && f[3] == 0x00;
}

// ---- names: the part (main code) + what is wrong with it (sub code) ----
enum HondaFault : uint8_t { HF_NONE, HF_LOW, HF_HIGH, HF_SIGNAL, HF_BAD };
struct HondaDtcPart { uint8_t main; HondaFault sub[3]; const char *en, *th; };   // sub[k] = sub code k+1
static const HondaDtcPart HONDA_DTC_PARTS[] = {
    {  1, { HF_LOW, HF_HIGH },         "MAP sensor",         "เซ็นเซอร์แรงดันไอดี MAP" },
    {  2, { HF_BAD },                  "MAP sensor",         "เซ็นเซอร์แรงดันไอดี MAP" },
    {  7, { HF_LOW, HF_HIGH },         "Engine temp sensor", "เซ็นเซอร์ความร้อนเครื่อง" },
    {  8, { HF_LOW, HF_HIGH },         "Throttle sensor",    "เซ็นเซอร์ลิ้นเร่ง TPS" },
    {  9, { HF_LOW, HF_HIGH },         "Intake air sensor",  "เซ็นเซอร์อุณหภูมิไอดี IAT" },
    { 11, { HF_SIGNAL },               "Speed sensor",       "เซ็นเซอร์ความเร็วรถ" },
    { 12, { HF_BAD },                  "Injector 1",         "หัวฉีด 1" },
    { 13, { HF_BAD },                  "Injector 2",         "หัวฉีด 2" },
    { 14, { HF_BAD },                  "Injector 3",         "หัวฉีด 3" },
    { 15, { HF_BAD },                  "Injector 4",         "หัวฉีด 4" },
    { 16, { HF_BAD },                  "2nd injector 1",     "หัวฉีดชุดสอง 1" },
    { 17, { HF_BAD },                  "2nd injector 2",     "หัวฉีดชุดสอง 2" },
    { 18, { HF_SIGNAL },               "Cam sensor",         "เซ็นเซอร์เพลาลูกเบี้ยว" },
    { 19, { HF_SIGNAL },               "Crank sensor",       "เซ็นเซอร์ข้อเหวี่ยง" },
    { 21, { HF_LOW, HF_HIGH },         "O2 sensor",          "เซ็นเซอร์ O2" },
    { 22, { HF_BAD },                  "O2 sensor 2",        "เซ็นเซอร์ O2 ตัวที่ 2" },
    { 23, { HF_BAD },                  "O2 sensor heater",   "ฮีตเตอร์เซ็นเซอร์ O2" },
    { 24, { HF_BAD },                  "O2 sensor 4",        "เซ็นเซอร์ O2 ตัวที่ 4" },
    { 25, { HF_NONE, HF_BAD, HF_BAD }, "Knock sensor",       "เซ็นเซอร์น็อก" },
    { 29, { HF_BAD },                  "Idle air valve",     "วาล์วเดินเบา IACV" },
    { 33, { HF_BAD, HF_BAD },          "ECU memory",         "หน่วยความจำกล่อง ECU" },
    { 34, { HF_LOW, HF_HIGH },         "Exhaust valve pos.", "ตำแหน่งวาล์วไอเสีย" },
    { 35, { HF_BAD },                  "Exhaust valve",      "วาล์วไอเสีย EGCA" },
    { 36, { HF_BAD },                  "A/F sensor",         "เซ็นเซอร์ A/F" },
    { 38, { HF_BAD },                  "A/F sensor heater",  "ฮีตเตอร์เซ็นเซอร์ A/F" },
    { 46, { HF_BAD },                  "2nd injector 1",     "หัวฉีดชุดสอง 1" },
    { 47, { HF_BAD },                  "2nd injector 2",     "หัวฉีดชุดสอง 2" },
    { 48, { HF_BAD },                  "2nd injector 3",     "หัวฉีดชุดสอง 3" },
    { 49, { HF_BAD },                  "2nd injector 4",     "หัวฉีดชุดสอง 4" },
    { 51, { HF_BAD },                  "Steering damper",    "กันสะบัดไฟฟ้า HESD" },
    { 52, { HF_BAD },                  "Crank sensor",       "เซ็นเซอร์ข้อเหวี่ยง" },
    { 54, { HF_LOW, HF_HIGH },         "Bank angle sensor",  "เซ็นเซอร์รถล้ม" },
    { 56, { HF_BAD },                  "Knock sensor IC",    "วงจรเซ็นเซอร์น็อก" },
    { 82, { HF_BAD },                  "Fast idle solenoid", "โซลินอยด์เดินเบา" },
    { 86, { HF_BAD },                  "ECU communication",  "การสื่อสารของ ECU" },
    { 88, { HF_BAD },                  "EVAP purge valve",   "วาล์วไอน้ำมัน EVAP" },
    { 91, { HF_BAD },                  "Ignition coil",      "คอยล์จุดระเบิด" },
};

inline const HondaDtcPart *hondaDtcPart(uint8_t main) {
    for (const HondaDtcPart &p : HONDA_DTC_PARTS)
        if (p.main == main) return &p;
    return nullptr;                                   // no name for this code
}
// An unlisted sub code still names the part, with a plain "fault".
inline const char *hondaDtcFault(const HondaDtcPart &p, uint8_t sub, bool th) {
    switch (sub >= 1 && sub <= 3 ? p.sub[sub - 1] : HF_NONE) {
        case HF_LOW:    return th ? "ไฟต่ำ" : "voltage low";
        case HF_HIGH:   return th ? "ไฟสูง" : "voltage high";
        case HF_SIGNAL: return th ? "ไม่มีสัญญาณ" : "no signal";
        default:        return th ? "ผิดปกติ" : "fault";
    }
}
