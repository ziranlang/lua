/* Lua language semantics as portable entries over the neutral value
 * machinery: the compiler lowers every Lua operation to a call into this
 * module, so the instruction set carries no Lua-specific instructions.
 * Tables, result packs, metatables and tail requests are ordinary module
 * data owned by storage.h; the runner has no Lua value representation. */
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <zx.h>
#include "../math/random.h"

/* Call sites --------------------------------------------------------------*/

/* The latest call made through the call entries: its callee, the name text
 * the call site gives it and whether it was a method call. A library
 * function that raises an argument error reads it when it is that callee,
 * so the message names and numbers the argument as luaL_argerror does for
 * the call site. Tail calls record it too: Lua 5.1 keeps the calling frame
 * for a C function, so `return math.floor("x")` names 'floor'. */
static zx_value site_callee;
static zx_value site_name;
static int site_method;

#define SITE(fn, name, method)                                                         \
  (site_callee = (fn), site_name = (name), site_method = (method))
#define LUA_TAIL_SITE(fn, name) SITE(fn, name, 0)

#include "levels.h"
#include "argument.h"
#include "number.h"

/* Operation entries are adapter frames, not Lua stack levels. Their errors
 * belong to the innermost Lua function, as luaG_runerror positions them. */
static zx_value operation_error(const char *head, const char *body, const char *mid,
                                const char *tail) {
  zx_value message = zxv_string(head);
  if (body[0]) {
    message = zxv_concat(message, zxv_string(body));
  }
  if (mid[0]) {
    message = zxv_concat(message, zxv_string(mid));
  }
  if (tail[0]) {
    message = zxv_concat(message, zxv_string(tail));
  }
  zxv_throw(zxv_concat(lua_where(0.0), message));
  return undefined();
}

static unsigned strlen_like(const char *text) {
  unsigned length = 0;
  while (text[length]) {
    length++;
  }
  return length;
}

/* Promises are userdata carrying the engine's Promise class, not a separate
 * public value kind. Language dispatch must recognize that representation. */
static int is_promise(zx_value value) {
  if (type_of(value) != T_USERDATA) {
    return 0;
  }
  return zxv_same(zxv_userdata_class(value), zxv_string("Promise"));
}

static zx_value index_value(zx_value object, zx_value key);
static zx_value index_entry(zx_value object, zx_value key, zx_value name);

/* "local 't' (a table value)" for named expressions, "a table value"
 * otherwise; names arrive as text arguments, empty when the instruction
 * carried none. */
static void describe(zx_value name, zx_value value, char *out) {
  char type_buffer[64];
  const char *kind = type_name(value, type_buffer);
  unsigned at = 0;
  if (type_of(name) != T_STRING || zxv_length(name) == 0.0) {
    out[at++] = 'a';
    out[at++] = ' ';
    for (unsigned i = 0; kind[i] && at < 250; i++) {
      out[at++] = kind[i];
    }
    out[at++] = ' ';
    out[at++] = 'v';
    out[at++] = 'a';
    out[at++] = 'l';
    out[at++] = 'u';
    out[at++] = 'e';
  } else {
    at = copy_chars(name, out, 200);
    out[at++] = ' ';
    out[at++] = '(';
    out[at++] = 'a';
    out[at++] = ' ';
    for (unsigned i = 0; kind[i] && at < 250; i++) {
      out[at++] = kind[i];
    }
    out[at++] = ' ';
    out[at++] = 'v';
    out[at++] = 'a';
    out[at++] = 'l';
    out[at++] = 'u';
    out[at++] = 'e';
    out[at++] = ')';
  }
  out[at] = 0;
}

static zx_value test_entry(zx_value value) {
  int type = (int)zxv_value_type(value);
  if (type == T_BOOLEAN) {
    return value;
  }
  return zxv_boolean(type != T_VOID && type != T_NULL);
}

static zx_value raw_field(zx_value table, zx_value text);
static zx_value select_entry(zx_value values, zx_value index_argument);

static zx_value metamethod(zx_value value, const char *event) {
  zx_value metatable = zxv_value_meta(value);
  if (!is_kind(metatable, T_TABLE)) {
    return undefined();
  }
  return raw_field(metatable, zxv_string(event));
}

static int sequence_of(zx_value value, double *length) {
  zx_value count = zxv_sequence_length(value);
  if (!is_kind(count, T_NUMBER)) {
    return 0;
  }
  *length = zxv_as_number(count);
  return 1;
}

/* The name a site gives its callee: a method's own name, or the quoted part
 * of the frontend's "local 'round'" text. Nil when the site has none. */
static zx_value site_label(void) {
  if (!is_kind(site_name, T_STRING)) {
    return undefined();
  }
  if (site_method) {
    return site_name;
  }
  char text[256];
  unsigned length = copy_chars(site_name, text, sizeof text);
  unsigned open = 0;
  while (open < length && text[open] != '\'') {
    open++;
  }
  unsigned close = length;
  while (close > open + 1 && text[close - 1] != '\'') {
    close--;
  }
  if (open >= length || close <= open + 1) {
    return undefined();
  }
  text[close - 1] = 0;
  return zxv_string(text + open + 1);
}

/* [callee, label, method] of the latest call site, for library families. */
static zx_value site_entry(zx_value unused) {
  (void)unused;
  zx_value *items = malloc(3 * sizeof *items);
  items[0] = site_callee;
  items[1] = site_label();
  items[2] = zxv_number(site_method ? 1.0 : 0.0);
  zx_value site = zxv_array_from(items, 3);
  free(items);
  return site;
}

/* Calls -------------------------------------------------------------------*/

/* Functions of other languages see text, one result and an ordinary callable.
 * Lua's byte strings, result packs and tail requests stay on this side. A
 * Lua function leaves as a wrapper that is made once, so its identity holds
 * there, and the wrapper comes back as the function it stands for. */
static zx_value foreign_value(zx_value value);
static zx_value native_value(zx_value value);

static zx_value foreign_call(zx_value function, zx_value arguments) {
  unsigned count = (unsigned)zxv_length(arguments);
  zx_value values = zxv_array();
  for (unsigned i = 0; i < count; i++) {
    lua_store(values, i, native_value(lua_slot(arguments, i)));
  }
  return foreign_value(first(lua_invoke(function, values)));
}

static zx_value foreign_value(zx_value value) {
  if (is_kind(value, T_STRING)) {
    return zxv_as_text(value);
  }
  if (is_kind(value, T_FUNCTION) &&
      (lua_is_function(value) || level_library_function(value))) {
    zx_value key = zxv_string("[[ziran/lua:foreign]]");
    zx_value wrapper = zxv_get(value, key);
    if (!is_kind(wrapper, T_FUNCTION)) {
      wrapper = zxv_bind(foreign_call, value);
      zxv_set(value, key, wrapper);
      zxv_set(wrapper, zxv_string("[[ziran/lua:origin]]"), value);
    }
    return wrapper;
  }
  return value;
}

static zx_value native_value(zx_value value) {
  if (is_kind(value, T_STRING)) {
    return lua_as_bytes(value);
  }
  if (is_kind(value, T_FUNCTION) && zxv_is_closure(value) && !lua_is_function(value)) {
    zx_value origin = zxv_get(value, zxv_string("[[ziran/lua:origin]]"));
    return is_kind(origin, T_FUNCTION) ? origin : value;
  }
  return value;
}

/* The library functions met lately, by identity. Library functions live as
 * long as the program, so the array keeps nothing else alive. */
enum { LIBRARY_SEEN = 64 };

static zx_value library_seen;

/* Binary APIs can opt in to receiving the original Lua byte strings. Keep
 * the actual native functions in this image, so aliases work and replacing
 * a table field cannot change another function's argument contract. */
static zx_value byte_receivers;

static zx_value accept_bytes(zx_value fn) {
  if (is_kind(fn, T_FUNCTION) && !zxv_is_closure(fn) &&
      zxv_index(byte_receivers, fn, 0) < 0) {
    zxv_append(byte_receivers, fn);
  }
  return undefined();
}

/* Non-string arguments retain the ordinary foreign-call convention. */
#define LEAVING(fn, value)                                                             \
  (((int)zxv_value_type(value) == T_STRING && zxv_is_bytes(value) &&                   \
    zxv_index(byte_receivers, fn, 0) < 0) ||                                           \
           (int)zxv_value_type(value) == T_FUNCTION                                    \
       ? foreign_value(value)                                                          \
       : (value))

/* What a callee does with its arguments: Lua and library functions keep
 * Lua's own values, functions of other languages get converted ones, and
 * declared parameters also check them. */
enum { KEEPS_VALUES, CONVERTS_VALUES, DECLARES_VALUES };

static int callee_kind(zx_value function) {
  /* Library functions are closures that declare no parameters. */
  if (!zxv_is_closure(function)) {
    return CONVERTS_VALUES;
  }
  unsigned at = (unsigned)((uint64_t)zxv_value_id(function) & (LIBRARY_SEEN - 1));
  if (zxv_same(lua_slot(library_seen, at), function) || lua_is_function(function)) {
    return KEEPS_VALUES;
  }
  if (zxv_parameter_type(function, zxv_number(0)) >= 0.0) {
    return DECLARES_VALUES;
  }
  if (zxv_same(zxv_get(function, zxv_string(LUA_ITERATOR)), zxv_boolean(1))) {
    return KEEPS_VALUES;
  }
  if (!level_library_function(function)) {
    return CONVERTS_VALUES;
  }
  lua_store(library_seen, at, function);
  return KEEPS_VALUES;
}

/* ZX parameters typed as arrays or records receive a copy of a Lua table:
 * its sequence 1..#t as a zero-based array, or its string keys. */
static zx_value table_array(zx_value table) {
  double count = zxv_table_length(table);
  unsigned length = count > 0.0 ? (unsigned)count : 0;
  zx_value *items = malloc((length ? length : 1) * sizeof *items);
  for (unsigned i = 0; i < length; i++) {
    items[i] = foreign_value(zxv_table_get(table, zxv_number((double)i + 1.0)));
  }
  zx_value array = zxv_array_from(items, length);
  free(items);
  return array;
}

/* A place in a record's order holds the length of a key above the key's index.
 * Shorter keys come first, then the characters decide, so a general name such as
 * margin precedes marginTop. */
static int place_before(const zx_value *keys, uint64_t a, uint64_t b) {
  if ((a ^ b) >> 32) {
    return a < b;
  }
  return zxv_less_equal(keys[(unsigned)a], keys[(unsigned)b]);
}

/* Sorts COUNT places and returns the half of PLACES that holds the result. The
 * other half, ROOM places further, is the space to merge in. */
static uint64_t *sort_places(const zx_value *keys, uint64_t *places, unsigned count,
                             unsigned room) {
  enum { RUN = 16 };

  for (unsigned start = 0; start < count; start += RUN) {
    unsigned end = count - start < RUN ? count : start + RUN;
    for (unsigned i = start + 1; i < end; i++) {
      uint64_t moving = places[i];
      unsigned at = i;
      for (; at > start && place_before(keys, moving, places[at - 1]); at--) {
        places[at] = places[at - 1];
      }
      places[at] = moving;
    }
  }
  uint64_t *from = places, *to = places + room;
  for (unsigned width = RUN; width < count; width *= 2) {
    for (unsigned start = 0; start < count; start += 2 * width) {
      unsigned middle = count - start < width ? count : start + width;
      unsigned end = count - middle < width ? count : middle + width;
      unsigned a = start, b = middle;
      for (unsigned i = start; i < end; i++) {
        int left = a < middle && (b == end || place_before(keys, from[a], from[b]));
        to[i] = from[left ? a++ : b++];
      }
    }
    uint64_t *sorted = to;
    to = from;
    from = sorted;
  }
  return from;
}

/* The string keys of TABLE in a fixed order. A table keeps no order of its own,
 * and languages that list a record's keys would see its hash order. */
static zx_value table_record(zx_value table) {
  zx_value record = zxv_object(), key = undefined();
  unsigned count = 0, room = 16;
  /* Each key with its value behind it, ROOM entries further. */
  zx_value *entries = malloc(2 * room * sizeof *entries);
  uint64_t *places = malloc(2 * room * sizeof *places);
  for (;;) {
    zx_value entry = zxv_table_entry(table, key);
    if (is_nothing(entry)) {
      break;
    }
    key = zxv_get(entry, zxv_number(0.0));
    if (!is_kind(key, T_STRING)) {
      continue;
    }
    if (count == room) {
      entries = realloc(entries, 4 * room * sizeof *entries);
      places = realloc(places, 4 * room * sizeof *places);
      for (unsigned i = 0; i < room; i++) {
        entries[2 * room + i] = entries[room + i];
      }
      room *= 2;
    }
    zx_value text = zxv_as_text(key);
    entries[count] = text;
    entries[room + count] = zxv_get(entry, zxv_number(1.0));
    places[count] = (uint64_t)zxv_length(text) << 32 | count;
    count++;
  }
  const uint64_t *sorted = sort_places(entries, places, count, room);
  for (unsigned i = 0; i < count; i++) {
    unsigned at = (unsigned)sorted[i];
    zxv_set(record, entries[at], foreign_value(entries[room + at]));
  }
  free(entries);
  free(places);
  return record;
}

