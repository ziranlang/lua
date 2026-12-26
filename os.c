/* The Lua os library as a ziran/lua standard library family. Calendar
 * arithmetic, formatting and daylight-saving resolution are portable over
 * the ziran/time calendar core; the zone's facts at an instant (fields,
 * daylight flag, offset and abbreviation), the environment, commands, exit,
 * file names and the locale come from the explicit host natives of
 * ziran/host. A runtime without them (a guest) gets only clock, date,
 * difftime and time, reading local time through the engine's local-time
 * builtin, whose daylight flag and zone are unknown. */
#include <stdint.h>
#include <time.h>
#include <zx.h>
#include "../time/gregorian.h"
#include "library.h"

/* Arguments ---------------------------------------------------------------*/

/* Like library_check_number with a default for a missing or nil value. */
static double os_optional_number(zx_value arguments, List list, unsigned index,
                                 double fallback, const char *function) {
  if (library_is_nil(library_argument(arguments, list, index))) {
    return fallback;
  }
  return library_check_number(arguments, list, index, function);
}

/* The C conversion of a number to time_t or int: truncation toward zero,
 * with x86's INT64_MIN for values that do not fit. */
static long long os_truncate(double number) {
  if (!(number > -9223372036854775808.0 && number < 9223372036854775808.0)) {
    return INT64_MIN;
  }
  return (long long)number;
}

/* That value on to int, as (int) of a lua_Integer keeps it: the low 32
 * bits read as two's complement, spelled out so the conversion is defined. */
static double os_int(double number) {
  uint32_t low = (uint32_t)(uint64_t)os_truncate(number);
  return low < 2147483648u ? (double)low : (double)low - 4294967296.0;
}

/* Host results arrive as a value or [errno, strerror text]. */
static int os_failed(zx_value result) {
  return is_kind(result, T_ARRAY);
}

/* nil, "name: message", errno: the result of a failed file operation. */
static zx_value os_file_failure(zx_value name, zx_value failure) {
  zx_value items[3] = {undefined(),
                       zxv_concat(zxv_concat(name, library_text(": ")),
                                  zxv_as_bytes(zxv_get(failure, zxv_number(1.0)))),
                       zxv_get(failure, zxv_number(0.0))};
  return library_values(items, 3);
}

/* Calendar fields ---------------------------------------------------------*/

typedef struct {
  double year;
  int month, day, hour, minute, second, weekday, yearday, dst;
  double offset; /* seconds east of UTC */
  zx_value zone;
} OsTime;

static double os_now(void) {
  return floor(zxv_now() / 1000.0);
}

/* The engine's local-time range, in seconds from the epoch. */
static int os_local_range(double seconds) {
  return seconds >= -8640000000000.0 && seconds <= 8640000000000.0;
}

static int os_host;
static zx_value os_localtime_native;
static void os_init_host(void);

/* A broken-down field from the host or the engine: a whole number in int's
 * range, as struct tm holds it. */
static int os_tm_field(zx_value value) {
  double number = zxv_as_number(value);
  if (!(number >= -2147483648.0 && number <= 2147483647.0 && number == floor(number))) {
    fail("local time gave an invalid date field", "", "", "");
  }
  return (int)number;
}

/* The host returns fields directly and cannot produce a Lua tail call.
 * Invoke it without the Lua function adapter on both local-time paths.
 * dst is 1, 0 or -1 when unknown. Return 0 for unrepresentable times. */
static int os_local(double seconds, OsTime *t) {
  os_init_host();
  if (os_host) {
    zx_value fields = zxv_invoke(os_localtime_native, zxv_number(seconds));
    if (!is_kind(fields, T_ARRAY)) {
      return 0;
    }
    t->year = zxv_as_number(zxv_get(fields, zxv_number(0.0)));
    t->month = os_tm_field(zxv_get(fields, zxv_number(1.0)));
    t->day = os_tm_field(zxv_get(fields, zxv_number(2.0)));
    t->hour = os_tm_field(zxv_get(fields, zxv_number(3.0)));
    t->minute = os_tm_field(zxv_get(fields, zxv_number(4.0)));
    t->second = os_tm_field(zxv_get(fields, zxv_number(5.0)));
    t->dst = os_tm_field(zxv_get(fields, zxv_number(6.0)));
    t->offset = zxv_as_number(zxv_get(fields, zxv_number(7.0)));
    t->zone = zxv_get(fields, zxv_number(8.0));
    return 1;
  }
  if (!os_local_range(seconds)) {
    return 0;
  }
  zx_value local = zxv_local_time(seconds);
  t->year = zxv_as_number(zxv_get(local, zxv_string("year")));
  t->month = os_tm_field(zxv_get(local, zxv_string("month")));
  t->day = os_tm_field(zxv_get(local, zxv_string("day")));
  t->hour = os_tm_field(zxv_get(local, zxv_string("hour")));
  t->minute = os_tm_field(zxv_get(local, zxv_string("minute")));
  t->second = os_tm_field(zxv_get(local, zxv_string("second")));
  t->dst = -1;
  t->offset = -60.0 * zxv_as_number(zxv_get(local, zxv_string("offset")));
  t->zone = library_text("");
  return 1;
}

