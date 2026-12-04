// ============================================================
//  bb_util.h — Pure C++17 Black Box date-key & validation helpers.
//  Zero Arduino dependencies: host-testable and safe against path traversal.
// ============================================================
#pragma once
#include <stdint.h>
#include <stdio.h>

// Civil date YYYYMMDD from Unix UTC seconds + local timezone offset.
// Uses Howard Hinnant's civil_from_days algorithm (no gmtime/TZ dependency).
inline void bbDayKeyFromUnix(uint32_t unixUtc, int32_t tzOffsetSec, bool timeOk, char out[9]) {
  if (!out) return;
  if (!timeOk) {
    snprintf(out, 9, "00000000");
    return;
  }
  int64_t localSec = (int64_t)unixUtc + (int64_t)tzOffsetSec;
  int64_t days = localSec / 86400;
  if (localSec < 0 && (localSec % 86400) != 0) days--;

  int64_t z = days + 719468;
  int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  uint32_t doe = (uint32_t)(z - era * 146097);
  uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  int64_t y = (int64_t)yoe + era * 400;
  uint32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  uint32_t mp = (5 * doy + 2) / 153;
  uint32_t d = doy - (153 * mp + 2) / 5 + 1;
  uint32_t m = mp < 10 ? mp + 3 : mp - 9;
  if (m <= 2) y += 1;

  if (y < 0) y = 0;
  if (y > 9999) y = 9999;
  snprintf(out, 9, "%04d%02u%02u", (int)y, (unsigned)m, (unsigned)d);
}

inline bool bbValidDayKey(const char* s) {
  if (!s) return false;
  for (int i = 0; i < 8; i++) {
    if (s[i] < '0' || s[i] > '9') return false;
  }
  return s[8] == '\0';
}