/* The body of a call: callable checks through __call chains, declared
 * parameter conversions, then the dispatch. Receiver dispatch follows the
 * ZX convention for host functions and keeps self as the first argument
 * for closures. Takes ownership of the caller's mutable argument buffer
 * and returns the raw result, packs included. */
static zx_value call_target(zx_value fn, zx_value **arguments, unsigned *length) {
  zx_value *items = *arguments;
  unsigned count = *length;
  for (int depth = 0; !is_kind(fn, T_FUNCTION); depth++) {
    zx_value handler = metamethod(fn, "__call");
    if (is_nothing(handler) || depth > 100) {
      free(items);
      char what[256];
      describe(undefined(), fn, what);
      return operation_error("attempt to call ", what, "", "");
    }
    zx_value *shifted = malloc((count + 1) * sizeof *shifted);
    shifted[0] = fn;
    for (unsigned i = 0; i < count; i++) {
      shifted[i + 1] = items[i];
    }
    free(items);
    items = shifted;
    count++;
    fn = handler;
  }
  *arguments = items;
  *length = count;
  return fn;
}

/* The dispatch alone. */
static zx_value call_target_values(zx_value fn, zx_value *items, unsigned count,
                                   int receiver) {
  if (receiver && !zxv_is_closure(fn)) {
    /* Natives take the receiver through the explicit receiver primitive:
     * the runtime hands it to the callee as the first argument and argument
     * checks report it as self. Closures read self as a plain parameter. */
    zx_value self = items[0];
    zx_value rest = zxv_array_from(count ? items + 1 : items, count ? count - 1 : 0);
    free(items);
    return zxv_call_receiver(fn, self, rest);
  }
  zx_value arguments = zxv_array_from(items, count);
  free(items);
  return zxv_invoke_values(fn, arguments);
}

/* Returned text becomes bytes where Lua first needs them. */
static zx_value native_result(zx_value result) {
  return is_kind(result, T_FUNCTION) ? native_value(result) : result;
}

/* What FN returned. Native code can return several values, and each function
 * among them comes back as the program's own. */
static zx_value native_results(zx_value fn, zx_value result) {
  if (!zxv_is_closure(fn) && zxv_is_pack(result)) {
    unsigned count = (unsigned)zxv_length(result);
    for (unsigned i = 0; i < count; i++) {
      zx_value item = lua_slot(result, i);
      if ((int)zxv_value_type(item) == T_FUNCTION) {
        lua_store(result, i, native_value(item));
      }
    }
  }
  return native_result(result);
}

/* Calls a function of another language. */
static zx_value call_foreign(zx_value fn, zx_value *items, unsigned count,
                             int receiver) {
  for (unsigned i = 0; i < count; i++) {
    items[i] = LEAVING(fn, items[i]);
  }
  if (zxv_is_closure(fn)) {
    /* Only declared parameters request conversions. Argument packs, dynamic
     * values and any extra arguments retain their original representation. */
    for (unsigned i = 0; i < count; i++) {
      double parameter = zxv_parameter_type(fn, zxv_number((double)i));
      if (parameter < 0.0) {
        break;
      }
      if (parameter == 3.0 /* ZX_STRING */) {
        if (is_kind(items[i], T_STRING) && zxv_is_bytes(items[i])) {
          free(items);
          char digits[40];
          format_unsigned((uint32_t)i + 1u, digits);
          return operation_error("argument #", digits, " is not valid UTF-8 text", "");
        }
      } else if (is_kind(items[i], T_TABLE)) {
        if (parameter == 4.0 /* ZX_ARRAY */) {
          items[i] = table_array(items[i]);
        } else if (parameter == 5.0 /* ZX_OBJECT */) {
          items[i] = table_record(items[i]);
        }
      }
    }
  }
  return native_results(fn, call_target_values(fn, items, count, receiver));
}

static zx_value call(zx_value fn, zx_value *items, unsigned count, int receiver) {
  fn = call_target(fn, &items, &count);
  if (!count || callee_kind(fn) == KEEPS_VALUES) {
    return native_results(fn, call_target_values(fn, items, count, receiver));
  }
  return call_foreign(fn, items, count, receiver);
}

static zx_value call_indirect(zx_value arguments, int keep, int tail) {
  List list = list_of(arguments);
  if (list_total(list) < 1) {
    return operation_error("attempt to call a ", "value", "", "");
  }
  zx_value fn = list_item(arguments, list, 0);
  /* A named call of a value that cannot be called names it, as Lua does:
     "attempt to call local 'f' (a nil value)". A tail call checks before its
     request leaves the source line. */
  if (!is_kind(fn, T_FUNCTION)) {
    zx_value name = list_total(list) > 1 ? list_item(arguments, list, 1) : undefined();
    zx_value handler = metamethod(fn, "__call");
    if (!is_nothing(handler)) {
      /* Callable through a metamethod: perform the call below. */
    } else if (!is_nothing(name) && zxv_length(name) != 0.0) {
      char what[256];
      describe(name, fn, what);
      return operation_error("attempt to call ", what, "", "");
    }
  }
  unsigned count = list_total(list) > 2 ? list_total(list) - 2 : 0;
  zx_value *items = malloc((count ? count : 1) * sizeof *items);
  for (unsigned i = 0; i < count; i++) {
    items[i] = list_item(arguments, list, i + 2);
  }
  zx_value result;
  SITE(fn, list_total(list) > 1 ? list_item(arguments, list, 1) : undefined(), 0);
  if (tail && is_kind(fn, T_FUNCTION) && !level_lua_function(fn)) {
    /* Lua keeps the caller's frame when the callee is a C function. */
    result = call(fn, items, count, 0);
    return result;
  }
  result = call(fn, items, count, 0);
  return keep ? result : first(result);
}

/* Bind the result policy once. The callback can then handle the call without
 * an extra forwarding frame. Tail requests also preserve all results. */
enum { CALL_FIRST, CALL_ALL, CALL_TAIL };

/* The direct calls below use the engine call instruction once. Only an
 * array can carry a tail request or a result pack. Keep scalar results in
 * the calling frame and resolve requests before selecting a single result. */
static zx_value array_result(zx_value result, int policy) {
  result = lua_finish_call(result);
  return policy == CALL_FIRST ? first(result) : result;
}

/* The entries receive [fn, name_text, arguments...]. A short direct call
 * can read its fixed arguments from that array. Only the last expression
 * can expand to multiple values. Keep coercion and __call in call_indirect. */
static zx_value call_entry(zx_value mode, zx_value arguments) {
  int policy = (int)zxv_as_number(mode);
  int keep = policy != CALL_FIRST;
  int tail = policy == CALL_TAIL;
  double length = zxv_length(arguments);
  zx_value fn = zxv_get(arguments, zxv_number(0));
  if (!is_kind(fn, T_FUNCTION)) {
    return call_indirect(arguments, keep, tail);
  }
  if (callee_kind(fn) != KEEPS_VALUES) {
    /* Native code calls a Lua function through the wrapper it was given. Only
     * the function itself returns every result. */
    zx_value origin = native_value(fn);
    if (!zxv_same(origin, fn)) {
      lua_store(arguments, 0, origin);
      fn = origin;
    }
  }
  if (!(length >= 2.0 && length <= 6.0)) {
    return call_indirect(arguments, keep, tail);
  }
  unsigned fixed = (unsigned)length - 2;
  unsigned count = fixed;
  zx_value pack = undefined();
  if (fixed) {
    zx_value last = zxv_get(arguments, zxv_number(length - 1.0));
    if (is_kind(last, T_ARRAY) && zxv_is_pack(last)) {
      double extra = zxv_length(last);
      if (!(extra >= 0.0 && extra <= 4.0)) {
        return call_indirect(arguments, keep, tail);
      }
      pack = last;
      fixed--;
      count = fixed + (unsigned)extra;
    }
  }
  if (count > 4 || (count && callee_kind(fn) != KEEPS_VALUES)) {
    return call_indirect(arguments, keep, tail);
  }
  SITE(fn, zxv_get(arguments, zxv_number(1)), 0);
  zx_value result;
  if (count == 0) {
    result = zxv_invoke(fn);
  } else {
    zx_value a =
        fixed ? zxv_get(arguments, zxv_number(2)) : zxv_get(pack, zxv_number(0));
    if (is_kind(a, T_NULL)) {
      a = undefined();
    }
    if (count == 1) {
      result = zxv_invoke(fn, a);
    } else {
      zx_value b = fixed > 1 ? zxv_get(arguments, zxv_number(3))
                             : zxv_get(pack, zxv_number(1 - fixed));
      if (is_kind(b, T_NULL)) {
        b = undefined();
      }
      if (count == 2) {
        result = zxv_invoke(fn, a, b);
      } else {
        zx_value c = fixed > 2 ? zxv_get(arguments, zxv_number(4))
                               : zxv_get(pack, zxv_number(2 - fixed));
        if (is_kind(c, T_NULL)) {
          c = undefined();
        }
        if (count == 3) {
          result = zxv_invoke(fn, a, b, c);
        } else {
          zx_value d = fixed > 3 ? zxv_get(arguments, zxv_number(5))
                                 : zxv_get(pack, zxv_number(3 - fixed));
          if (is_kind(d, T_NULL)) {
            d = undefined();
          }
          result = zxv_invoke(fn, a, b, c, d);
        }
      }
    }
  }
  return (int)zxv_value_type(result) == T_ARRAY
             ? array_result(zxv_is_closure(fn) ? result : native_results(fn, result),
                            policy)
         : (int)zxv_value_type(result) == T_FUNCTION ? native_value(result)
                                                     : result;
}

/* Builds a module tail request, followed by the module call boundary. The
 * entry's name at index one is not an argument. */
static zx_value tail_body(zx_value arguments) {
  List list = list_of(arguments);
  if (list_total(list) < 1) {
    return operation_error("attempt to call a ", "value", "", "");
  }
  zx_value fn = list_item(arguments, list, 0);
  unsigned count = list_total(list) > 2 ? list_total(list) - 2 : 0;
  zx_value *items = malloc((count ? count : 1) * sizeof *items);
  for (unsigned i = 0; i < count; i++) {
    items[i] = list_item(arguments, list, i + 2);
  }
  fn = call_target(fn, &items, &count);
  /* A library closure can raise an argument error before returning. */
  SITE(fn, list_total(list) > 1 ? list_item(arguments, list, 1) : undefined(), 0);
  if (!lua_is_function(fn)) {
    return call(fn, items, count, 0);
  }
  zx_value span = zxv_array_from(items, count);
  free(items);
  return zxv_tail_request(fn, span);
}

static zx_value tail_entry(zx_value context, zx_value arguments) {
  (void)context;
  zx_value fn = zxv_get(arguments, zxv_number(0.0));
  /* C functions keep the caller's frame, and an invalid named call is
   * reported while its caller still owns the source line. */
  if (is_kind(fn, T_FUNCTION) && (!zxv_is_closure(fn) || level_library_function(fn))) {
    return call_entry(zxv_number(CALL_TAIL), arguments);
  }
  if (!is_kind(fn, T_FUNCTION)) {
    zx_value name = zxv_get(arguments, zxv_number(1.0));
    if (!is_nothing(name) && zxv_length(name) != 0.0 &&
        is_nothing(metamethod(fn, "__call"))) {
      return call_entry(zxv_number(CALL_TAIL), arguments);
    }
  }
  return tail_body(arguments);
}

/* The result pack of every function that returns nothing. */
static zx_value no_values;

/* A Lua function's array result: follow tail requests, then apply the
 * caller's policy (0 first, 1 all). */
static zx_value result_entry(zx_value code, zx_value result, zx_value name) {
  unsigned value = (unsigned)zxv_as_number(code);
  /* Most functions called as statements return nothing. */
  if (zxv_same(result, no_values)) {
    return value & 1u ? result : undefined();
  }
  if (zxv_length(result) == (double)LUA_TAIL_LENGTH) {
    /* A direct library function can ask for its checked version, whose
     * argument errors name this call. */
    SITE(lua_slot(result, 1), name, (int)(value >> 1));
  }
  return array_result(result, (int)(value & 1u));
}

/* The array a variadic call entry receives: [head, name_text, arguments...]. */
static zx_value fixed_list(zx_value head, zx_value name, zx_value a, zx_value b,
                           zx_value c, unsigned count) {
  return count == 0   ? zxv_list(head, name)
         : count == 1 ? zxv_list(head, name, a)
         : count == 2 ? zxv_list(head, name, a, b)
                      : zxv_list(head, name, a, b, c);
}

/* An argument as a callee of KIND takes it. Numbers and booleans never change,
 * so only the other values pay for a call. */
static zx_value argument_for(zx_value fn, zx_value value, int kind) {
  if (is_kind(value, T_NULL)) {
    return undefined();
  }
  return kind == CONVERTS_VALUES ? LEAVING(fn, value) : value;
}

#define ARGUMENT_FOR(fn, value, kind)                                                  \
  (zxv_value_type(value) > (double)T_BOOLEAN ? argument_for(fn, value, kind) : (value))

