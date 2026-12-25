#pragma once
// Which bike the ECU belongs to, from its ID (table 0x00) - no hardware, unit-tested.
// The first three ID bytes name the ECU, the last two its market / revision, so a new revision
// of a listed ECU still matches. Read from other gauges' firmware, not yet checked on real bikes.
// An ID that isn't listed keeps the model chosen on the HONDA MODEL page.
#include "settings.h"

struct HondaEcu { uint32_t code; HondaModel model; };
static const HondaEcu HONDA_ECUS[] = {
    // Wave 110i / 125i
    { 0x0100B2, HM_WAVE110 }, { 0x0100CE, HM_WAVE110 }, { 0x0100E8, HM_WAVE110 }, { 0x0100FB, HM_WAVE110 },
    { 0x01010C, HM_WAVE110 }, { 0x01010E, HM_WAVE110 }, { 0x01015F, HM_WAVE110 }, { 0x010161, HM_WAVE110 },
    { 0x010188, HM_WAVE110 }, { 0x0101B3, HM_WAVE110 }, { 0x010258, HM_WAVE110 }, { 0x0102AD, HM_WAVE110 },
    { 0x0102B9, HM_WAVE110 }, { 0x0102E4, HM_WAVE110 }, { 0x010314, HM_WAVE110 }, { 0x01033E, HM_WAVE110 },
    { 0x01033F, HM_WAVE110 }, { 0x01034C, HM_WAVE110 }, { 0x01034F, HM_WAVE110 }, { 0x01040F, HM_WAVE110 },
    { 0x01047B, HM_WAVE110 }, { 0x010555, HM_WAVE110 }, { 0x010627, HM_WAVE110 }, { 0x010628, HM_WAVE110 },
    { 0x01062C, HM_WAVE110 },
    // Giorno+ 125
    { 0x01052A, HM_GIORNO }, { 0x0106A7, HM_GIORNO },
    // Lead 125 (same profile as Giorno+)
    { 0x010396, HM_GIORNO }, { 0x010478, HM_GIORNO }, { 0x010595, HM_GIORNO }, { 0x010690, HM_GIORNO },
    // PCX 150 / 160
    { 0x010199, HM_PCX }, { 0x010218, HM_PCX }, { 0x010299, HM_PCX }, { 0x0103CF, HM_PCX },
    { 0x0103D0, HM_PCX }, { 0x010504, HM_PCX }, { 0x010505, HM_PCX }, { 0x010590, HM_PCX },
    { 0x0105B3, HM_PCX }, { 0x0105B4, HM_PCX }, { 0x0903CF, HM_PCX },
};

// HM_COUNT = not listed.
inline HondaModel hondaModelForId(const uint8_t id[5]) {
    const uint32_t code = (uint32_t)id[0] << 16 | (uint32_t)id[1] << 8 | id[2];
    for (const HondaEcu &e : HONDA_ECUS)
        if (e.code == code) return e.model;
    return HM_COUNT;
}