static double os_local_offset(double seconds) {
  /* The offset search does not consume the remaining broken-down fields. */
  if (os_host) {
    zx_value fields = zxv_invoke(os_localtime_native, zxv_number(seconds));
    return is_kind(fields, T_ARRAY) ? zxv_as_number(zxv_get(fields, zxv_number(7.0)))
                                    : 0.0;
  }
  OsTime t;
  return os_local(seconds, &t) ? t.offset : 0.0;
}

enum { OS_WEEKDAY = 1, OS_YEARDAY = 2, OS_BOTH = 3 };

/* gmtime or localtime of whole seconds; 0 when C cannot represent it. */
static int os_breakdown(double seconds, int utc, OsTime *t, int derived) {
  double days;
  if (utc) {
    /* The quotient can round across a day boundary beyond 2^53; the exact
       remainder settles the day. */
    days = floor(seconds / 86400.0);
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
    t->dst = 0;
    t->offset = 0.0;
    t->zone = zxv_string("GMT");
  } else if (!os_local(seconds, t)) {
    return 0;
  }
  if (!(t->year - 1900.0 >= -2147483648.0 && t->year - 1900.0 <= 2147483647.0)) {
    return 0;
  }
  if (!derived) {
    return 1;
  }
  if (!utc) {
    days = ziran_days_from_civil(t->year, t->month, (double)t->day);
  }
  if (derived & OS_WEEKDAY) {
    t->weekday = ziran_days_weekday(days);
  }
  if (derived & OS_YEARDAY) {
    t->yearday = (int)(days - ziran_days_from_civil(t->year, 1, 1.0));
  }
  return 1;
}

/* mktime: local wall-clock fields to seconds. Fields may overflow and
 * normalize. Like the C library, the search starts from the previous
 * result's offset, so a repeated wall time resolves as it does there, and
 * a requested daylight flag takes that flag's offset. Returns 0 when the
 * time is out of range. */
static double os_guess_offset;

/* Within the positive signed time_t range, the engine's local-time primitive
 * and host.localtime read the same zone. Without an explicit daylight flag
 * only the offset matters. Convert minutes back to integral seconds, including
 * historical zones with sub-minute offsets. Keep the same offset history and
 * six-step limit as the wide calendar path. */
static double os_resolve_wall(double wall) {
  double instant = wall - os_guess_offset;
  for (int step = 0; step < 6; step++) {
    zx_value local = zxv_local_time(instant);
    double minutes = zxv_as_number(zxv_get(local, zxv_string("offset")));
    double next = wall + floor(minutes * 60.0 + 0.5);
    if (next == instant) {
      break;
    }
    instant = next;
  }
  os_guess_offset = wall - instant;
  return instant;
}

/* The compiler proves integer civil fields, normal clock components and
 * years 1971..2037. Even with offset corrections the sum fits a signed
 * 32-bit time_t and can never be the failure sentinel -1. */
static zx_value os_civil_time(zx_value year, zx_value month, zx_value day,
                              zx_value hour, zx_value minute, zx_value second) {
  double m = zxv_as_number(month);
  if (!(m >= 1 && m <= 12)) {
    return undefined();
  }
  double days = ziran_days_from_civil(zxv_as_number(year), (int)m, zxv_as_number(day));
  double wall = days * 86400.0 + zxv_as_number(hour) * 3600.0 +
                zxv_as_number(minute) * 60.0 + zxv_as_number(second);
  return zxv_number(os_resolve_wall(wall));
}