/* What the caller of FN gets from its RESULT under POLICY. */
static zx_value call_results(zx_value fn, zx_value result, int policy) {
  double type = zxv_value_type(result);
  if (type <= (double)T_BOOLEAN) {
    return result;
  }
  return type == (double)T_ARRAY
             ? array_result(zxv_is_closure(fn) ? result : native_results(fn, result),
                            policy)
         : type == (double)T_FUNCTION ? native_value(result)
                                      : result;
}

/* The fixed entries take a call with at most three arguments, none of which
 * can expand to several values, as positional parameters: no argument array
 * is built. CODE is the result policy times four plus the argument count;
 * unused parameters are nil. The short path is the variadic entry's own, and
 * every other call takes the variadic path with the same argument list. */
static zx_value call_fixed(zx_value code, zx_value fn, zx_value name, zx_value a,
                           zx_value b, zx_value c) {
  unsigned value = (unsigned)zxv_as_number(code);
  int policy = (int)(value >> 2);
  unsigned count = value & 3u;
  if (!is_kind(fn, T_FUNCTION)) {
    return call_entry(zxv_number(policy), fixed_list(fn, name, a, b, c, count));
  }
  if (!count) {
    SITE(fn, name, 0);
    return call_results(fn, zxv_invoke(fn), policy);
  }
  zx_value last = count == 1 ? a : count == 2 ? b : c;
  if (zxv_value_type(last) == (double)T_ARRAY && zxv_is_pack(last)) {
    return call_entry(zxv_number(policy), fixed_list(fn, name, a, b, c, count));
  }
  int kind = zxv_is_closure(fn) ? callee_kind(fn) : CONVERTS_VALUES;
  a = ARGUMENT_FOR(fn, a, kind);
  if (count > 1) {
    b = ARGUMENT_FOR(fn, b, kind);
    if (count > 2) {
      c = ARGUMENT_FOR(fn, c, kind);
    }
  }
  SITE(fn, name, 0);
  if (kind == DECLARES_VALUES) {
    zx_value *items = malloc(3 * sizeof *items);
    items[0] = a;
    items[1] = b;
    items[2] = c;
    zx_value foreign = call_foreign(fn, items, count, 0);
    return policy == CALL_FIRST ? first(foreign) : foreign;
  }
  zx_value result = count == 1   ? zxv_invoke(fn, a)
                    : count == 2 ? zxv_invoke(fn, a, b)
                                 : zxv_invoke(fn, a, b, c);
  return call_results(fn, result, policy);
}

/* A call with four to eight arguments, none of which can expand. CODE is the
 * result policy times sixteen plus the argument count. */
static zx_value call_many(zx_value code, zx_value fn, zx_value name, zx_value a,
                          zx_value b, zx_value c, zx_value d, zx_value e, zx_value f,
                          zx_value g, zx_value h) {
  unsigned value = (unsigned)zxv_as_number(code);
  int policy = (int)(value >> 4);
  unsigned count = value & 15u;
  int kind = !is_kind(fn, T_FUNCTION) ? DECLARES_VALUES
             : zxv_is_closure(fn)     ? callee_kind(fn)
                                      : CONVERTS_VALUES;
  if (kind == DECLARES_VALUES) {
    zx_value list = zxv_list(fn, name, a, b, c, d);
    zx_value rest = zxv_list(e, f, g, h);
    for (unsigned i = 4; i < count; i++) {
      lua_store(list, i + 2, lua_slot(rest, i - 4));
    }
    return call_entry(zxv_number(policy), list);
  }
  a = ARGUMENT_FOR(fn, a, kind);
  b = ARGUMENT_FOR(fn, b, kind);
  c = ARGUMENT_FOR(fn, c, kind);
  d = ARGUMENT_FOR(fn, d, kind);
  SITE(fn, name, 0);
  zx_value result;
  if (count == 4) {
    result = zxv_invoke(fn, a, b, c, d);
  } else {
    e = ARGUMENT_FOR(fn, e, kind);
    if (count == 5) {
      result = zxv_invoke(fn, a, b, c, d, e);
    } else {
      f = ARGUMENT_FOR(fn, f, kind);
      g = ARGUMENT_FOR(fn, g, kind);
      h = ARGUMENT_FOR(fn, h, kind);
      result = count == 6   ? zxv_invoke(fn, a, b, c, d, e, f)
               : count == 7 ? zxv_invoke(fn, a, b, c, d, e, f, g)
                            : zxv_invoke(fn, a, b, c, d, e, f, g, h);
    }
  }
  return call_results(fn, result, policy);
}

/* The project files a program can load by name. The compiler adds each under a key
 * made from its contents, so changed or generated text never finds an old file. MAKE
 * returns a new main chunk for an environment. */
static zx_value chunk_makers;

static zx_value chunk_add(zx_value key, zx_value make) {
  if (is_nothing(chunk_makers)) {
    chunk_makers = zxv_object();
  }
  zxv_set(chunk_makers, key, make);
  return undefined();
}

static zx_value chunk_new(zx_value key, zx_value environment) {
  zx_value make =
      is_nothing(chunk_makers) ? undefined() : zxv_get(chunk_makers, zxv_as_text(key));
  return is_kind(make, T_FUNCTION) ? zxv_invoke(make, environment) : undefined();
}

/* require in a loadable file, for a file that nothing else runs: run it on the first
 * call and keep its value under MODULE, its number in this image. */
static zx_value chunk_values;

static zx_value chunk_require(zx_value module, zx_value key, zx_value environment) {
  if (is_nothing(chunk_values)) {
    chunk_values = zxv_object();
  }
  zx_value at = zxv_as_text(module), value = zxv_get(chunk_values, at);
  if (is_kind(value, T_NULL)) {
    return operation_error("loop or previous error loading module", "", "", "");
  }
  if (is_nothing(value)) {
    zxv_set(chunk_values, at, zxv_null());
    value = call_fixed(zxv_number(0), chunk_new(key, environment), undefined(),
                       undefined(), undefined(), undefined());
    if (is_nothing(value)) {
      value = zxv_boolean(1);
    }
    zxv_set(chunk_values, at, value);
  }
  return value;
}

/* Generic loops ------------------------------------------------------------*/

/* The base library's next and the step of its ipairs. */
static zx_value loop_next_function, loop_index_function;

/* The results of the latest step. A loop reads them before its body runs, so one
 * place is enough for all loops. A step done here has at most two results, and
 * loop_results is the second one. */
static zx_value loop_results;
static int loop_known;

/* Where the latest key of a traversal was, to go on from there. */
static unsigned loop_slot;

static zx_value loop_function(zx_value which, zx_value function) {
  if (zxv_as_number(which) == 0.0) {
    loop_next_function = function;
  } else {
    loop_index_function = function;
  }
  return undefined();
}

/* The entry after KEY as next finds it, or no value at the end. A key that is not
 * in the table leaves loop_known 0. */
static zx_value loop_entry(zx_value table, zx_value key) {
  zx_value dense = lua_slot(table, 1), keys = lua_slot(table, 2);
  unsigned length = (unsigned)zxv_length(dense), capacity = (unsigned)zxv_length(keys);
  unsigned at = 0;
  loop_known = 0;
  if (!lua_absent(key)) {
    double index = (int)zxv_value_type(key) == T_NUMBER ? zxv_as_number(key) : -1.0;
    if (lua_index_in_range(index, (double)length)) {
      at = (unsigned)index;
    } else {
      unsigned slot = loop_slot;
      if (slot >= capacity || !zxv_same(lua_slot(keys, slot), key)) {
        slot = lua_hash_slot(keys, key, lua_key_hash(key));
        if (slot >= capacity || lua_absent(lua_slot(keys, slot))) {
          return undefined();
        }
      }
      at = length + slot + 1;
    }
  }
  loop_known = 1;
  for (; at < length; at++) {
    zx_value item = lua_slot(dense, at);
    if (!lua_absent(item)) {
      loop_results = item;
      return zxv_number((double)at + 1.0);
    }
  }
  zx_value values = lua_slot(table, 3);
  for (at -= length; at < capacity; at++) {
    zx_value next_key = lua_slot(keys, at);
    if (!lua_absent(next_key)) {
      zx_value item = lua_slot(values, at);
      if (!lua_absent(item)) {
        loop_slot = at;
        loop_results = item;
        return next_key;
      }
    }
  }
  loop_results = undefined();
  return undefined();
}

/* One step of "for ... in": the first result of FUNCTION(STATE, CONTROL). Plain
 * tables under the library's own next and ipairs need no call and no result pack.
 * Any other iterator is called like every function. */
static zx_value loop_next(zx_value function, zx_value state, zx_value control) {
  if (lua_is_table(state)) {
    if (zxv_same(function, loop_index_function) &&
        (int)zxv_value_type(control) == T_NUMBER) {
      double index = zxv_as_number(control) + 1.0;
      if (index >= 1.0 && index < 2147483647.0 && floor(index) == index) {
        zx_value dense = lua_slot(state, 1), at = zxv_number(index);
        zx_value value = lua_dense_contains(dense, index)
                             ? lua_slot(dense, (unsigned)index - 1)
                             : zxv_table_get(state, at);
        int absent = lua_absent(value);
        loop_known = 1;
        loop_results = absent ? undefined() : value;
        return absent ? undefined() : at;
      }
    } else if (zxv_same(function, loop_next_function)) {
      zx_value key = loop_entry(state, key_of(control));
      if (loop_known) {
        return key;
      }
    }
  }
  zx_value results = call_fixed(zxv_number(CALL_ALL * 4.0 + 2.0), function, undefined(),
                                state, control, undefined());
  loop_known = 0;
  zx_value first = select_entry(results, zxv_number(0.0));
  int absent = lua_absent(first);
  loop_results = absent ? undefined() : results;
  return absent ? undefined() : first;
}

/* Another result of that step, for the loop variable at INDEX. */
static zx_value loop_value(zx_value index) {
  if (loop_known) {
    return zxv_as_number(index) == 1.0 ? loop_results : undefined();
  }
  return select_entry(loop_results, index);
}

/* A tail call with at most three single arguments. A Lua callee's request
 * reuses one array: the caller consumes it before anything else can run. */
static zx_value tail_request;

/* A list of the library function last met by a tail call. Generated code calls
 * that one directly. It starts with a value that no call can name. */
static zx_value tail_library;

static zx_value tail_fixed(zx_value count, zx_value fn, zx_value name, zx_value a,
                           zx_value b, zx_value c) {
  double total = zxv_as_number(count);
  zx_value last = total == 1.0 ? a : total == 2.0 ? b : c;
  if (is_kind(fn, T_FUNCTION) && !level_lua_function(fn)) {
    if (lua_is_function(fn)) {
      lua_store(tail_library, 0, fn);
    }
    /* Lua keeps the caller's frame when the callee is a C function. */
    return call_fixed(zxv_number(CALL_ALL * 4.0 + total), fn, name, a, b, c);
  }
  if (!lua_is_function(fn) ||
      (total > 0.0 && is_kind(last, T_ARRAY) && zxv_is_pack(last))) {
    return tail_entry(undefined(),
                      fixed_list(fn, name, a, b, c, (unsigned)zxv_as_number(count)));
  }
  if (!is_kind(tail_request, T_ARRAY)) {
    tail_request = zxv_array();
    lua_store(tail_request, LUA_TAIL_LENGTH - 1, undefined());
    lua_store(tail_request, 0, zxv_number(LUA_TAIL_BRAND));
  }
  lua_store(tail_request, 1, fn);
  lua_store(tail_request, 2, count);
  lua_store(tail_request, 3, a);
  lua_store(tail_request, 4, b);
  lua_store(tail_request, 5, c);
  lua_store(tail_request, 6, name);
  return tail_request;
}

/* A method call after its lookup. ITEMS holds self and then the arguments;
   the call takes ownership of it. */
static zx_value method_call(int policy, zx_value fn, zx_value name, zx_value *items,
                            unsigned count) {
  int keep = policy != CALL_FIRST;
  int tail = policy == CALL_TAIL;
  SITE(fn, name, 1);
  zx_value result;
  if (tail && is_kind(fn, T_FUNCTION) && !level_lua_function(fn)) {
    result = call(fn, items, count, 1);
    return result;
  }
  if (tail) {
    if (!is_kind(fn, T_FUNCTION) && is_nothing(metamethod(fn, "__call"))) {
      char what[256];
      describe(name, fn, what);
      free(items);
      return operation_error("attempt to call ", what, "", "");
    }
    /* tail_request prepends fn. The first argument must still be self. */
    zx_value span = zxv_array_from(items, count);
    free(items);
    return zxv_tail_request(fn, span);
  }
  result = call(fn, items, count, 1);
  return keep ? result : first(result);
}

static zx_value method_missing(zx_value name) {
  char text[200];
  copy_chars(name, text, sizeof text);
  return operation_error("attempt to call method '", text, "' (a nil", " value)");
}

/* A method of a list or view of another language, which gets its value separately. */
static zx_value method_value(zx_value object, zx_value name) {
  int type = (int)zxv_value_type(object);
  if ((type == T_ARRAY || type == T_USERDATA) && is_kind(name, T_STRING) &&
      is_kind(zxv_sequence_length(object), T_NUMBER)) {
    return native_result(zxv_get(object, zxv_as_text(name)));
  }
  return index_value(object, name);
}

