/* Pure Lua C-locale fields shared by the module and constant UTC lowering.
 * Local zone lookup, time_t validation and Lua values stay in os.c. */
#ifndef ZIRAN_LUA_DATE_COMPONENTS_H
#define ZIRAN_LUA_DATE_COMPONENTS_H
#include <stddef.h>
#include <stdint.h>
#include "../time/gregorian.h"
#include "integer_format.h"

#define OS_COMPONENT_LIMIT 128
#define OS_COMPONENT_BYTES (6 * OS_COMPONENT_LIMIT)

typedef struct {
  double year;
  int month, day, hour, minute, second, weekday, yearday;
} OsCivil;

static double os_utc_fields(double seconds, OsCivil *t) {
  /* The quotient can round across a day boundary beyond 2^53; the exact
     remainder settles the day. */
  double days = floor(seconds / 86400.0);
  double remainder = seconds - days * 86400.0;
  if (remainder < 0) {
    days -= 1.0;
    remainder += 86400.0;
  } else if (remainder >= 86400.0) {
    days += 1.0;
    remainder -= 86400.0;
  }
  int rest = (int)remainder;
  ziran_civil_from_days(days, &t->year, &t->month, &t->day);
  t->hour = rest / 3600;
  t->minute = rest / 60 % 60;
  t->second = rest % 60;
  return days;
}

static double os_civil_field(const OsCivil *t, int index) {
  switch (index) {
  case 0:
    return t->year;
  case 1:
    return t->month;
  case 2:
    return t->day;
  case 3:
    return t->hour;
  case 4:
    return t->minute;
  case 5:
    return t->second;
  case 6:
    return t->weekday + 1;
  default:
    return t->yearday + 1;
  }
}

static const char *const os_days[7] = {"Sunday",   "Monday", "Tuesday", "Wednesday",
                                       "Thursday", "Friday", "Saturday"};
static const char *const os_months[12] = {
    "January", "February", "March",     "April",   "May",      "June",
    "July",    "August",   "September", "October", "November", "December"};

static size_t os_put(char *out, size_t at, const char *text) {
  while (*text) {
    out[at++] = *text++;
  }
  return at;
}

static size_t os_put3(char *out, size_t at, const char *text) {
  for (int i = 0; i < 3; i++) {
    out[at++] = text[i];
  }
  return at;
}

/* The range of a broken-down day, month or clock field guarantees two
 * digits. Write them directly without going through the wide formatter. */
static size_t os_pair(char *out, size_t at, int part, char pad) {
  out[at++] = part < 10 ? pad : (char)('0' + part / 10);
  out[at++] = (char)('0' + part % 10);
  return at;
}

static size_t os_year(char *out, size_t at, double value) {
  if (value >= 1000 && value < 10000) {
    int year = (int)value;
    at = os_pair(out, at, year / 100, '0');
    return os_pair(out, at, year % 100, '0');
  }
  /* tm_year is an int relative to 1900, so the magnitude fits uint32_t. */
  if (value < 0) {
    out[at++] = '-';
    value = -value;
  }
  return at + format_unsigned((uint32_t)value, out + at);
}

/* Keep simple field projections separate from compound formats, zone
 * queries and week arithmetic. Only the latter need the full dispatcher. */
static size_t os_component(char *out, size_t at, char spec, const OsCivil *t) {
  switch (spec) {
  case 'a':
    return os_put3(out, at, os_days[t->weekday]);
  case 'A':
    return os_put(out, at, os_days[t->weekday]);
  case 'b':
  case 'h':
    return os_put3(out, at, os_months[t->month - 1]);
  case 'B':
    return os_put(out, at, os_months[t->month - 1]);
  case 'Y':
    return os_year(out, at, t->year);
  case 'm':
    return os_pair(out, at, t->month, '0');
  case 'd':
    return os_pair(out, at, t->day, '0');
  case 'H':
    return os_pair(out, at, t->hour, '0');
  case 'M':
    return os_pair(out, at, t->minute, '0');
  case 'S':
    return os_pair(out, at, t->second, '0');
  case 'e':
    return os_pair(out, at, t->day, ' ');
  case '%':
    out[at++] = '%';
    return at;
  default:
    return SIZE_MAX;
  }
}

/* Each directive consumes two bytes and writes at most eleven bytes plus
 * a temporary terminator. Callers reserve six bytes per input byte. */
static size_t os_render_components(char *out, const char *spec, size_t length,
                                   const OsCivil *t) {
  size_t at = 0;
  for (size_t i = 0; i < length; i++) {
    if (spec[i] != '%' || i + 1 == length) {
      out[at++] = spec[i];
    } else {
      at = os_component(out, at, spec[++i], t);
      if (at == SIZE_MAX) {
        return SIZE_MAX;
      }
    }
  }
  return at;
}
#endif