static int os_mktime(double year, double month, double day, double hour, double minute,
                     double second, int dst, double *out) {
  double years = floor(month / 12.0);
  int index = (int)(month - years * 12.0);
  /* Every field is a whole int, so the days and the time of day are exact
     doubles. The range check uses their double sum; past it the seconds
     are summed and offset in 64-bit integers, as C's time_t is, and round
     to a double only once, at the end. */
  double days = ziran_days_from_civil(year + years, index + 1, 1.0) + day - 1.0;
  double clock_seconds = hour * 3600.0 + minute * 60.0 + second;
  double estimate = days * 86400.0 + clock_seconds;
  if (dst < 0 && estimate >= 172800.0 && estimate < 2147483648.0 - 172800.0) {
    *out = os_resolve_wall(estimate);
    return 1;
  }
  os_init_host();
  if (!(estimate > -9e18 && estimate < 9e18) ||
      (!os_host && (!os_local_range(estimate - 172800.0) ||
                    !os_local_range(estimate + 172800.0)))) {
    return 0;
  }
  long long wall = (long long)days * 86400LL + (long long)clock_seconds;
  long long instant = wall - (long long)os_guess_offset;
  for (int step = 0; step < 6; step++) {
    long long next = wall - (long long)os_local_offset((double)instant);
    if (next == instant) {
      break;
    }
    instant = next;
  }
  OsTime facts;
  if (dst >= 0 && os_local((double)instant, &facts) && facts.dst >= 0 &&
      (facts.dst != dst || wall - (long long)facts.offset != instant)) {
    /* A requested flag reads the wall time with that flag's offset: this
       instant's when it has the flag, else the nearest one's within a year. */
    if (facts.dst == dst) {
      instant = wall - (long long)facts.offset;
    } else {
      for (int week = 1; week <= 53; week++) {
        int found = 0;
        for (int sign = -1; sign <= 1 && !found; sign += 2) {
          OsTime other;
          if (os_local((double)instant + sign * week * 604800.0, &other) &&
              other.dst == dst) {
            instant = wall - (long long)other.offset;
            found = 1;
          }
        }
        if (found) {
          break;
        }
      }
    }
  }
  /* The C library keeps the offset this result was read with. */
  os_guess_offset = (double)(wall - instant);
  *out = (double)instant;
  return 1;
}

/* strftime ----------------------------------------------------------------*/

/* The most bytes one conversion writes: %c with an 11-character year is 31,
 * and %Z copies at most 63. */
#define OS_CONVERSION_MAX 96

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

/* A decimal number padded to WIDTH with PAD ('0', ' ' or none). Callers pass
 * whole numbers below 2^63 in magnitude; their digits come from integer
 * arithmetic, exact also above 2^53 (%s of a far time). */
static size_t os_number(char *out, size_t at, double value, int width, char pad) {
  /* Two-digit clock and calendar components need no 64-bit division. */
  if (width == 2 && pad && value >= 0 && value < 100 && value == floor(value)) {
    return os_pair(out, at, (int)value, pad);
  }
  char digits[24];
  int negative = value < 0;
  double magnitude = negative ? -value : value;
  if (!(magnitude < 9223372036854775808.0 && magnitude == floor(magnitude))) {
    fail("date field out of range", "", "", "");
  }
  unsigned long long whole = (unsigned long long)magnitude;
  unsigned count = 0;
  do {
    digits[count++] = (char)('0' + (int)(whole % 10));
    whole /= 10;
  } while (whole);
  if (negative) {
    out[at++] = '-';
  }
  for (int i = (int)count + negative; pad && i < width; i++) {
    out[at++] = pad;
  }
  while (count) {
    out[at++] = digits[--count];
  }
  return at;
}

static size_t os_year(char *out, size_t at, double value) {
  if (value >= 1000 && value < 10000) {
    int year = (int)value;
    at = os_pair(out, at, year / 100, '0');
    return os_pair(out, at, year % 100, '0');
  }
  return os_number(out, at, value, 1, 0);
}

/* ISO 8601 week-based year and week of the date. */
static void os_iso_week(const OsTime *t, double *year, int *week) {
  int monday = (t->weekday + 6) % 7;
  double days_this = ziran_days_from_civil(t->year, 1, 1.0);
  double thursday =
      ziran_days_from_civil(t->year, t->month, (double)t->day) - monday + 3;
  *year = t->year;
  if (thursday < days_this) {
    *year = t->year - 1;
  } else if (thursday >= ziran_days_from_civil(t->year + 1, 1, 1.0)) {
    *year = t->year + 1;
  }
  *week = (int)((thursday - ziran_days_from_civil(*year, 1, 1.0)) / 7.0) + 1;
}

/* One conversion of the C library's strftime in the C locale, as Lua 5.1
 * calls it for each "%x" in turn; an unknown conversion stays literal. */