/* Method entries receive [object, name_text, arguments...]. The method is
 * looked up on the object; self leads the argument list. */
static zx_value method_entry(zx_value mode, zx_value arguments) {
  int policy = (int)zxv_as_number(mode);
  List list = list_of(arguments);
  if (list_total(list) < 2) {
    return operation_error("attempt to call a ", "value", "", "");
  }
  zx_value object = list_item(arguments, list, 0);
  zx_value name = list_item(arguments, list, 1);
  zx_value fn = method_value(object, name);
  if (is_nothing(fn)) {
    return method_missing(name);
  }
  unsigned count = list_total(list) > 2 ? list_total(list) - 2 : 0;
  zx_value *items = malloc((count + 1) * sizeof *items);
  items[0] = object;
  for (unsigned i = 0; i < count; i++) {
    items[i + 1] = list_item(arguments, list, i + 2);
  }
  return method_call(policy, fn, name, items, count + 1);
}

/* The fixed form of the method entries, like call_fixed. The method is looked
 * up once. A closure without declared parameter conversions takes self and
 * up to two arguments directly. Native methods use a receiver and a short
 * argument list. Other callees use the variadic path. */
static zx_value method_run(int policy, unsigned count, zx_value object, zx_value name,
                           zx_value fn, zx_value a, zx_value b, zx_value c) {
  if (is_nothing(fn)) {
    return method_missing(name);
  }
  /* A native method already has a resolved target. Build just the final
   * argument span, retaining the explicit receiver and the same conversions
   * as call_foreign. Keep argument evaluation and conversion in source order. */
  if ((int)zxv_value_type(fn) == T_FUNCTION && !zxv_is_closure(fn)) {
    SITE(fn, name, 1);
    object = LEAVING(fn, object);
    if (count > 0) {
      a = LEAVING(fn, a);
    }
    if (count > 1) {
      b = LEAVING(fn, b);
    }
    if (count > 2) {
      c = LEAVING(fn, c);
    }
    zx_value rest = count == 0   ? zxv_array()
                    : count == 1 ? zxv_list(a)
                    : count == 2 ? zxv_list(a, b)
                                 : zxv_list(a, b, c);
    zx_value result = native_results(fn, zxv_call_receiver(fn, object, rest));
    return policy == CALL_FIRST ? first(result) : result;
  }
  if (count < 3 && (int)zxv_value_type(fn) == T_FUNCTION && zxv_is_closure(fn) &&
      callee_kind(fn) == KEEPS_VALUES) {
    SITE(fn, name, 1);
    zx_value result = count == 0   ? zxv_invoke(fn, object)
                      : count == 1 ? zxv_invoke(fn, object, a)
                                   : zxv_invoke(fn, object, a, b);
    return (int)zxv_value_type(result) == T_ARRAY ? array_result(result, policy)
                                                  : result;
  }
  zx_value *items = malloc(4 * sizeof *items);
  items[0] = object;
  items[1] = a;
  items[2] = b;
  items[3] = c;
  return method_call(policy, fn, name, items, count + 1);
}

static zx_value method_fixed(zx_value code, zx_value object, zx_value name, zx_value a,
                             zx_value b, zx_value c) {
  unsigned value = (unsigned)zxv_as_number(code);
  int policy = (int)(value >> 2);
  unsigned count = value & 3u;
  zx_value last = count == 1 ? a : count == 2 ? b : c;
  if (count && is_kind(last, T_ARRAY) && zxv_is_pack(last)) {
    return method_entry(zxv_number(policy), fixed_list(object, name, a, b, c, count));
  }
  zx_value fn = method_value(object, name);
  return method_run(policy, count, object, name, fn, a, b, c);
}

/* Indexing ----------------------------------------------------------------*/

/* `list.push` as a function: like every Lua method, it takes its list first. */
static zx_value member_method(zx_value name, zx_value arguments) {
  zx_value self = zxv_get(arguments, zxv_number(0.0));
  int type = (int)zxv_value_type(self);
  zx_value method = undefined();
  if (type == T_ARRAY || type == T_USERDATA) {
    method = zxv_get(self, name);
  }
  if (!is_kind(method, T_FUNCTION)) {
    char text[100];
    copy_chars(name, text, sizeof text);
    return operation_error("call ", text, " with a colon, as in value:", text);
  }
  unsigned count = (unsigned)zxv_length(arguments) - 1;
  zx_value *items = malloc((count ? count : 1) * sizeof *items);
  for (unsigned i = 0; i < count; i++) {
    items[i] = zxv_get(arguments, zxv_number((double)i + 1.0));
  }
  zx_value rest = zxv_array_from(items, count);
  free(items);
  return zxv_call_receiver(method, self, rest);
}

static zx_value sequence_item(zx_value object, zx_value key, double length) {
  double number = zxv_as_number(key);
  if (!is_kind(key, T_NUMBER) || floor(number) != number || number < 1.0 ||
      number > length) {
    return undefined();
  }
  return native_result(zxv_get(object, zxv_number(number - 1.0)));
}

/* ZX prototype methods use a receiver, so indexing a promise wraps each
 * function-typed member for Lua calls. */
static zx_value promise_method(zx_value method, zx_value arguments) {
  double count = zxv_length(arguments);
  unsigned length = count > 0.0 ? (unsigned)count : 0;
  zx_value receiver = length ? zxv_get(arguments, zxv_number(0.0)) : undefined();
  unsigned rest = length ? length - 1 : 0;
  zx_value *items = malloc((rest ? rest : 1) * sizeof *items);
  for (unsigned i = 0; i < rest; i++) {
    items[i] = zxv_get(arguments, zxv_number((double)i + 1.0));
  }
  if (zxv_is_closure(method)) {
    /* Lua colon semantics for a closure member: the receiver leads the
     * argument list; the neutral primitive keeps it separate instead. */
    zx_value *prepended = malloc((rest + 1) * sizeof *prepended);
    prepended[0] = receiver;
    for (unsigned i = 0; i < rest; i++) {
      prepended[i + 1] = items[i];
    }
    free(items);
    zx_value packed = zxv_array_from(prepended, rest + 1);
    free(prepended);
    return zxv_invoke_values(method, packed);
  }
  zx_value span = zxv_array_from(items, rest);
  free(items);
  return zxv_call_receiver(method, receiver, span);
}

/* What every function has in other languages. These are no Lua fields, unless a
 * program or a class gave the function its own. */
static int function_common(zx_value key) {
  static const char *const names[] = {"name", "length", "prototype", "constructor",
                                      "call", "apply",  "bind",      "toString"};
  char text[16];
  if (zxv_length(key) >= sizeof text) {
    return 0;
  }
  copy_chars(key, text, sizeof text);
  for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++) {
    if (!strcmp(text, names[i])) {
      return 1;
    }
  }
  return 0;
}

/* A field of a function, as other languages read it: a static member of a class
 * or built-in type, or one that a program set. */
static zx_value function_field(zx_value function, zx_value key) {
  zx_value field = zxv_get(function, key);
  if (is_nothing(field) || !function_common(key)) {
    return native_result(field);
  }
  zx_value keys = zxv_keys(function);
  unsigned count = (unsigned)zxv_length(keys);
  for (unsigned i = 0; i < count; i++) {
    if (zxv_same(lua_slot(keys, i), key)) {
      return native_result(field);
    }
  }
  return undefined();
}

static zx_value index_value(zx_value object, zx_value key) {
  return index_entry(object, key, undefined());
}

/* Keep the diagnostic buffer out of ordinary table reads. */
static zx_value index_error(zx_value name, zx_value object) {
  char what[256];
  describe(name, object, what);
  return operation_error("attempt to index ", what, "", "");
}

/* Short text fields repeat across many tables. Keep a bounded set of slot
 * hints, never table references or values. Each hit must match the original
 * text and the current key at that slot, even after a resize or a switch to
 * a different table. Lua byte strings already have their final spelling. */
enum { FIELD_HINTS = 256, SHORT_FIELD = 64, FIELD_WIDTH = 4 };

static zx_value field_hints;

/* ASCII literals have identical text and byte spellings, so the frontend
 * passes a field's hash with its text. Probe the first few slots here: the
 * live key decides every hit, and an unused slot ends the search as it does
 * in lua_hash_slot. Longer chains take the ordinary table path. A separate
 * name for each slot's key lets a caller run the probes without a frame. */
enum { FIELD_HIT, FIELD_UNUSED, FIELD_FAR };

#define FIELD_PROBE(keys, key, mask, slot, found, at, item, next)                      \
  unsigned at = (slot) & (mask);                                                       \
  zx_value item = lua_slot(keys, at);                                                  \
  if (zxv_same(item, key)) {                                                           \
    slot = at;                                                                         \
    found = FIELD_HIT;                                                                 \
  } else if (lua_absent(item)) {                                                       \
    slot = at;                                                                         \
    found = FIELD_UNUSED;                                                              \
  } else {                                                                             \
    next                                                                               \
  }

#define FIELD_SEARCH(keys, key, mask, slot, found)                                     \
  FIELD_PROBE(                                                                         \
      keys, key, mask, slot, found, at0, item0, slot = at0 + 1; FIELD_PROBE(           \
          keys, key, mask, slot, found, at1, item1, slot = at1 + 1;                    \
          FIELD_PROBE(keys, key, mask, slot, found, at2, item2, slot = at2 + 1;        \
                      FIELD_PROBE(keys, key, mask, slot, found, at3, item3, ;))))

static zx_value string_methods(zx_value value) {
  zx_value metatable = zxv_value_meta(value);
  return lua_is_table(metatable) ? raw_field(metatable, zxv_string("__index"))
                                 : undefined();
}

static zx_value index_hash;

/* A field that OBJECT lacks, from the tables its metatables name in __index. Every
 * other kind of __index, and a longer probe, takes the ordinary path from OBJECT. */
static zx_value inherited_field(zx_value object, zx_value key, zx_value name,
                                zx_value hash) {
  zx_value index = zxv_string("__index"), table = object;
  if (is_nothing(index_hash)) {
    index_hash = zxv_number((double)lua_key_hash(zxv_as_bytes(index)));
  }
  for (int depth = 0; depth < 100; depth++) {
    zx_value metatable = lua_slot(table, 4);
    if (is_nothing(metatable)) {
      return undefined();
    }
    if (!lua_is_table(metatable)) {
      break;
    }
    zx_value names = lua_slot(metatable, 2);
    unsigned wide = (unsigned)zxv_length(names) - 1;
    unsigned at = (unsigned)zxv_as_number(index_hash);
    int link = FIELD_FAR;
    {
      FIELD_SEARCH(names, index, wide, at, link)
    }
    if (link == FIELD_FAR) {
      break;
    }
    table = link == FIELD_HIT ? lua_slot(lua_slot(metatable, 3), at) : undefined();
    if (is_nothing(table)) {
      return undefined();
    }
    if (!lua_is_table(table)) {
      break;
    }
    zx_value keys = lua_slot(table, 2);
    unsigned mask = (unsigned)zxv_length(keys) - 1;
    unsigned slot = (unsigned)zxv_as_number(hash);
    int found = FIELD_FAR;
    {
      FIELD_SEARCH(keys, key, mask, slot, found)
    }
    if (found == FIELD_FAR) {
      break;
    }
    if (found == FIELD_HIT) {
      zx_value value = lua_slot(lua_slot(table, 3), slot);
      if (!is_nothing(value)) {
        return value;
      }
    }
  }
  return index_entry(object, key, name);
}

static zx_value ascii_field(zx_value object, zx_value key, zx_value name,
                            zx_value hash) {
  if (!lua_is_table(object)) {
    /* A string's methods are the fields of its metatable's __index table. */
    zx_value methods =
        (int)zxv_value_type(object) == T_STRING ? string_methods(object) : undefined();
    if (!lua_is_table(methods)) {
      return index_entry(object, key, name);
    }
    object = methods;
    name = undefined();
  }
  zx_value keys = lua_slot(object, 2);
  unsigned mask = (unsigned)zxv_length(keys) - 1;
  unsigned slot = (unsigned)zxv_as_number(hash);
  int found = FIELD_FAR;
  FIELD_SEARCH(keys, key, mask, slot, found)
  if (found == FIELD_HIT) {
    zx_value value = lua_slot(lua_slot(object, 3), slot);
    if (!is_nothing(value)) {
      return value;
    }
  } else if (found == FIELD_FAR) {
    return index_entry(object, key, name);
  }
  /* Only a metatable can supply a missing field. */
  if (is_nothing(lua_slot(object, 4))) {
    return undefined();
  }
  return inherited_field(object, key, name, hash);
}

/* The middle unit separates equal-length names with the same prefix and
 * suffix. Only the full text and current table key can establish a hit.
 * Pass a stable text register and a nonzero, bounded length. */
#define field_position(text, length)                                                   \
  (FIELD_WIDTH *                                                                       \
   (((unsigned)(length) * 31u +                                                        \
     (unsigned)zxv_char_code((text), (double)((unsigned)(length) >> 1)) * 17u +        \
     (unsigned)zxv_char_code((text), (length) - 1.0)) &                                \
    (FIELD_HINTS - 1)))

/* Cache the full hash alongside the byte spelling. A slot can move when a
 * table grows, but the initial probe is always hash modulo current capacity.
 * Writes here are only for tables without a metatable. */
