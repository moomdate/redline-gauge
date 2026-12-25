#pragma once
// FAULT CODES page (HONDA K): the codes stored in the ECU with their names, SCAN again, and
// CLEAR behind a confirmation. Opened from the K-LINE page and from SETUP.
#include <stdint.h>
#include "data/honda_dtc.h"
#include "settings.h"

namespace dtc_ui {

enum Action : uint8_t { ACT_NONE, ACT_REDRAW, ACT_BACK, ACT_SCAN, ACT_CLEAR };

void   open();                                                                // first page, no confirmation
void   invalidate();                                                          // next render() repaints
void   render(const HondaDtcList &list, bool connected, const Settings &s);   // repaints on change only
Action tap(int x, int y);

}
