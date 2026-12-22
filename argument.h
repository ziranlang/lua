/* Lua argument-error wording, included only by the formatters that use it. */
#ifndef ZIRAN_LUA_ARGUMENT_H
#define ZIRAN_LUA_ARGUMENT_H
#include "value.h"

/* Appends text and returns the write position, truncating at the capacity. */
static unsigned text_append(char *out, unsigned at, unsigned capacity,
                            const char *text) {
  for (unsigned i = 0; text[i] && at < capacity - 1; i++) {
    out[at++] = text[i];
  }
  out[at] = 0;
  return at;
}

/* Writes into TEXT the argument error for argument INDEX (from 0) of
 * FUNCTION as luaL_argerror words it for its call site. LABEL is the name the
 * site gives the function, or nil to keep FUNCTION. A method call counts self
 * as argument 0, so the arguments after it number from 1 and a bad self reads
 * "calling 'name' on bad self". */
static void argument_text(char *text, unsigned capacity, unsigned index,
                          const char *function, const char *message, zx_value label,
                          int method) {
  char name[128];
  if (is_kind(label, T_STRING)) {
    copy_chars(label, name, sizeof name);
  } else {
    text_append(name, 0, sizeof name, function);
  }
  unsigned at;
  if (method && index == 0) {
    at = text_append(text, 0, capacity, "calling '");
    at = text_append(text, at, capacity, name);
    at = text_append(text, at, capacity, "' on bad self (");
  } else {
    unsigned number = method ? index : index + 1;
    char digits[16];
    unsigned count = 0;
    do {
      digits[count++] = (char)('0' + (int)(number % 10));
      number /= 10;
    } while (number && count < sizeof digits);
    at = text_append(text, 0, capacity, "bad argument #");
    while (count && at < capacity - 1) {
      text[at++] = digits[--count];
    }
    text[at] = 0;
    at = text_append(text, at, capacity, " to '");
    at = text_append(text, at, capacity, name);
    at = text_append(text, at, capacity, "' (");
  }
  at = text_append(text, at, capacity, message);
  text_append(text, at, capacity, ")");
}

/* Throws that argument error, with no position. */
static zx_value argument_error(unsigned index, const char *function,
                               const char *message, zx_value label, int method) {
  char text[512];
  argument_text(text, sizeof text, index, function, message, label, method);
  return fail(text, "", "", "");
}

#endif