static zx_value field_access(zx_value table, zx_value text, unsigned at, int write,
                             zx_value value) {
  zx_value hints = field_hints;
  zx_value key;
  unsigned hash;
  if (zxv_same(lua_slot(hints, at), text)) {
    key = lua_slot(hints, at + 1);
    hash = (unsigned)zxv_as_number(lua_slot(hints, at + 3));
  } else {
    key = zxv_as_bytes(text);
    hash = lua_key_hash(key);
    lua_store(hints, at, text);
    lua_store(hints, at + 1, key);
    lua_store(hints, at + 3, zxv_number((double)hash));
  }
  zx_value keys = lua_slot(table, 2);
  unsigned slot = lua_hash_slot(keys, key, hash);
  lua_store(hints, at + 2, zxv_number((double)slot));
  if (slot >= (unsigned)zxv_length(keys)) {
    if (write) {
      zxv_table_set(table, key, value);
    }
    return undefined();
  }
  if (lua_absent(lua_slot(keys, slot))) {
    if (!write || lua_absent(value)) {
      return undefined();
    }
    if (lua_hash_crowded(keys, slot, hash)) {
      zxv_table_set(table, key, value);
      return undefined();
    }
    lua_store(keys, slot, key);
  }
  zx_value values = lua_slot(table, 3);
  if (write) {
    lua_store(values, slot, lua_absent(value) ? undefined() : value);
    return undefined();
  }
  return lua_slot(values, slot);
}

/* The field TEXT, a short name such as a metamethod's, without metamethods. */
static zx_value raw_field(zx_value table, zx_value text) {
  double length = zxv_length(text);
  return field_access(table, text, field_position(text, length), 0, undefined());
}

static void plain_store(zx_value table, zx_value key, zx_value value) {
  if (is_kind(key, T_STRING) && !zxv_is_bytes(key)) {
    double length = zxv_length(key);
    if (length > 0.0 && length <= SHORT_FIELD) {
      field_access(table, key, field_position(key, length), 1, value);
      return;
    }
  }
  zxv_table_set(table, key_of(key), value);
}

/* Keep the sequence length as a value. Taking a pointer to a double here
 * would allocate linear memory even on a successful table lookup. */
static zx_value index_other(zx_value object, zx_value key, zx_value name) {
  for (int loop = 0; loop < 100; loop++) {
    zx_value handler;
    if (lua_is_table(object)) {
      zx_value value;
      int kind = (int)zxv_value_type(key);
      double length = kind == T_STRING && !zxv_is_bytes(key) ? zxv_length(key) : 0.0;
      if (length > 0.0 && length <= SHORT_FIELD) {
        zx_value hints = field_hints;
        unsigned at = field_position(key, length);
        if (zxv_same(lua_slot(hints, at), key)) {
          zx_value bytes = lua_slot(hints, at + 1);
          unsigned slot = (unsigned)zxv_as_number(lua_slot(hints, at + 2));
          zx_value keys = lua_slot(object, 2);
          if (slot < (unsigned)zxv_length(keys) &&
              zxv_same(lua_slot(keys, slot), bytes)) {
            value = lua_slot(lua_slot(object, 3), slot);
          } else {
            value = field_access(object, key, at, 0, undefined());
          }
        } else {
          value = field_access(object, key, at, 0, undefined());
        }
      } else if (kind == T_STRING) {
        /* Substrings already carry bytes. Probe the live keys directly, without
         * another table check or a second dispatch on the key type. */
        zx_value bytes = zxv_as_bytes(key), keys = lua_slot(object, 2);
        unsigned hash, slot;
        LUA_STRING_HASH(bytes, hash);
        LUA_HASH_SLOT(keys, bytes, hash, slot);
        value = slot < (unsigned)zxv_length(keys) ? lua_slot(lua_slot(object, 3), slot)
                                                  : undefined();
      } else {
        value = zxv_table_get(object, key);
      }
      if (!is_nothing(value)) {
        return value;
      }
      zx_value metatable = lua_slot(object, 4);
      if (!is_kind(metatable, T_TABLE)) {
        return value;
      }
      handler = raw_field(metatable, zxv_string("__index"));
      if (is_nothing(handler)) {
        return value;
      }
    } else {
      int type = (int)zxv_value_type(object);
      /* Only the original function exposes portable constructor fields. */
      if (!loop && type == T_FUNCTION && is_kind(key, T_STRING)) {
        zx_value field = function_field(object, zxv_as_text(key));
        if (!is_nothing(field)) {
          return field;
        }
      }
      if (is_promise(object)) {
        zx_value method = zxv_get(object, zxv_as_text(key));
        return is_kind(method, T_FUNCTION) ? zxv_bind(promise_method, method) : method;
      }
      zx_value length = zxv_sequence_length(object);
      if (is_kind(length, T_NUMBER)) {
        /* Named members (including a Buffer's own prototype) use normal ZX
         * lookup. Only numeric element access translates the index base. */
        if (is_kind(key, T_STRING)) {
          zx_value member = native_result(zxv_get(object, zxv_as_text(key)));
          return is_kind(member, T_FUNCTION) && !zxv_is_closure(member)
                     ? zxv_bind(member_method, zxv_as_text(key))
                     : member;
        }
        return sequence_item(object, key, zxv_as_number(length));
      }
      if (type == T_OBJECT || (type == T_USERDATA && zxv_is_accessor(object))) {
        if (!is_kind(key, T_STRING)) {
          return undefined();
        }
        return native_result(zxv_get(object, zxv_as_text(key)));
      }
      if (type == T_USERDATA && !is_nothing(zxv_userdata_state(object))) {
        if (!is_kind(key, T_STRING)) {
          return undefined();
        }
        return native_result(zxv_get(zxv_userdata_state(object), zxv_as_text(key)));
      }
      handler = metamethod(object, "__index");
      if (is_nothing(handler)) {
        /* Like a record, a function of another language has no such field. */
        if (type == T_FUNCTION && is_kind(key, T_STRING) &&
            !function_common(zxv_as_text(key)) && !lua_is_function(object) &&
            !level_library_function(object)) {
          return undefined();
        }
        /* A redirected lookup no longer describes the named receiver. */
        return index_error(loop ? undefined() : name, object);
      }
    }
    if (is_kind(handler, T_FUNCTION)) {
      return first(zxv_call2(handler, object, key));
    }
    object = handler;
  }
  return operation_error("loop in gettable", "", "", "");
}

/* Keep a present array element independent of the metatable loop. A hole
 * still needs the original receiver and key for __index. */
static zx_value index_entry(zx_value object, zx_value key, zx_value name) {
  if (is_kind(key, T_NUMBER) && lua_is_table(object)) {
    double index = zxv_as_number(key);
    zx_value dense = lua_slot(object, 1);
    if (lua_dense_contains(dense, index)) {
      zx_value value = lua_slot(dense, (unsigned)index - 1);
      if (!is_nothing(value)) {
        return value;
      }
    }
  }
  return index_other(object, key, name);
}

/* Keep diagnostic buffers and linear-memory temporaries out of table stores. */
static zx_value record_key_error(zx_value key) {
  char buffer[64];
  return operation_error("attempt to use a ", type_name(key, buffer),
                         " key on a ZX record", "");
}

static zx_value set_index_entry(zx_value object, zx_value key, zx_value value) {
  for (int loop = 0; loop < 100; loop++) {
    zx_value handler;
    if (lua_is_table(object)) {
      /* A present dense entry always accepts a raw assignment. Only a hole
       * can delegate the write through __newindex. */
      if ((int)zxv_value_type(key) == T_NUMBER) {
        double index = zxv_as_number(key);
        zx_value dense = lua_slot(object, 1);
        if (lua_dense_contains(dense, index)) {
          unsigned slot = (unsigned)index - 1;
          if (!lua_absent(lua_slot(dense, slot)) || is_nothing(lua_slot(object, 4))) {
            lua_store(dense, slot, lua_absent(value) ? undefined() : value);
            return undefined();
          }
        } else if (index == zxv_length(dense) + 1.0 && index <= 1000000.0 &&
                   !lua_absent(value) && is_nothing(lua_slot(object, 4))) {
          /* Append, unless the hash part may hold this index. */
          zx_value keys = lua_slot(object, 2);
          if (lua_absent(
                  lua_slot(keys, (unsigned)index & ((unsigned)zxv_length(keys) - 1)))) {
            lua_store(dense, (unsigned)index - 1, value);
            return undefined();
          }
        }
      }
      zx_value metatable = lua_slot(object, 4);
      if (is_nothing(metatable)) {
        plain_store(object, key, value);
        return undefined();
      }
      key = key_of(key);
      if (!is_kind(metatable, T_TABLE) || !is_nothing(zxv_table_get(object, key))) {
        zxv_table_set(object, key, value);
        return undefined();
      }
      handler = raw_field(metatable, zxv_string("__newindex"));
      if (is_nothing(handler)) {
        zxv_table_set(object, key, value);
        return undefined();
      }
    } else {
      int type = (int)zxv_value_type(object);
      int sequence = (type == T_ARRAY || type == T_USERDATA) &&
                     is_kind(zxv_sequence_length(object), T_NUMBER);
      if (type == T_OBJECT ||
          (type == T_USERDATA && zxv_is_accessor(object) && !sequence)) {
        if (!is_kind(key, T_STRING)) {
          return record_key_error(key);
        }
        zxv_set(object, zxv_as_text(key), foreign_value(value));
        return undefined();
      }
      if (sequence) {
        if (type == T_USERDATA && is_kind(key, T_STRING)) {
          zxv_set(object, zxv_as_text(key), foreign_value(value));
          return undefined();
        }
        double number = zxv_as_number(key);
        if (!is_kind(key, T_NUMBER) || number != number || number - number != 0.0 ||
            floor(number) != number || number < 1.0) {
          return operation_error("ZX arrays take positive integer keys", "", "", "");
        }
        zxv_set(object, zxv_number(number - 1.0), foreign_value(value));
        return undefined();
      }
      handler = metamethod(object, "__newindex");
      if (is_nothing(handler)) {
        return index_error(undefined(), object);
      }
    }
    if (is_kind(handler, T_FUNCTION)) {
      zxv_call3(handler, object, key, value);
      return undefined();
    }
    object = handler;
  }
  return operation_error("loop in settable", "", "", "");
}

/* Assign to an ASCII field. A present field takes a new value in place:
 * neither __newindex nor the key set is involved. New fields and removals
 * use the ordinary assignment. */
static zx_value ascii_store(zx_value object, zx_value key, zx_value value,
                            zx_value hash) {
  if (!lua_is_table(object) || lua_absent(value)) {
    return set_index_entry(object, key, value);
  }
  zx_value keys = lua_slot(object, 2), values = lua_slot(object, 3);
  unsigned mask = (unsigned)zxv_length(keys) - 1;
  unsigned slot = (unsigned)zxv_as_number(hash);
  int found = FIELD_FAR;
  FIELD_SEARCH(keys, key, mask, slot, found)
  if (found == FIELD_HIT) {
    zx_value current = lua_slot(values, slot);
    if (!lua_absent(current)) {
      lua_store(values, slot, value);
      return undefined();
    }
  }
  if (found != FIELD_UNUSED || !is_nothing(lua_slot(object, 4))) {
    return set_index_entry(object, key, value);
  }
  /* The search ended at an unused slot, which takes the new field. */
  lua_store(keys, slot, key);
  lua_store(values, slot, value);
  return undefined();
}

static zx_value unary_entry(zx_value op_value, zx_value a);

/* The length of a sequence that ends with its dense storage: the last dense
 * item is present and the hash part cannot hold the next index. */
static zx_value length_entry(zx_value value) {
  if (zxv_is_bytes(value)) {
    return zxv_number(zxv_length(value));
  }
  if (lua_is_table(value)) {
    zx_value dense = lua_slot(value, 1), keys = lua_slot(value, 2);
    double size = zxv_length(dense);
    if (size > 0.0 && !lua_absent(lua_slot(dense, (unsigned)size - 1)) &&
        lua_absent(
            lua_slot(keys, ((unsigned)size + 1) & ((unsigned)zxv_length(keys) - 1)))) {
      return zxv_number(size);
    }
  }
  return unary_entry(zxv_number(2.0), value);
}

/* A record constructor: text keys the frontend hashed, each with its value. */
static zx_value record_entry(zx_value context, zx_value arguments) {
  (void)context;
  unsigned count = (unsigned)zxv_length(arguments);
  zx_value table = lua_table_new(zxv_number(0.0), zxv_number((double)(count / 3)));
  zx_value keys = lua_slot(table, 2), values = lua_slot(table, 3);
  for (unsigned i = 0; i < count; i += 3) {
    zx_value value = lua_slot(arguments, i + 2);
    if (!lua_absent(value)) {
      zx_value key = lua_slot(arguments, i);
      unsigned slot =
          lua_hash_slot(keys, key, (unsigned)zxv_as_number(lua_slot(arguments, i + 1)));
      lua_store(keys, slot, key);
      lua_store(values, slot, value);
    }
  }
  return table;
}

