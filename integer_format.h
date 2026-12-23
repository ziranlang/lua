/* Exact decimal labels for source lines and argument positions. */
#ifndef ZIRAN_LUA_INTEGER_FORMAT_H
#define ZIRAN_LUA_INTEGER_FORMAT_H
#include <stdint.h>

/* OUT has room for ten decimal digits and the terminator. */
static unsigned format_unsigned(uint32_t number, char *out) {
  char digits[10];
  unsigned count = 0;
  do {
    digits[count++] = (char)('0' + number % 10u);
    number /= 10u;
  } while (number);
  unsigned length = count;
  for (unsigned i = 0; i < length; i++) {
    out[i] = digits[--count];
  }
  out[length] = 0;
  return length;
}

#endif
