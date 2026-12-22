/* JSON text read straight into Lua tables: require("ziran/lua/json"). One C
 * loop over the bytes, so a large document costs no Lua calls per character.
 * Arrays and objects become ordinary Lua tables; JSON null becomes the value
 * the caller passes, which keeps the key or position present. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zx.h>
#include "library.h"
#include "number_parse.h"

enum { JSON_DEPTH = 64, JSON_MESSAGE = 96 };

/* The copy of the latest document. An error leaves it for the next call to
 * free, because a throw does not return here. */
static char *text, *digits_room;
static unsigned size, at;
static zx_value null_value;

static void json_fail(const char *message) {
  char out[JSON_MESSAGE];
  snprintf(out, sizeof out, "JSON byte %u: %s", at + 1, message);
  zxv_throw(zxv_string(out));
}

static void skip_space(void) {
  while (at < size && (text[at] == ' ' || text[at] == '\n' || text[at] == '\t' ||
                       text[at] == '\r')) {
    at++;
  }
}

static unsigned hex_digits(void) {
  unsigned code = 0;
  for (int i = 0; i < 4; i++, at++) {
    char c = at < size ? text[at] : 0;
    unsigned digit;
    if (c >= '0' && c <= '9') {
      digit = (unsigned)(c - '0');
    } else if (c >= 'a' && c <= 'f') {
      digit = (unsigned)(c - 'a' + 10);
    } else if (c >= 'A' && c <= 'F') {
      digit = (unsigned)(c - 'A' + 10);
    } else {
      json_fail("invalid Unicode escape");
      return 0;
    }
    code = code * 16 + digit;
  }
  return code;
}

static unsigned utf8(char *out, unsigned code) {
  if (code < 0x80) {
    out[0] = (char)code;
    return 1;
  }
  if (code < 0x800) {
    out[0] = (char)(0xc0 | (code >> 6));
    out[1] = (char)(0x80 | (code & 63));
    return 2;
  }
  if (code < 0x10000) {
    out[0] = (char)(0xe0 | (code >> 12));
    out[1] = (char)(0x80 | ((code >> 6) & 63));
    out[2] = (char)(0x80 | (code & 63));
    return 3;
  }
  out[0] = (char)(0xf0 | (code >> 18));
  out[1] = (char)(0x80 | ((code >> 12) & 63));
  out[2] = (char)(0x80 | ((code >> 6) & 63));
  out[3] = (char)(0x80 | (code & 63));
  return 4;
}

/* Escapes never grow, so a string decodes over its own bytes. */
static zx_value read_string(void) {
  unsigned start = ++at, out = at;
  for (;;) {
    if (at >= size) {
      json_fail("unterminated string");
    }
    unsigned char c = (unsigned char)text[at++];
    if (c == '"') {
      return zxv_bytes_from(text + start, out - start);
    }
    if (c < 32) {
      json_fail("control character in string");
    }
    if (c != '\\') {
      text[out++] = (char)c;
      continue;
    }
    char e = at < size ? text[at++] : 0;
    if (e == '"' || e == '\\' || e == '/') {
      text[out++] = e;
    } else if (e == 'b') {
      text[out++] = '\b';
    } else if (e == 'f') {
      text[out++] = '\f';
    } else if (e == 'n') {
      text[out++] = '\n';
    } else if (e == 'r') {
      text[out++] = '\r';
    } else if (e == 't') {
      text[out++] = '\t';
    } else if (e == 'u') {
      unsigned code = hex_digits();
      if (code >= 0xd800 && code <= 0xdbff) {
        if (at + 1 >= size || text[at] != '\\' || text[at + 1] != 'u') {
          json_fail("missing low surrogate");
        }
        at += 2;
        unsigned low = hex_digits();
        if (low < 0xdc00 || low > 0xdfff) {
          json_fail("invalid low surrogate");
        }
        code = 0x10000 + (code - 0xd800) * 1024 + low - 0xdc00;
      } else if (code >= 0xdc00 && code <= 0xdfff) {
        json_fail("unexpected low surrogate");
      }
      out += utf8(text + out, code);
    } else {
      json_fail("invalid escape");
    }
  }
}

static int is_digit(unsigned position) {
  return position < size && text[position] >= '0' && text[position] <= '9';
}