/* A method call whose callee the site already read. */
static zx_value method_found(zx_value code, zx_value object, zx_value name, zx_value fn,
                             zx_value a, zx_value b, zx_value c) {
  unsigned value = (unsigned)zxv_as_number(code);
  int policy = (int)(value >> 2);
  unsigned count = value & 3u;
  return method_run(policy, count, object, name, fn, a, b, c);
}

/* Arithmetic, comparison and concatenation --------------------------------*/

static const char *const arith_events[6] = {"__add", "__sub", "__mul",
                                            "__div", "__mod", "__pow"};

static zx_value parsed_operand(zx_value value) {
  double number;
  if (is_kind(value, T_STRING) && lua_string_number(value, &number)) {
    return zxv_number(number);
  }
  return undefined();
}

static zx_value arith_metamethod(unsigned op, zx_value a, zx_value b, zx_value name,
                                 zx_value operand) {
  if (op > 5) {
    return operation_error("invalid arithmetic operation", "", "", "");
  }
  const char *event = arith_events[op];
  zx_value handler = metamethod(a, event);
  if (is_nothing(handler)) {
    handler = metamethod(b, event);
  }
  if (is_nothing(handler)) {
    char what[256];
    describe(name, operand, what);
    return operation_error("attempt to perform arithmetic on ", what, "", "");
  }
  return first(zxv_call2(handler, a, b));
}

static zx_value arith_entry(zx_value op_value, zx_value a, zx_value b, zx_value name_a,
                            zx_value name_b) {
  unsigned op = (unsigned)zxv_as_number(op_value);
  /* Keep the common numeric path in registers. Parsing a string needs an
   * addressable double, and a failed conversion must preserve both inputs. */
  zx_value left = is_kind(a, T_NUMBER) ? a : parsed_operand(a);
  if (is_nothing(left)) {
    return arith_metamethod(op, a, b, name_a, a);
  }
  zx_value right = is_kind(b, T_NUMBER) ? b : parsed_operand(b);
  if (is_nothing(right)) {
    return arith_metamethod(op, a, b, name_b, b);
  }
  double x = zxv_as_number(left), y = zxv_as_number(right);
  switch (op) {
  case 0:
    return zxv_number(x + y);
  case 1:
    return zxv_number(x - y);
  case 2:
    return zxv_number(x * y);
  case 3:
    return zxv_number(x / y);
  case 4:
    return zxv_number(x - floor(x / y) * y);
  case 5:
    return zxv_number(pow(x, y));
  default:
    return operation_error("invalid arithmetic operation", "", "", "");
  }
}

static zx_value unary_entry(zx_value op_value, zx_value a) {
  unsigned op = (unsigned)zxv_as_number(op_value);
  if (op == 0 /* UNM */) {
    zx_value value = is_kind(a, T_NUMBER) ? a : parsed_operand(a);
    if (!is_nothing(value)) {
      return zxv_number(-zxv_as_number(value));
    }
    zx_value handler = metamethod(a, "__unm");
    if (is_nothing(handler)) {
      char what[256];
      describe(undefined(), a, what);
      return operation_error("attempt to perform arithmetic on ", what, "", "");
    }
    return first(zxv_call2(handler, a, a));
  }
  if (op == 1 /* NOT */) {
    return zxv_boolean(!zxv_as_number(test_entry(a)));
  }
  if (op == 2 /* LEN */) {
    if (is_kind(a, T_STRING)) {
      return zxv_number(zxv_length(zxv_as_bytes(a)));
    }
    if (is_kind(a, T_TABLE)) {
      return zxv_number(zxv_table_length(a));
    }
    double length;
    if (sequence_of(a, &length)) {
      return zxv_number(length);
    }
    zx_value handler = metamethod(a, "__len");
    if (!is_nothing(handler)) {
      return first(zxv_call2(handler, a, undefined()));
    }
    char buffer[64];
    return operation_error("attempt to get length of a ", type_name(a, buffer),
                           " value", "");
  }
  return operation_error("invalid unary operation", "", "", "");
}

/* Byte order compare of two strings, normalized to bytes. Equal content
 * orders as zero. */
static int string_order(zx_value a, zx_value b) {
  a = zxv_as_bytes(a);
  b = zxv_as_bytes(b);
  if (zxv_same(a, b)) {
    return 0;
  }
  return zxv_less_equal(a, b) ? -1 : 1;
}

/* Equality of text and bytes. An ASCII unit is the same byte, so the first
 * difference decides; the conversion is only for units above ASCII. */
static zx_value text_equals_bytes(zx_value text, zx_value bytes) {
  unsigned length = (unsigned)zxv_length(text), size = (unsigned)zxv_length(bytes);
  if (length <= 32) {
    unsigned i = 0;
    for (; i < length; i++) {
      double unit = zxv_char_code(text, (double)i);
      if (!(unit < 128.0)) {
        break;
      }
      if (i >= size || unit != zxv_char_code(bytes, (double)i)) {
        return zxv_boolean(0);
      }
    }
    if (i == length) {
      return zxv_boolean(length == size);
    }
  }
  return zxv_boolean(!string_order(text, bytes));
}

static int equal_metamethod(zx_value a, zx_value b) {
  zx_value first_handler = metamethod(a, "__eq");
  zx_value second_handler = metamethod(b, "__eq");
  if (is_nothing(first_handler) || !zxv_same(first_handler, second_handler)) {
    return 0;
  }
  return (int)zxv_as_number(test_entry(first(zxv_call2(first_handler, a, b))));
}

static int less(zx_value a, zx_value b, int or_equal) {
  if (is_kind(a, T_STRING) && is_kind(b, T_STRING)) {
    int order = string_order(a, b);
    return or_equal ? order <= 0 : order < 0;
  }
  const char *event = or_equal ? "__le" : "__lt";
  zx_value handler = metamethod(a, event);
  if (is_nothing(handler)) {
    handler = metamethod(b, event);
  }
  if (!is_nothing(handler)) {
    return (int)zxv_as_number(test_entry(first(zxv_call2(handler, a, b))));
  }
  if (or_equal) {
    handler = metamethod(a, "__lt");
    if (is_nothing(handler)) {
      handler = metamethod(b, "__lt");
    }
    if (!is_nothing(handler)) {
      return !(int)zxv_as_number(test_entry(first(zxv_call2(handler, b, a))));
    }
  }
  char left[64], right[64];
  if (type_of(a) == type_of(b)) {
    operation_error("attempt to compare two ", type_name(a, left), " values", "");
  }
  operation_error("attempt to compare ", type_name(a, left), " with ",
                  type_name(b, right));
  return 0;
}

static zx_value compare_entry(zx_value op_value, zx_value a, zx_value b) {
  unsigned op = (unsigned)zxv_as_number(op_value);
  /* Only table and userdata equality can need the module's logical type.
   * Raw tags suffice for numbers, strings and the two representations of nil. */
  int type = (int)zxv_value_type(a);
  if (type == T_NUMBER && (int)zxv_value_type(b) == T_NUMBER) {
    double x = zxv_as_number(a), y = zxv_as_number(b);
    switch (op) {
    case 0:
      return zxv_boolean(x == y);
    case 1:
      return zxv_boolean(x != y);
    case 2:
      return zxv_boolean(x < y);
    case 3:
      return zxv_boolean(x <= y);
    case 4:
      return zxv_boolean(x > y);
    case 5:
      return zxv_boolean(x >= y);
    }
  }
  if (op <= 1) {
    int equal;
    if (type == T_VOID || type == T_NULL) {
      int other = (int)zxv_value_type(b);
      equal = other == T_VOID || other == T_NULL;
    } else if (type == T_STRING && (int)zxv_value_type(b) == T_STRING &&
               zxv_is_bytes(a) != zxv_is_bytes(b)) {
      equal = zxv_truth(zxv_is_bytes(a) ? text_equals_bytes(b, a)
                                        : text_equals_bytes(a, b));
    } else {
      equal = zxv_same(a, b);
      if (!equal && (type == T_ARRAY || type == T_TABLE || type == T_USERDATA)) {
        int kind = type_of(a);
        if ((kind == T_TABLE || kind == T_USERDATA ||
             (lua_is_proxy(a) && lua_is_proxy(b))) &&
            kind == type_of(b)) {
          equal = equal_metamethod(a, b);
        }
      }
    }
    return zxv_boolean(op == 0 ? equal : !equal);
  }
  switch (op) {
  case 2:
    return zxv_boolean(less(a, b, 0));
  case 3:
    return zxv_boolean(less(a, b, 1));
  case 4:
    return zxv_boolean(less(b, a, 0));
  case 5:
    return zxv_boolean(less(b, a, 1));
  default:
    return operation_error("invalid comparison", "", "", "");
  }
}

/* Concatenation -----------------------------------------------------------*/

static int concatenable(zx_value value) {
  int type = type_of(value);
  return type == T_STRING || type == T_NUMBER;
}

/* Builds the byte string for a maximal run of concatenable pieces with a
 * callback result in the last slot. Begins from the first piece itself:
 * string values are immutable, so reusing the handle is unobservable and
 * saves the empty seed plus its concatenation on every call. */
static zx_value join(const zx_value *values, unsigned count, zx_value last) {
  char number_text[40];
  unsigned i = 0;
  zx_value result;
  if (count) {
    zx_value first = 1 == count ? last : values[0];
    if (is_kind(first, T_NUMBER)) {
      format_number(zxv_as_number(first), number_text);
      result = zxv_as_bytes(zxv_string(number_text));
    } else {
      result = zxv_as_bytes(first);
    }
    i = 1;
  } else {
    result = zxv_as_bytes(zxv_string(""));
  }
  for (; i < count; i++) {
    zx_value value = i + 1 == count ? last : values[i];
    zx_value part;
    if (is_kind(value, T_NUMBER)) {
      format_number(zxv_as_number(value), number_text);
      part = zxv_as_bytes(zxv_string(number_text));
    } else {
      part = zxv_as_bytes(value);
    }
    result = zxv_concat(result, part);
  }
  /* Every part was a byte string, so the joined units are bytes: mark the
     fresh result as one without re-encoding it. */
  return count > 1 ? zxv_as_literal_bytes(result) : result;
}

/* The entries receive the values as arguments; the last may be a pack. */
static zx_value concat_body(zx_value arguments) {
  List list = list_of(arguments);
  unsigned count = list_total(list);
  if (!count) {
    return zxv_as_bytes(zxv_string(""));
  }
  /* Copy into a contiguous span so runs can borrow neighbouring pieces.
     Most calls carry a handful of operands: keep those on the stack. */
  zx_value stack_items[8];
  zx_value *items =
      count <= 8 ? stack_items : malloc((count ? count : 1) * sizeof *items);
  for (unsigned i = 0; i < count; i++) {
    items[i] = list_item(arguments, list, i);
  }
  zx_value right = items[count - 1];
  unsigned at = count - 1;
  while (at > 0) {
    zx_value left = items[at - 1];
    if (concatenable(left) && concatenable(right)) {
      unsigned start = at - 1;
      while (start > 0 && concatenable(items[start - 1])) {
        start--;
      }
      right = join(items + start, at - start + 1, right);
      at = start;
      continue;
    }
    zx_value handler = metamethod(left, "__concat");
    if (is_nothing(handler)) {
      handler = metamethod(right, "__concat");
    }
    if (is_nothing(handler)) {
      char buffer[64];
      if (items != stack_items) {
        free(items);
      }
      return operation_error("attempt to concatenate a ",
                             type_name(concatenable(left) ? right : left, buffer),
                             " value", "");
    }
    right = first(zxv_call2(handler, left, right));
    at--;
  }
  if (items != stack_items) {
    free(items);
  }
  return is_kind(right, T_NUMBER) ? join(&right, 1, right) : right;
}

static zx_value concat_entry(zx_value context, zx_value arguments) {
  (void)context;
  return concat_body(arguments);
}

/* Tables, value lists and literals ----------------------------------------*/

/* Receives [array_hint, positional..., key, value, ...]. Keyed fields are
 * stored first like Lua 5.1, so a positional field wins over [n]. */
static zx_value table_entry(zx_value context, zx_value arguments) {
  (void)context;
  double arguments_length = zxv_length(arguments);
  unsigned count = arguments_length > 0.0 ? (unsigned)arguments_length - 1 : 0;
  double hint =
      arguments_length > 0.0 ? zxv_as_number(zxv_get(arguments, zxv_number(0.0))) : 0.0;
  unsigned array = hint >= 0.0 && hint <= 1000000.0 ? (unsigned)hint : 0;
  if ((double)array > (double)count || (count - array) % 2) {
    return operation_error("invalid table constructor", "", "", "");
  }
  /* The positional span expands its last pack. */
  unsigned fixed = array, extra_length = 0;
  zx_value last = array ? zxv_get(arguments, zxv_number((double)array)) : undefined();
  if (array && zxv_is_pack(last)) {
    double pack = zxv_length(last);
    if (pack >= 0.0 && pack <= 1000000.0) {
      fixed = array - 1;
      extra_length = (unsigned)pack;
    }
  }
  unsigned total = fixed + extra_length;
  zx_value table = zxv_table_new(zxv_number((double)total),
                                 zxv_number((double)((count - array) / 2)));
  for (unsigned i = array; i < count; i += 2) {
    zx_value value = zxv_get(arguments, zxv_number((double)i + 2.0));
    if (!is_kind(value, T_VOID)) {
      zx_value key = zxv_get(arguments, zxv_number((double)i + 1.0));
      plain_store(table, key, value);
    }
  }
  zx_value dense = lua_slot(table, 1);
  for (unsigned i = 0; i < total; i++) {
    zx_value item = i < fixed ? zxv_get(arguments, zxv_number((double)i + 1.0))
                              : zxv_get(last, zxv_number((double)(i - fixed)));
    lua_store(dense, i, is_kind(item, T_NULL) ? undefined() : item);
  }
  return table;
}