static size_t os_conversion(char *out, size_t at, char spec, const OsTime *t,
                            double seconds, int utc) {
  int hour12 = t->hour % 12 ? t->hour % 12 : 12;
  double iso_year;
  int iso_week;
  switch (spec) {
  case 'c':
    at = os_put3(out, at, os_days[t->weekday]);
    out[at++] = ' ';
    at = os_put3(out, at, os_months[t->month - 1]);
    out[at++] = ' ';
    at = os_pair(out, at, t->day, ' ');
    out[at++] = ' ';
    at = os_conversion(out, at, 'T', t, seconds, utc);
    out[at++] = ' ';
    return os_year(out, at, t->year);
  case 'C':
    return os_number(out, at, floor(t->year / 100.0), 2, '0');
  case 'D':
  case 'x':
    at = os_pair(out, at, t->month, '0');
    out[at++] = '/';
    at = os_pair(out, at, t->day, '0');
    out[at++] = '/';
    return os_number(out, at, t->year - floor(t->year / 100.0) * 100.0, 2, '0');
  case 'F':
    at = os_year(out, at, t->year);
    out[at++] = '-';
    at = os_pair(out, at, t->month, '0');
    out[at++] = '-';
    return os_pair(out, at, t->day, '0');
  case 'g':
  case 'G':
    os_iso_week(t, &iso_year, &iso_week);
    return spec == 'G'
               ? os_year(out, at, iso_year)
               : os_number(out, at, iso_year - floor(iso_year / 100.0) * 100.0, 2, '0');
  case 'I':
    return os_pair(out, at, hour12, '0');
  case 'j':
    return os_number(out, at, t->yearday + 1, 3, '0');
  case 'k':
    return os_pair(out, at, t->hour, ' ');
  case 'l':
    return os_pair(out, at, hour12, ' ');
  case 'n':
    out[at++] = '\n';
    return at;
  case 'p':
    return os_put(out, at, t->hour < 12 ? "AM" : "PM");
  case 'P':
    return os_put(out, at, t->hour < 12 ? "am" : "pm");
  case 'r':
    at = os_pair(out, at, hour12, '0');
    out[at++] = ':';
    at = os_pair(out, at, t->minute, '0');
    out[at++] = ':';
    at = os_pair(out, at, t->second, '0');
    out[at++] = ' ';
    return os_put(out, at, t->hour < 12 ? "AM" : "PM");
  case 'R':
    at = os_pair(out, at, t->hour, '0');
    out[at++] = ':';
    return os_pair(out, at, t->minute, '0');
  case 's': {
    /* mktime of the fields, so UTC fields read as local standard time,
       since gmtime's daylight flag is 0. */
    double local = seconds;
    if (utc && !os_mktime(t->year, t->month - 1, t->day, t->hour, t->minute, t->second,
                          0, &local)) {
      return at;
    }
    return os_number(out, at, local, 1, 0);
  }
  case 't':
    out[at++] = '\t';
    return at;
  case 'T':
  case 'X':
    at = os_pair(out, at, t->hour, '0');
    out[at++] = ':';
    at = os_pair(out, at, t->minute, '0');
    out[at++] = ':';
    return os_pair(out, at, t->second, '0');
  case 'u':
    return os_number(out, at, t->weekday ? t->weekday : 7, 1, 0);
  case 'U':
    return os_number(out, at, (t->yearday + 7 - t->weekday) / 7, 2, '0');
  case 'V':
    os_iso_week(t, &iso_year, &iso_week);
    return os_number(out, at, iso_week, 2, '0');
  case 'w':
    return os_number(out, at, t->weekday, 1, 0);
  case 'W':
    return os_number(out, at, (t->yearday + 7 - (t->weekday + 6) % 7) / 7, 2, '0');
  case 'y':
    return os_number(out, at, t->year - floor(t->year / 100.0) * 100.0, 2, '0');
  case 'z': {
    double minutes = floor((t->offset < 0 ? -t->offset : t->offset) / 60.0);
    out[at++] = t->offset < 0 ? '-' : '+';
    at = os_number(out, at, floor(minutes / 60.0), 2, '0');
    return os_number(out, at, minutes - floor(minutes / 60.0) * 60.0, 2, '0');
  }
  case 'Z': {
    unsigned length = copy_chars(t->zone, out + at, 64);
    return at + length;
  }
  default:
    out[at++] = '%';
    out[at++] = spec;
    return at;
  }
}

/* Keep simple field projections separate from compound formats, zone
 * queries and week arithmetic. Only the latter need the full dispatcher. */