static zx_value read_number(void) {
  unsigned start = at;
  if (at < size && text[at] == '-') {
    at++;
  }
  if (!is_digit(at)) {
    json_fail("expected value");
  }
  if (text[at] == '0' && is_digit(at + 1)) {
    json_fail("invalid number");
  }
  double whole = 0;
  unsigned digits = 0;
  for (; is_digit(at); at++, digits++) {
    whole = whole * 10 + (text[at] - '0');
  }
  int plain = digits < 16;
  if (at < size && text[at] == '.') {
    plain = 0;
    at++;
    if (!is_digit(at)) {
      json_fail("invalid number");
    }
    while (is_digit(at)) {
      at++;
    }
  }
  if (at < size && (text[at] == 'e' || text[at] == 'E')) {
    plain = 0;
    at++;
    if (at < size && (text[at] == '+' || text[at] == '-')) {
      at++;
    }
    if (!is_digit(at)) {
      json_fail("invalid number");
    }
    while (is_digit(at)) {
      at++;
    }
  }
  if (plain) {
    return zxv_number(text[start] == '-' ? -whole : whole);
  }
  /* The conversion tonumber uses, so both read the same double. */
  double value;
  lua_number_scan(text + start, digits_room, &value);
  return zxv_number(value);
}

static zx_value read_value(unsigned depth);

static zx_value read_array(unsigned depth) {
  zx_value dense = zxv_array();
  zx_value none = zxv_undefined();
  at++;
  skip_space();
  if (at < size && text[at] == ']') {
    at++;
  } else {
    for (unsigned count = 0;; count++) {
      zx_value item = read_value(depth);
      lua_store(dense, count, item);
      skip_space();
      char next = at < size ? text[at++] : 0;
      if (next == ']') {
        break;
      }
      if (next != ',') {
        json_fail("expected comma or ]");
      }
    }
  }
  return zxv_list(zxv_number(LUA_STORAGE_BRAND), dense,
                  zxv_list(none, none, none, none), zxv_list(none, none, none, none),
                  none);
}

static zx_value read_object(unsigned depth) {
  zx_value table = lua_table_new(zxv_number(0), zxv_number(0));
  at++;
  skip_space();
  if (at < size && text[at] == '}') {
    at++;
    return table;
  }
  for (;;) {
    skip_space();
    if (at >= size || text[at] != '"') {
      json_fail("expected property name");
    }
    zx_value key = read_string();
    skip_space();
    if (at >= size || text[at++] != ':') {
      json_fail("expected colon");
    }
    lua_table_set(table, key, read_value(depth));
    skip_space();
    char next = at < size ? text[at++] : 0;
    if (next == '}') {
      return table;
    }
    if (next != ',') {
      json_fail("expected comma or }");
    }
  }
}

static int word(const char *name, unsigned length) {
  if (size - at < length || memcmp(text + at, name, length)) {
    return 0;
  }
  at += length;
  return 1;
}

static zx_value read_value(unsigned depth) {
  if (depth > JSON_DEPTH) {
    json_fail("document is too deeply nested");
  }
  skip_space();
  char c = at < size ? text[at] : 0;
  if (c == '"') {
    return read_string();
  }
  if (c == '{') {
    return read_object(depth + 1);
  }
  if (c == '[') {
    return read_array(depth + 1);
  }
  if (word("true", 4)) {
    return zxv_boolean(1);
  }
  if (word("false", 5)) {
    return zxv_boolean(0);
  }
  if (word("null", 4)) {
    return null_value;
  }
  return read_number();
}

static zx_value decode(zx_value source, zx_value null) {
  if ((int)zxv_value_type(source) != T_STRING) {
    zxv_throw(zxv_string("decode expects a string"));
  }
  zx_value bytes = zxv_as_bytes(source);
  free(text);
  text = zxv_utf8(bytes);
  if (!text) {
    zxv_throw(zxv_string("not enough memory"));
  }
  size = (unsigned)zxv_length(bytes);
  free(digits_room);
  digits_room = malloc(size + 1);
  if (!digits_room) {
    zxv_throw(zxv_string("not enough memory"));
  }
  at = 0;
  null_value = null;
  zx_value value = read_value(0);
  skip_space();
  if (at < size) {
    json_fail("trailing data");
  }
  free(text);
  free(digits_room);
  text = NULL;
  digits_room = NULL;
  return value;
}

static void zx_module_init(void) {
  zxv_export("decode", zxv_callback(decode));
}