/* Receives the value list; returns it as a result pack. */
static zx_value values_entry(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  unsigned count = list_total(list);
  zx_value *items = malloc((count ? count : 1) * sizeof *items);
  for (unsigned i = 0; i < count; i++) {
    items[i] = list_item(arguments, list, i);
  }
  zx_value span = zxv_array_from(items, count);
  free(items);
  return zxv_pack(span);
}

/* The fixed form of values: COUNT single values as a result pack, like
   call_fixed. A last value that is itself a pack expands as in values. */
/* The results of every function that returns nothing. Packs are read only. */

static zx_value values_fixed(zx_value count_value, zx_value a, zx_value b, zx_value c) {
  unsigned count = (unsigned)zxv_as_number(count_value) & 3u;
  if (count == 0) {
    return no_values;
  }
  zx_value last = count == 1 ? a : count == 2 ? b : c;
  zx_value span = count == 1   ? zxv_list(a)
                  : count == 2 ? zxv_list(a, b)
                               : zxv_list(a, b, c);
  if (zxv_is_pack(last)) {
    return values_entry(undefined(), span);
  }
  return zxv_pack(span);
}

/* Selects one result from a pack by the instruction's zero-based index. */
static zx_value select_entry(zx_value values, zx_value index_argument) {
  double index = zxv_as_number(index_argument);
  if (zxv_is_pack(values)) {
    double length = zxv_length(values);
    return index >= 0.0 && index < length ? zxv_get(values, zxv_number(index))
                                          : undefined();
  }
  return index != 0.0 ? undefined() : values;
}

/* The engine interns text and byte strings by content, so normalizing the
 * literal returns the shared heap and repeated evaluations stay stable. */
static zx_value literal_entry(zx_value text) {
  return zxv_as_literal_bytes(text);
}

/* The numeric for loop coerces its start, limit and step like tonumber and
 * names the offending part when one is not a number. */
static zx_value for_number(zx_value value, zx_value which_value) {
  double number;
  if (zxv_is_number(value)) {
    return zxv_number(zxv_as_number(value));
  }
  if (zxv_is_string(value) && lua_string_number(value, &number)) {
    return zxv_number(number);
  }
  double which = zxv_as_number(which_value);
  static const char *const names[3] = {"initial value", "limit", "step"};
  const char *name = names[which >= 0.0 && which < 3.0 ? (int)which : 0];
  return operation_error("'for' ", name, " must be", " a number");
}

/* Lua math library ----------------------------------------------------------*/

/* The math family is portable entries over libm and the shared-core PRNG;
 * Lua compatibility owns argument handling, defaults, errors and result
 * packs, carrying the exact semantics the native library had. */

static zx_value math_arg(zx_value arguments, List list, unsigned index) {
  return index < list_total(list) ? list_item(arguments, list, index) : undefined();
}

static int math_is_nil(zx_value value) {
  return is_nothing(value) || is_kind(value, T_NULL);
}

/* Appends text and returns the write position, truncating like the
 * engine's snprintf-sized message buffers. */
static unsigned math_write(char *out, unsigned at, unsigned capacity,
                           const char *text) {
  for (unsigned i = 0; text[i] && at < capacity - 1; i++) {
    out[at++] = text[i];
  }
  return at;
}

/* The math functions this module bound, keyed by function, with their
 * names. An argument error names and numbers its argument by the latest
 * call site when that site called this function. Like Lua, it names the
 * function '?' when the site gives it no name or did not call it, as for a
 * call from a library function such as pcall. */
static zx_value math_names;

static void math_register(zx_value function, const char *name) {
  zxv_table_set(math_names, function, zxv_string(name));
  zxv_table_set(library_shared_names(), function, zxv_string(name));
}

static zx_value math_error(unsigned index, const char *name, const char *message) {
  zx_value label = zxv_string("?");
  int method = 0;
  if (is_kind(math_names, T_TABLE) && is_kind(site_callee, T_FUNCTION)) {
    zx_value own = zxv_table_get(math_names, site_callee);
    char text[64];
    if (is_kind(own, T_STRING)) {
      copy_chars(own, text, sizeof text);
      if (!strcmp(text, name)) {
        zx_value named = site_label();
        label = is_kind(named, T_STRING) ? named : label;
        method = site_method;
      }
    }
  }
  char text[512];
  argument_text(text, sizeof text, index, name, message, label, method);
  zxv_throw(zxv_concat(lua_where(1.0), library_text(text)));
  return undefined();
}

/* "bad argument #1 to 'sin' (number expected, got table)" — the message
 * shape every Lua library function carries. Strings convert like tonumber,
 * as luaL_checknumber does, so math.floor(" 2.5 ") is 2. */
static double math_number(zx_value arguments, List list, unsigned index,
                          const char *name) {
  zx_value value = math_arg(arguments, list, index);
  if (is_kind(value, T_NUMBER)) {
    return zxv_as_number(value);
  }
  double converted;
  if (is_kind(value, T_STRING) && lua_string_number(value, &converted)) {
    return converted;
  }
  char kind[64];
  const char *got = math_is_nil(value) ? "no value" : type_name(value, kind);
  char message[120];
  unsigned at = math_write(message, 0, sizeof message, "number expected, got ");
  at = math_write(message, at, sizeof message, got);
  message[at] = 0;
  math_error(index, name, message);
  return 0.0;
}

static long long math_integer(double number) {
  if (isnan(number)) {
    return 0;
  }
  if (number >= 9.2e18) {
    return 9200000000000000000LL;
  }
  if (number <= -9.2e18) {
    return -9200000000000000000LL;
  }
  return (long long)number;
}

static zx_value math_pack2(zx_value first_value, zx_value second) {
  zx_value items[2] = {first_value, second};
  return zxv_pack(zxv_array_from(items, 2));
}

static double math_degrees(double x) {
  return x * (180.0 / M_PI);
}

static double math_radians(double x) {
  return x * (M_PI / 180.0);
}

/* Each function takes plain numbers as parameters. Any other call, such as one
 * with a numeric string or too few arguments, becomes a tail request for the
 * checked version, which reads the argument list and names what is wrong. */