static size_t os_component(char *out, size_t at, char spec, const OsTime *t) {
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

/* Functions ---------------------------------------------------------------*/

static zx_value os_clock(zx_value context, zx_value arguments) {
  (void)context;
  (void)arguments;
  return zxv_number((double)clock() / (double)CLOCKS_PER_SEC);
}

static void os_set(zx_value table, const char *key, zx_value value) {
  zxv_table_set(table, library_text(key), value);
}

/* os.date([format [, time]]): "!" selects UTC, "*t" a field table; other
 * text formats each "%x" in the C locale. An unrepresentable date is nil. */
static zx_value os_format_date(char *spec, double seconds, int text) {
  if (!spec) {
    return fail("not enough memory", "", "", "");
  }
  size_t length = strlen(spec);
  int utc = spec[0] == '!';
  OsTime t;
  if (!os_breakdown(seconds, utc, &t, OS_BOTH)) {
    free(spec);
    return undefined();
  }
  /* Each format byte writes at most OS_CONVERSION_MAX bytes, so the
   * output needs length * OS_CONVERSION_MAX + 1; size that before
   * allocating, and keep every write inside it. */
  if (length > (SIZE_MAX - 1) / OS_CONVERSION_MAX) {
    free(spec);
    return fail("date format too long", "", "", "");
  }
  size_t size = length * OS_CONVERSION_MAX + 1;
  char *out = malloc(size);
  if (!out) {
    free(spec);
    return fail("not enough memory", "", "", "");
  }
  size_t at = 0;
  for (size_t i = utc; i < length; i++) {
    if (size - 1 - at < OS_CONVERSION_MAX) {
      free(out);
      free(spec);
      return fail("date format too long", "", "", "");
    }
    if (spec[i] != '%' || i + 1 == length) {
      out[at++] = spec[i];
    } else {
      char code = spec[++i];
      size_t next = os_component(out, at, code, &t);
      at = next == SIZE_MAX ? os_conversion(out, at, code, &t, seconds, utc) : next;
    }
  }
  out[at] = 0;
  /* Scalar formats are validated UTF-8 with no zone-name insertion. All
   * other directives write ASCII or copy the original bytes unchanged. */
  zx_value result = text ? zxv_string_from_utf8(out, at) : library_bytes(out, at);
  free(out);
  free(spec);
  return result;
}

static zx_value os_date(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value format = library_is_nil(library_argument(arguments, list, 0))
                        ? library_text("%c")
                        : library_check_string(arguments, list, 0, "date");
  double seconds =
      library_is_nil(library_argument(arguments, list, 1))
          ? os_now()
          : (double)os_truncate(library_check_number(arguments, list, 1, "date"));
  /* A format is a C string, even when the Lua bytes contain a NUL. */
  char *spec = zxv_utf8(format);
  if (!spec) {
    return fail("not enough memory", "", "", "");
  }
  int utc = spec[0] == '!';
  int table_format = !strcmp(spec + utc, "*t");
  if (table_format) {
    free(spec);
    OsTime t;
    if (!os_breakdown(seconds, utc, &t, OS_BOTH)) {
      return undefined();
    }
    zx_value table = zxv_table_new(zxv_number(0.0), zxv_number(9.0));
    os_set(table, "sec", zxv_number(t.second));
    os_set(table, "min", zxv_number(t.minute));
    os_set(table, "hour", zxv_number(t.hour));
    os_set(table, "day", zxv_number(t.day));
    os_set(table, "month", zxv_number(t.month));
    os_set(table, "year", zxv_number(t.year));
    os_set(table, "wday", zxv_number(t.weekday + 1));
    os_set(table, "yday", zxv_number(t.yearday + 1));
    if (t.dst >= 0) {
      os_set(table, "isdst", zxv_boolean(t.dst));
    }
    return table;
  }
  return os_format_date(spec, seconds, 0);
}

/* Private scalar chunks have no global table. Use the same calendar and
 * host selection without constructing an argument list or opening os. */
static zx_value os_scalar_date(zx_value format, zx_value timestamp) {
  double seconds =
      is_nothing(timestamp) ? os_now() : (double)os_truncate(zxv_as_number(timestamp));
  return os_format_date(zxv_utf8(format), seconds, 1);
}

/* A direct field writes at most eleven bytes (a signed year) for two
 * input bytes. The compiler selects this entry for short literal formats
 * and the module checks the bound before writing to the stack buffer. */
static zx_value os_component_date(zx_value format, zx_value timestamp) {
  double seconds =
      is_nothing(timestamp) ? os_now() : (double)os_truncate(zxv_as_number(timestamp));
  char *spec = zxv_utf8(format);
  if (!spec) {
    return fail("not enough memory", "", "", "");
  }
  char out[6 * 128];
  int utc = spec[0] == '!';
  OsTime t;
  if (strlen(spec) > sizeof out / 6 || !os_breakdown(seconds, utc, &t, OS_WEEKDAY)) {
    free(spec);
    return undefined();
  }
  size_t at = 0;
  for (size_t i = utc; spec[i]; i++) {
    if (spec[i] != '%' || !spec[i + 1]) {
      out[at++] = spec[i];
    } else {
      at = os_component(out, at, spec[++i], &t);
      if (at == SIZE_MAX) {
        free(spec);
        return undefined();
      }
    }
  }
  free(spec);
  return zxv_string_from_utf8(out, at);
}

/* A zone abbreviation is host data and may contain non-UTF-8 bytes. */
static zx_value os_zone_date(zx_value format, zx_value timestamp) {
  double seconds =
      is_nothing(timestamp) ? os_now() : (double)os_truncate(zxv_as_number(timestamp));
  return zxv_as_text(os_format_date(zxv_utf8(format), seconds, 0));
}

/* type(os.date(...)) needs success or nil, not the rendered bytes. The
 * frontend excludes %s, whose local-time search updates os_guess_offset. */
static zx_value os_date_type(zx_value utc, zx_value timestamp) {
  double seconds =
      is_nothing(timestamp) ? os_now() : (double)os_truncate(zxv_as_number(timestamp));
  /* Both UTC and local conversions are representable well inside the
   * positive 32-bit time_t range, regardless of the local offset. */
  if (seconds >= 172800.0 && seconds < 2147483648.0 - 172800.0) {
    return zxv_string("string");
  }
  OsTime t;
  return os_breakdown(seconds, zxv_truth(utc), &t, 0) ? zxv_string("string")
                                                      : zxv_string("nil");
}

/* Project only a non-escaping numeric calendar field. A failed conversion
 * still goes through Lua's normal nil-index diagnostic in the caller. */
static zx_value os_date_field(zx_value utc, zx_value timestamp, zx_value field) {
  double seconds =
      is_nothing(timestamp) ? os_now() : (double)os_truncate(zxv_as_number(timestamp));
  OsTime t;
  int index = (int)zxv_as_number(field);
  int derived = index == 6 ? OS_WEEKDAY : (index >= 0 && index < 6) ? 0 : OS_YEARDAY;
  if (!os_breakdown(seconds, zxv_truth(utc), &t, derived)) {
    return undefined();
  }
  switch (index) {
  case 0:
    return zxv_number(t.year);
  case 1:
    return zxv_number(t.month);
  case 2:
    return zxv_number(t.day);
  case 3:
    return zxv_number(t.hour);
  case 4:
    return zxv_number(t.minute);
  case 5:
    return zxv_number(t.second);
  case 6:
    return zxv_number(t.weekday + 1);
  default:
    return zxv_number(t.yearday + 1);
  }
}

/* lua_getfield through metamethods, then lua_isnumber and the C int cast. */
static zx_value os_index;

static int os_field(zx_value table, const char *key, int fallback, double *out) {
  zx_value value = zxv_call3(os_index, table, zxv_string(key), undefined());
  double number;
  if (is_kind(value, T_NUMBER)) {
    number = zxv_as_number(value);
  } else if (!is_kind(value, T_STRING) || !lua_string_number(value, &number)) {
    if (fallback < 0) {
      char text[96];
      unsigned at = library_write(text, 0, sizeof text, "field '");
      at = library_write(text, at, sizeof text, key);
      library_write(text, at, sizeof text, "' missing in date table");
      fail(text, "", "", "");
    }
    *out = fallback;
    return 1;
  }
  *out = os_int(number);
  return 1;
}

static zx_value os_instant(double year, double month, double day, double hour,
                           double minute, double second, zx_value dst) {
  double instant;
  if (!os_mktime(year, month - 1.0, day, hour, minute, second,
                 library_is_nil(dst) ? -1 : zxv_truth(dst), &instant) ||
      instant == -1.0) {
    return undefined();
  }
  return zxv_number(instant);
}

/* The frontend only passes fresh records with numeric fields and known
 * names. Convert just as os_field would, including wrapping to signed int. */
static zx_value os_scalar_time(zx_value year, zx_value month, zx_value day,
                               zx_value hour, zx_value minute, zx_value second,
                               zx_value dst) {
  return os_instant(os_int(zxv_as_number(year)), os_int(zxv_as_number(month)),
                    os_int(zxv_as_number(day)), os_int(zxv_as_number(hour)),
                    os_int(zxv_as_number(minute)), os_int(zxv_as_number(second)), dst);
}

static zx_value os_time(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value table = library_argument(arguments, list, 0);
  if (library_is_nil(table)) {
    return zxv_number(os_now());
  }
  if (!is_kind(table, T_TABLE) && library_foreign(table) != FOREIGN_RECORD) {
    return library_type_error(arguments, list, 0, "time", zxv_string("table"));
  }
  double second, minute, hour, day, month, year;
  os_field(table, "sec", 0, &second);
  os_field(table, "min", 0, &minute);
  os_field(table, "hour", 12, &hour);
  os_field(table, "day", -1, &day);
  os_field(table, "month", -1, &month);
  os_field(table, "year", -1, &year);
  zx_value dst = zxv_call3(os_index, table, zxv_string("isdst"), undefined());
  return os_instant(year, month, day, hour, minute, second, dst);
}

static zx_value os_timestamp(void) {
  return zxv_number(os_now());
}

static zx_value os_difference(zx_value later, zx_value earlier) {
  return zxv_number((double)os_truncate(zxv_as_number(later)) -
                    (double)os_truncate(zxv_as_number(earlier)));
}

static zx_value os_difftime(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  double later = library_check_number(arguments, list, 0, "difftime");
  double earlier = os_optional_number(arguments, list, 1, 0.0, "difftime");
  return os_difference(zxv_number(later), zxv_number(earlier));
}

static zx_value os_getenv(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value name = library_check_string(arguments, list, 0, "getenv");
  return zxv_call1(zxv_native("host.getenv"), name);
}

static zx_value os_execute(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value command = library_is_nil(library_argument(arguments, list, 0))
                         ? zxv_null()
                         : library_check_string(arguments, list, 0, "execute");
  return zxv_call1(zxv_native("host.system"), command);
}

/* LuaJIT's extension takes true and false for success and failure. */
static zx_value os_exit(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value code = library_argument(arguments, list, 0);
  double status;
  if (is_kind(code, T_BOOLEAN)) {
    status = zxv_truth(code) ? 0.0 : 1.0;
  } else {
    status = os_int(os_optional_number(arguments, list, 0, 0.0, "exit"));
  }
  return zxv_call1(zxv_native("host.exit"), zxv_number(status));
}

static zx_value os_remove(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value name = library_check_string(arguments, list, 0, "remove");
  zx_value result = zxv_call1(zxv_native("host.remove"), name);
  return os_failed(result) ? os_file_failure(name, result) : zxv_boolean(1);
}

static zx_value os_rename(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value from = library_check_string(arguments, list, 0, "rename");
  zx_value to = library_check_string(arguments, list, 1, "rename");
  zx_value result = zxv_call2(zxv_native("host.rename"), from, to);
  return os_failed(result) ? os_file_failure(from, result) : zxv_boolean(1);
}

static zx_value os_tmpname(zx_value context, zx_value arguments) {
  (void)context;
  (void)arguments;
  zx_value name = zxv_call0(zxv_native("host.tmpnam"));
  if (library_is_nil(name)) {
    return fail("unable to generate a unique filename", "", "", "");
  }
  return name;
}

/* The locale is checked before the category, as luaL_optstring runs first. */
static zx_value os_setlocale(zx_value context, zx_value arguments) {
  (void)context;
  static const char *const categories[] = {"all",      "collate", "ctype",
                                           "monetary", "numeric", "time"};
  List list = list_of(arguments);
  zx_value locale = library_is_nil(library_argument(arguments, list, 0))
                        ? zxv_null()
                        : library_check_string(arguments, list, 0, "setlocale");
  zx_value category = library_is_nil(library_argument(arguments, list, 1))
                          ? library_text("all")
                          : library_check_string(arguments, list, 1, "setlocale");
  char name[64];
  copy_chars(category, name, sizeof name);
  int known = 0;
  for (unsigned i = 0; i < sizeof categories / sizeof categories[0]; i++) {
    known |= !strcmp(name, categories[i]) && zxv_length(category) == strlen(name);
  }
  if (!known) {
    char message[96];
    unsigned at = library_write(message, 0, sizeof message, "invalid option '");
    at = library_write(message, at, sizeof message, name);
    library_write(message, at, sizeof message, "'");
    return library_argument_error(1, "setlocale", message);
  }
  return zxv_call2(zxv_native("host.setlocale"), library_text(name), locale);
}

static const LuaLibraryEntry os_functions[] = {
    {"clock", os_clock},     {"date", os_date},       {"difftime", os_difftime},
    {"execute", os_execute}, {"exit", os_exit},       {"getenv", os_getenv},
    {"remove", os_remove},   {"rename", os_rename},   {"setlocale", os_setlocale},
    {"time", os_time},       {"tmpname", os_tmpname},
};

/* A guest keeps the clock and calendar functions only. */
static const LuaLibraryEntry os_guest_functions[] = {
    {"clock", os_clock},
    {"date", os_date},
    {"difftime", os_difftime},
    {"time", os_time},
};

static zx_value os_probe(zx_value context, zx_value arguments) {
  (void)context;
  (void)arguments;
  return zxv_native("host.getenv");
}

static int os_bound;

static void os_init(void) {
  os_index = zx_import("./lua.c", "index");
  os_init_host();
}

static int os_host_initialized;

static void os_init_host(void) {
  if (os_host_initialized) {
    return;
  }
  os_host_initialized = 1;
  os_host =
      zxv_truth(zxv_get(zxv_protect(zxv_bind(os_probe, undefined())), zxv_number(0.0)));
  if (os_host) {
    os_localtime_native = zxv_native("host.localtime");
  }
}

/* Only a standalone root uses selective installation. Shared environments
 * still use open so another chunk cannot rebind a deleted member. */
static zx_value os_table;

static zx_value os_prepare(zx_value context, zx_value arguments) {
  (void)context;
  zx_value environment = library_opening(arguments, os_bound);
  if (is_nothing(environment)) {
    return undefined();
  }
  os_init();
  os_table = zxv_table_new(zxv_number(0), zxv_number(2));
  library_register(environment, "os", os_table);
  os_bound = 1;
  return os_table;
}

static zx_value os_install(zx_value context, zx_value arguments) {
  (void)context;
  zx_value name = lua_slot(arguments, 2);
  if (is_nothing(os_table) ||
      (!os_host && !zxv_same(name, zxv_string("clock")) &&
       !zxv_same(name, zxv_string("date")) && !zxv_same(name, zxv_string("difftime")) &&
       !zxv_same(name, zxv_string("time")))) {
    return undefined();
  }
  zx_value function = lua_slot(arguments, 3);
  zxv_table_set(library_shared_names(), function, name);
  zxv_table_set(os_table, key_of(name), function);
  return undefined();
}

static zx_value os_open(zx_value context, zx_value arguments) {
  (void)context;
  zx_value environment = library_opening(arguments, os_bound);
  if (is_nothing(environment)) {
    return undefined();
  }
  os_init();
  zx_value table =
      os_host
          ? library_table(os_functions, sizeof os_functions / sizeof os_functions[0])
          : library_table(os_guest_functions,
                          sizeof os_guest_functions / sizeof os_guest_functions[0]);
  library_register(environment, "os", table);
  os_bound = 1;
  return table;
}

static void zx_module_init(void) {
  zxv_export("open", zxv_bind(os_open, undefined()));
  zxv_export("prepare", zxv_bind(os_prepare, undefined()));
  zxv_export("install", zxv_bind(os_install, undefined()));
  zxv_export("civilTime", zxv_callback(os_civil_time));
  zxv_export("zoneDate", zxv_callback(os_zone_date));
  zxv_export("dateType", zxv_callback(os_date_type));
  zxv_export("scalarTime", zxv_callback(os_scalar_time));
  zxv_export("componentDate", zxv_callback(os_component_date));
  zxv_export("scalarDate", zxv_callback(os_scalar_date));
  zxv_export("dateField", zxv_callback(os_date_field));
  zxv_export("timestamp", zxv_callback(os_timestamp));
  zxv_export("difference", zxv_callback(os_difference));
  zxv_export("clock", zxv_bind(os_clock, undefined()));
  zxv_export("date", zxv_bind(os_date, undefined()));
  zxv_export("difftime", zxv_bind(os_difftime, undefined()));
  zxv_export("execute", zxv_bind(os_execute, undefined()));
  zxv_export("exit", zxv_bind(os_exit, undefined()));
  zxv_export("getenv", zxv_bind(os_getenv, undefined()));
  zxv_export("remove", zxv_bind(os_remove, undefined()));
  zxv_export("rename", zxv_bind(os_rename, undefined()));
  zxv_export("setlocale", zxv_bind(os_setlocale, undefined()));
  zxv_export("time", zxv_bind(os_time, undefined()));
  zxv_export("tmpname", zxv_bind(os_tmpname, undefined()));
}
