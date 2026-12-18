# mosaico_calendar

Pure-C, zero-allocation offline calendar math for ESP-Mosaico products:

- Exact Gregorian date helpers (`mosaico_is_leap_year()`,
  `mosaico_days_in_month()`, `mosaico_gregorian_to_jdn()`,
  `mosaico_weekday_of()`, `mosaico_days_between()`).
- 1901–2099 Chinese lunar calendar (`mosaico_lunar_from_gregorian()`) with leap
  months, 24 solar terms, traditional Chinese & solar festivals, short display
  labels (`mosaico_lunar_format_short()`), and stem-branch / zodiac year labels
  (`mosaico_lunar_format_year_gz()`).

## Minimal usage

```c
#include "mosaico_lunar.h"

mosaico_lunar_t lu;
if (mosaico_lunar_from_gregorian(2026, 2, 17, &lu)) {
    char label[24], year_gz[24];
    mosaico_lunar_format_short(&lu, label, sizeof(label));
    mosaico_lunar_format_year_gz(lu.lunar_year, year_gz, sizeof(year_gz));
}
```