#define MATH_CHECKED(name)                                                             \
  static zx_value checked_##name;                                                      \
  static zx_value math_##name##_request(void) {                                        \
    if (!is_kind(checked_##name, T_FUNCTION)) {                                        \
      checked_##name = zxv_bind(math_##name##_checked, undefined());                   \
      math_register(checked_##name, #name);                                            \
    }                                                                                  \
    return checked_##name;                                                             \
  }

#define MATH_UNARY(name, function)                                                     \
  static zx_value math_##name##_checked(zx_value context, zx_value arguments) {        \
    (void)context;                                                                     \
    List list = list_of(arguments);                                                    \
    return zxv_number(function(math_number(arguments, list, 0, #name)));               \
  }                                                                                    \
  MATH_CHECKED(name)                                                                   \
  static zx_value math_##name(zx_value value) {                                        \
    if ((int)zxv_value_type(value) == T_NUMBER) {                                      \
      return zxv_number(function(zxv_as_number(value)));                               \
    }                                                                                  \
    return zxv_tail_request(math_##name##_request(), zxv_arguments());                 \
  }

#define MATH_BINARY(name, function)                                                    \
  static zx_value math_##name##_checked(zx_value context, zx_value arguments) {        \
    (void)context;                                                                     \
    List list = list_of(arguments);                                                    \
    return zxv_number(function(math_number(arguments, list, 0, #name),                 \
                               math_number(arguments, list, 1, #name)));               \
  }                                                                                    \
  MATH_CHECKED(name)                                                                   \
  static zx_value math_##name(zx_value a, zx_value b) {                                \
    if ((int)zxv_value_type(a) == T_NUMBER && (int)zxv_value_type(b) == T_NUMBER) {    \
      return zxv_number(function(zxv_as_number(a), zxv_as_number(b)));                 \
    }                                                                                  \
    return zxv_tail_request(math_##name##_request(), zxv_arguments());                 \
  }

MATH_UNARY(abs, fabs)
MATH_UNARY(acos, acos)
MATH_UNARY(asin, asin)
MATH_UNARY(atan, atan)
MATH_UNARY(ceil, ceil)
MATH_UNARY(cos, cos)
MATH_UNARY(cosh, cosh)
MATH_UNARY(exp, exp)
MATH_UNARY(floor, floor)
MATH_UNARY(log10, log10)
MATH_UNARY(sin, sin)
MATH_UNARY(sinh, sinh)
MATH_UNARY(sqrt, sqrt)
MATH_UNARY(tan, tan)
MATH_UNARY(tanh, tanh)
MATH_UNARY(deg, math_degrees)
MATH_UNARY(rad, math_radians)

static zx_value math_log_checked(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  double x = math_number(arguments, list, 0, "log");
  if (math_is_nil(math_arg(arguments, list, 1))) {
    return zxv_number(log(x));
  }
  /* The base argument is a LuaJIT extension and keeps LuaJIT's exact
   * result for every base: log2(x) times the reciprocal of log2(base),
   * never joined into one division. */
  double base = math_number(arguments, list, 1, "log");
  double scale = 1.0 / log2(base);
  return zxv_number(log2(x) * scale);
}

MATH_CHECKED(log)

static zx_value math_log(zx_value value, zx_value base) {
  if ((int)zxv_value_type(value) == T_NUMBER && (int)zxv_value_type(base) == T_VOID) {
    return zxv_number(log(zxv_as_number(value)));
  }
  return zxv_tail_request(math_log_request(), zxv_arguments());
}

MATH_BINARY(atan2, atan2)
MATH_BINARY(pow, pow)
MATH_BINARY(fmod, fmod)

static zx_value math_modf(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  double whole;
  double fraction = modf(math_number(arguments, list, 0, "modf"), &whole);
  return math_pack2(zxv_number(whole), zxv_number(fraction));
}

static zx_value math_frexp(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  int exponent;
  double mantissa = frexp(math_number(arguments, list, 0, "frexp"), &exponent);
  return math_pack2(zxv_number(mantissa), zxv_number((double)exponent));
}

/* The exponent truncates toward zero and saturates to the C int range, so
 * ldexp(2, math.huge) overflows to inf; a NaN exponent gives NaN. */
static zx_value math_ldexp(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  double x = math_number(arguments, list, 0, "ldexp");
  double exponent = math_number(arguments, list, 1, "ldexp");
  if (isnan(exponent)) {
    return zxv_number(NAN);
  }
  exponent = exponent > 2147483647.0    ? 2147483647.0
             : exponent < -2147483648.0 ? -2147483648.0
                                        : trunc(exponent);
  return zxv_number(ldexp(x, (int)exponent));
}

static zx_value math_extreme(zx_value context, zx_value arguments, int maximum,
                             const char *name) {
  (void)context;
  List list = list_of(arguments);
  double best = math_number(arguments, list, 0, name);
  for (unsigned i = 1; i < list_total(list); i++) {
    double value = math_number(arguments, list, i, name);
    if (maximum ? value > best : value < best) {
      best = value;
    }
  }
  return zxv_number(best);
}

static zx_value math_max_checked(zx_value context, zx_value arguments) {
  return math_extreme(context, arguments, 1, "max");
}

static zx_value math_min_checked(zx_value context, zx_value arguments) {
  return math_extreme(context, arguments, 0, "min");
}

MATH_CHECKED(max)
MATH_CHECKED(min)

/* Two numbers. A third argument is an error when it is nil, so only the real
 * argument count tells such a call from this one. */
#define MATH_EXTREME(name, sign)                                                       \
  static zx_value math_##name(zx_value a, zx_value b) {                                \
    zx_value arguments = zxv_arguments();                                              \
    if ((int)zxv_value_type(a) == T_NUMBER && (int)zxv_value_type(b) == T_NUMBER &&    \
        zxv_length(arguments) == 2.0) {                                                \
      return zxv_as_number(b) sign zxv_as_number(a) ? b : a;                           \
    }                                                                                  \
    return zxv_tail_request(math_##name##_request(), arguments);                       \
  }

MATH_EXTREME(max, >)
MATH_EXTREME(min, <)

/* The random state lives at unit level: every chunk in the process shares
 * it, and the shared-core PRNG keeps the exact sequences the native
 * library carried, including the fixed first-use seed. */
static ZxRandom math_random_state;
static int math_random_seeded;

static double math_random_unit(void) {
  if (!math_random_seeded) {
    zx_random_seed(&math_random_state, 0x5eed);
    math_random_seeded = 1;
  }
  return zx_random_unit(&math_random_state);
}

/* Wide ranges compute the span in the double domain: high - low + 1 in
 * the integer domain overflows signed arithmetic for extreme arguments. */
static zx_value math_random_range(double unit, long long low, long long high) {
  double span = (double)high - (double)low + 1.0;
  return zxv_number(floor(unit * span) + (double)low);
}

static zx_value math_random_checked(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  double unit = math_random_unit();
  if (list_total(list) == 0) {
    return zxv_number(unit);
  }
  long long low = 1, high;
  if (list_total(list) == 1) {
    high = math_integer(math_number(arguments, list, 0, "random"));
  } else {
    low = math_integer(math_number(arguments, list, 0, "random"));
    high = math_integer(math_number(arguments, list, 1, "random"));
  }
  if (low > high) {
    return math_error(list_total(list) == 1 ? 0 : 1, "random", "interval is empty");
  }
  return math_random_range(unit, low, high);
}

MATH_CHECKED(random)

/* The checked version draws its own number, so a call it must judge draws none
 * here. */
static zx_value math_random(zx_value first, zx_value second) {
  zx_value arguments = zxv_arguments();
  double count = zxv_length(arguments);
  if (count == 0.0) {
    return zxv_number(math_random_unit());
  }
  if ((int)zxv_value_type(first) == T_NUMBER &&
      (count == 1.0 || (count == 2.0 && (int)zxv_value_type(second) == T_NUMBER))) {
    long long low = count == 1.0 ? 1 : math_integer(zxv_as_number(first));
    long long high = math_integer(zxv_as_number(count == 1.0 ? first : second));
    if (low <= high) {
      return math_random_range(math_random_unit(), low, high);
    }
  }
  return zxv_tail_request(math_random_request(), arguments);
}

static zx_value math_randomseed(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  double value = math_number(arguments, list, 0, "randomseed");
  uint64_t bits;
  memcpy(&bits, &value, sizeof bits);
  zx_random_seed(&math_random_state, bits);
  math_random_seeded = 1;
  zx_value *items = malloc(sizeof *items);
  zx_value span = zxv_array_from(items, 0);
  free(items);
  return zxv_pack(span);
}

static void math_add(zx_value table, const char *name, zx_value function) {
  zxv_table_set(table, key_of(zxv_string(name)), function);
  math_register(function, name);
}

/* Make the functions only when the family opens, so an unused family does not
 * retain them. */
#define MATH_DIRECT(name) math_add(table, #name, zxv_callback(math_##name));
#define MATH_LIST(name) math_add(table, #name, zxv_bind(math_##name, undefined()));

/* Guard direct uses of the original math functions. Both reads must be
 * ordinary data entries. A missing binding belongs to normal Lua lookup,
 * where __index may be observable. */
static zx_value math_guard(zx_value environment, zx_value name) {
  if (!is_kind(environment, T_TABLE) || !is_kind(math_names, T_TABLE) ||
      !is_kind(name, T_STRING)) {
    return zxv_boolean(0);
  }
  zx_value table = zxv_table_get(environment, key_of(zxv_string("math")));
  if (!is_kind(table, T_TABLE)) {
    return zxv_boolean(0);
  }
  zx_value fn = zxv_table_get(table, key_of(name));
  return zxv_boolean(is_kind(fn, T_FUNCTION) &&
                     zxv_same(zxv_table_get(math_names, fn), zxv_as_text(name)));
}

static zx_value math_table(void) {
  zx_value table = zxv_table_new(zxv_number(30.0), zxv_number(30.0));
  math_names = zxv_table_new(zxv_number(0.0), zxv_number(30.0));
  MATH_DIRECT(abs)
  MATH_DIRECT(acos)
  MATH_DIRECT(asin)
  MATH_DIRECT(atan)
  MATH_DIRECT(atan2)
  MATH_DIRECT(ceil)
  MATH_DIRECT(cos)
  MATH_DIRECT(cosh)
  MATH_DIRECT(deg)
  MATH_DIRECT(exp)
  MATH_DIRECT(floor)
  MATH_DIRECT(fmod)
  MATH_LIST(frexp)
  MATH_LIST(ldexp)
  MATH_DIRECT(log)
  MATH_DIRECT(log10)
  MATH_DIRECT(max)
  MATH_DIRECT(min)
  MATH_LIST(modf)
  MATH_DIRECT(pow)
  MATH_DIRECT(rad)
  MATH_DIRECT(random)
  MATH_LIST(randomseed)
  MATH_DIRECT(sin)
  MATH_DIRECT(sinh)
  MATH_DIRECT(sqrt)
  MATH_DIRECT(tan)
  MATH_DIRECT(tanh)
  /* Lua 5.0's math.mod stays as the same function value as math.fmod. */
  zxv_table_set(table, key_of(zxv_string("mod")),
                zxv_table_get(table, key_of(zxv_string("fmod"))));
  zxv_table_set(table, key_of(zxv_string("pi")), zxv_number(M_PI));
  zxv_table_set(table, key_of(zxv_string("huge")), zxv_number(HUGE_VAL));
  return table;
}

/* The chunk prologue passes the environment and the chunk's pre-open
 * environment capture. The once-per-unit gate mirrors the standard library
 * open: the first setup binds math into the standard globals exactly once
 * and records it in package.loaded; provided environments reuse verbatim,
 * later chunks sharing the globals keep the same table (identity across
 * chunks), and deleting the global or package.loaded.math does not
 * resurrect it because the gate has already fired. */
static int math_bound;

static zx_value math_open(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value environment = math_arg(arguments, list, 0);
  zx_value provided = math_arg(arguments, list, 1);
  if (math_bound || is_kind(provided, T_TABLE) || !is_kind(environment, T_TABLE)) {
    return undefined();
  }
  zx_value table = math_table();
  set_index_entry(environment, zxv_string("math"), table);
  zx_value package = index_value(environment, zxv_string("package"));
  if (is_kind(package, T_TABLE)) {
    zx_value loaded = index_value(package, zxv_string("loaded"));
    if (is_kind(loaded, T_TABLE)) {
      set_index_entry(loaded, zxv_string("math"), table);
    }
  }
  math_bound = 1;
  return table;
}

static zx_value pack_entry(zx_value values) {
  return zxv_pack(values);
}

static zx_value foreign_table(zx_value object) {
  return zxv_boolean(lua_is_table(object));
}

static zx_value foreign_key(zx_value key) {
  return is_kind(key, T_NUMBER) ? zxv_number(zxv_as_number(key) + 1.0) : key_of(key);
}

static zx_value foreign_read(zx_value object, zx_value key) {
  zx_value value = lua_table_get(object, foreign_key(key));
  /* Only a missing field exposes the sequence border. Zero and false
   * remain explicit own properties. */
  if (is_nothing(value) && zxv_same(key, zxv_string("length"))) {
    return zxv_number(lua_table_length(object));
  }
  return value;
}

/* A list method another language calls on a table: it works on a copy. */
static zx_value list_method(zx_value bound, zx_value arguments) {
  zx_value list = table_array(zxv_get(bound, zxv_number(0)));
  zx_value method = zxv_get(list, zxv_get(bound, zxv_number(1)));
  return zxv_call_receiver(method, list, arguments);
}

static zx_value foreign_get(zx_value object, zx_value key) {
  zx_value value = foreign_read(object, key);
  if (is_nothing(value) && is_kind(key, T_STRING) &&
      !is_nothing(zxv_table_get(object, zxv_number(1.0))) &&
      is_kind(zxv_get(zxv_array(), key), T_FUNCTION)) {
    zx_value bound = zxv_array();
    lua_store(bound, 0, object);
    lua_store(bound, 1, key);
    return zxv_bind(list_method, bound);
  }
  return foreign_value(value);
}

static zx_value foreign_has(zx_value object, zx_value key) {
  return zxv_boolean(!is_nothing(foreign_read(object, key)));
}

/* A table as the ordinary list another language loops over: a copy of its
 * sequence, or the value itself when it is no table. */
static zx_value foreign_list(zx_value value) {
  return lua_is_table(value) ? table_array(value) : value;
}

/* A shallow view for enumeration and serialization. Sequences use zero-based
 * indices as in foreign_read. A named key wins if both forms name the same
 * property. Keep nested tables intact so a visitor can detect cycles. */
static zx_value foreign_view(zx_value value) {
  if (!lua_is_table(value)) {
    return value;
  }
  zx_value key = undefined();
  unsigned numbers = 0;
  double largest = 0;
  int sequence = 1;
  for (;;) {
    zx_value entry = zxv_table_entry(value, key);
    if (is_nothing(entry)) {
      break;
    }
    key = lua_slot(entry, 0);
    if (is_kind(key, T_NUMBER)) {
      double index = zxv_as_number(key);
      numbers++;
      sequence &= index >= 1 && floor(index) == index;
      if (index > largest) {
        largest = index;
      }
    } else if (is_kind(key, T_STRING)) {
      sequence = 0;
    }
  }
  if (sequence && numbers && largest == numbers) {
    return table_array(value);
  }
  zx_value record = table_record(value);
  key = undefined();
  while (numbers) {
    zx_value entry = zxv_table_entry(value, key);
    key = lua_slot(entry, 0);
    if (is_kind(key, T_NUMBER)) {
      numbers--;
      zx_value name = zxv_to_string(zxv_number(zxv_as_number(key) - 1.0));
      if (is_nothing(zxv_get(record, name))) {
        zxv_set(record, name, foreign_value(lua_slot(entry, 1)));
      }
    }
  }
  return record;
}

static zx_value foreign_set(zx_value object, zx_value key, zx_value value) {
  lua_table_set(object, foreign_key(key), native_value(value));
  return value;
}

static void zx_module_init(void) {
  index_hash = undefined();
  chunk_makers = undefined();
  chunk_values = undefined();
  field_hints = zxv_array();
  lua_store(field_hints, FIELD_HINTS * FIELD_WIDTH - 1, undefined());
  no_values = zxv_pack(zxv_array());
  byte_receivers = zxv_array();
  zxv_export("accept_bytes", zxv_callback(accept_bytes));
  library_seen = zxv_array();
  lua_store(library_seen, LIBRARY_SEEN - 1, undefined());
  zxv_export("foreign", zxv_callback(foreign_value));
  zxv_export("foreign_record", zxv_callback(table_record));
  zxv_export("foreign_table", zxv_callback(foreign_table));
  zxv_export("foreign_get", zxv_callback(foreign_get));
  zxv_export("foreign_has", zxv_callback(foreign_has));
  zxv_export("foreign_set", zxv_callback(foreign_set));
  zxv_export("foreign_view", zxv_callback(foreign_view));
  zxv_export("foreign_list", zxv_callback(foreign_list));
  zxv_export("for_number", zxv_callback(for_number));
  zxv_export("index", zxv_callback(index_entry));
  zxv_export("ascii_field", zxv_callback(ascii_field));
  zxv_export("set_index", zxv_callback(set_index_entry));
  zxv_export("ascii_store", zxv_callback(ascii_store));
  zxv_export("arith", zxv_callback(arith_entry));
  zxv_export("unary", zxv_callback(unary_entry));
  zxv_export("compare", zxv_callback(compare_entry));
  zxv_export("test", zxv_callback(test_entry));
  zxv_export("literal", zxv_callback(literal_entry));
  zxv_export("select", zxv_callback(select_entry));
  zxv_export("call", zxv_bind(call_entry, zxv_number(CALL_FIRST)));
  zxv_export("call_keep", zxv_bind(call_entry, zxv_number(CALL_ALL)));
  zxv_export("tail", zxv_bind(tail_entry, undefined()));
  zxv_export("method", zxv_bind(method_entry, zxv_number(CALL_FIRST)));
  zxv_export("method_keep", zxv_bind(method_entry, zxv_number(CALL_ALL)));
  zxv_export("method_tail", zxv_bind(method_entry, zxv_number(CALL_TAIL)));
  zxv_export("table", zxv_bind(table_entry, undefined()));
  zxv_export("values", zxv_bind(values_entry, undefined()));
  zxv_export("concat", zxv_bind(concat_entry, undefined()));
  zxv_export("math_open", zxv_bind(math_open, undefined()));
  zxv_export("math_guard", zxv_callback(math_guard));
  zxv_export("call_fixed", zxv_callback(call_fixed));
  zxv_export("call_many", zxv_callback(call_many));
  zxv_export("chunk_add", zxv_callback(chunk_add));
  zxv_export("chunk_new", zxv_callback(chunk_new));
  zxv_export("chunk_require", zxv_callback(chunk_require));
  zxv_export("method_fixed", zxv_callback(method_fixed));
  zxv_export("result", zxv_callback(result_entry));
  zxv_export("tail_fixed", zxv_callback(tail_fixed));
  zxv_export("no_values", no_values);
  tail_library = zxv_list(no_values);
  zxv_export("tail_library", tail_library);
  zxv_export("loop_next", zxv_callback(loop_next));
  zxv_export("loop_value", zxv_callback(loop_value));
  zxv_export("loop_function", zxv_callback(loop_function));
  zxv_export("length", zxv_callback(length_entry));
  zxv_export("record", zxv_bind(record_entry, undefined()));
  zxv_export("method_found", zxv_callback(method_found));
  zxv_export("site", zxv_callback(site_entry));
  zxv_export("values_fixed", zxv_callback(values_fixed));
  zxv_export("pack", zxv_callback(pack_entry));
}
