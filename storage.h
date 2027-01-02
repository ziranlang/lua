/* Lua's storage model is module data. The engine sees only ordinary arrays,
 * strings and calls; it never recognizes these brands or selects these rules. */
#ifndef ZIRAN_LUA_STORAGE_H
#define ZIRAN_LUA_STORAGE_H
#include <string.h>

enum { LUA_STORAGE_BRAND = 1515736149, LUA_STORAGE_TABLE = 1 };

/* Keep these operations in the caller. A table lookup reads several slots,
 * each of which would otherwise need its own image call and argument frame.
 * The brand check takes a stable value, never an expression with effects. */
#define lua_slot(value, index) zxv_get((value), zxv_number((double)(unsigned)(index)))
#define lua_store(value, index, item)                                                  \
  zxv_set((value), zxv_number((double)(unsigned)(index)), (item))
#define lua_is_table(value)                                                            \
  ((int)zxv_value_type(value) == T_ARRAY && zxv_length(value) == 5.0 &&                \
   zxv_same(lua_slot(value, 0), zxv_number(LUA_STORAGE_BRAND)))

/* A proxy is opaque to Lua. Its state carries the per-object metatable. */
static int lua_is_proxy(zx_value value) {
  return (int)zxv_value_type(value) == T_ARRAY && zxv_length(value) == 1 &&
         zxv_same(zxv_get(value, zxv_string("[[ziran/lua:proxy]]")), zxv_boolean(1));
}

static int lua_value_type(zx_value value) {
  return lua_is_table(value) ? T_TABLE : (int)zxv_value_type(value);
}

/* Keep the byte hash in the caller when the key type is already known. */
#define LUA_STRING_HASH(key, hash)                                                     \
  do {                                                                                 \
    unsigned units = (unsigned)zxv_length(key);                                        \
    hash = 2166136261u;                                                                \
    for (unsigned i = 0; i < units; i++) {                                             \
      hash = (hash ^ (unsigned)zxv_char_code(key, (double)i)) * 16777619u;             \
    }                                                                                  \
  } while (0)

/* The hash spans retain deleted keys so next can advance after deletion. */
static unsigned lua_key_hash(zx_value key) {
  int type = (int)zxv_value_type(key);
  if (type == T_NUMBER || type == T_BOOLEAN) {
    double number = zxv_as_number(key);
    if (number >= 0.0 && number < 4294967296.0) {
      return (unsigned)number;
    }
    if (!isfinite(number)) {
      return 0;
    }
    double whole = floor(fabs(number));
    return (unsigned)fmod(whole, 4294967296.0);
  }
  if (type == T_STRING) {
    unsigned hash;
    LUA_STRING_HASH(key, hash);
    return hash;
  }
  return (unsigned)fmod(zxv_value_id(key), 4294967296.0);
}

/* Test both absent tags with one evaluation, including for table reads. */
#define lua_absent(value)                                                              \
  ((((1u << T_VOID) | (1u << T_NULL)) & (1u << (unsigned)zxv_value_type(value))) != 0)

static zx_value lua_table_new(zx_value array_hint, zx_value record_hint) {
  double n = zxv_as_number(array_hint), h = zxv_as_number(record_hint);
  if (!(n >= 0.0 && n <= 1000000.0 && h >= 0.0 && h <= 1000000.0)) {
    zxv_throw(zxv_string("table size overflow"));
  }
  zx_value dense = zxv_array();
  if (n > 0.0) {
    lua_store(dense, (unsigned)n - 1, zxv_undefined());
  }
  zx_value none = zxv_undefined();
  if (h <= 2.0) {
    /* The common small table needs no resizing and no linear memory. */
    return zxv_list(zxv_number(LUA_STORAGE_BRAND), dense,
                    zxv_list(none, none, none, none), zxv_list(none, none, none, none),
                    none);
  }
  zx_value keys = zxv_array(), values = zxv_array();
  unsigned capacity = 8;
  while ((double)(capacity / 2) < h) {
    capacity *= 2;
  }
  lua_store(keys, capacity - 1, none);
  lua_store(values, capacity - 1, none);
  return zxv_list(zxv_number(LUA_STORAGE_BRAND), dense, keys, values, none);
}

/* Keep the bounded probe inline for reads with an already typed key.
 * The capacity is the miss sentinel when every slot is occupied. */
#define LUA_HASH_SLOT(keys, key, hash, slot)                                           \
  do {                                                                                 \
    unsigned width = (unsigned)zxv_length(keys);                                       \
    unsigned at = (hash) & (width - 1);                                                \
    slot = width;                                                                      \
    for (unsigned count = 0; count < width; count++) {                                 \
      zx_value found = lua_slot(keys, at);                                             \
      if (lua_absent(found) || zxv_same(found, key)) {                                 \
        slot = at;                                                                     \
        break;                                                                         \
      }                                                                                \
      at = (at + 1) & (width - 1);                                                     \
    }                                                                                  \
  } while (0)

static unsigned lua_hash_slot(zx_value keys, zx_value key, unsigned hash) {
  unsigned slot;
  LUA_HASH_SLOT(keys, key, hash, slot);
  return slot;
}

/* Dense storage has at most one million slots. Check the bounds before
 * converting so even a sparse, infinite or NaN key is safe to test. */
#define lua_index_in_range(index, limit)                                               \
  ((index) >= 1.0 && (index) <= (limit) && (double)(unsigned)(index) == (index))
#define lua_dense_contains(dense, index) lua_index_in_range(index, zxv_length(dense))

static zx_value lua_table_get(zx_value table, zx_value key) {
  if (!lua_is_table(table) || lua_absent(key)) {
    return zxv_undefined();
  }
  zx_value dense = lua_slot(table, 1);
  if ((int)zxv_value_type(key) == T_NUMBER) {
    double index = zxv_as_number(key);
    if (lua_dense_contains(dense, index)) {
      return lua_slot(dense, (unsigned)index - 1);
    }
  }
  zx_value keys = lua_slot(table, 2);
  unsigned slot = lua_hash_slot(keys, key, lua_key_hash(key));
  return slot < (unsigned)zxv_length(keys) ? lua_slot(lua_slot(table, 3), slot)
                                           : zxv_undefined();
}

/* Make room for another key. Deleted keys are dropped here, so a table that
 * keeps replacing its keys stays small and does not keep them alive. The new
 * spans leave at least half of their slots for keys to come. */
static void lua_hash_grow(zx_value table) {
  zx_value old_keys = lua_slot(table, 2), old_values = lua_slot(table, 3);
  unsigned length = (unsigned)zxv_length(old_keys), capacity = length, used = 0;
  for (unsigned i = 0; i < length; i++) {
    used += !lua_absent(lua_slot(old_values, i));
  }
  if (used > capacity / 4) {
    capacity *= 2;
  }
  while (capacity > 8 && used < capacity / 16) {
    capacity /= 2;
  }
  zx_value keys = zxv_array(), values = zxv_array();
  lua_store(keys, capacity - 1, zxv_undefined());
  lua_store(values, capacity - 1, zxv_undefined());
  for (unsigned i = 0; i < length; i++) {
    zx_value value = lua_slot(old_values, i);
    if (!lua_absent(value)) {
      zx_value key = lua_slot(old_keys, i);
      unsigned slot = lua_hash_slot(keys, key, lua_key_hash(key));
      lua_store(keys, slot, key);
      lua_store(values, slot, value);
    }
  }
  lua_store(table, 2, keys);
  lua_store(table, 3, values);
}

/* Whether a new key would land far from its first slot in a table that is
 * more than half full. Growing it then keeps every search short. A large table
 * is judged by 64 slots, spread by an odd step so no key pattern lines up with
 * them; counting every slot would make each such key cost the whole table. */
static int lua_hash_crowded(zx_value keys, unsigned slot, unsigned hash) {
  unsigned capacity = (unsigned)zxv_length(keys), used = 0;
  if (((slot - hash) & (capacity - 1)) < 4) {
    return 0;
  }
  unsigned count = capacity < 64 ? capacity : 64;
  for (unsigned i = 0; i < count; i++) {
    used += !lua_absent(lua_slot(keys, (hash + i * 2654435769u) & (capacity - 1)));
  }
  return used > count / 2;
}

static void lua_table_set(zx_value table, zx_value key, zx_value value) {
  if (!lua_is_table(table)) {
    zxv_throw(zxv_string("table expected"));
  }
  if (lua_absent(key)) {
    zxv_throw(zxv_string("table index is nil"));
  }
  int type = (int)zxv_value_type(key);
  double index = type == T_NUMBER ? zxv_as_number(key) : -1.0;
  if (type == T_NUMBER && isnan(index)) {
    zxv_throw(zxv_string("table index is NaN"));
  }
  if (lua_absent(value)) {
    value = zxv_undefined();
  }
  zx_value dense = lua_slot(table, 1);
  double size = zxv_length(dense);
  if (lua_index_in_range(index, 1000000.0) &&
      (index <= size || (index == size + 1.0 && !lua_absent(value)))) {
    lua_store(dense, (unsigned)index - 1, value);
    /* Only a newly appended index can still have a sparse entry. */
    if (index <= size) {
      return;
    }
    zx_value keys = lua_slot(table, 2);
    unsigned slot = lua_hash_slot(keys, key, lua_key_hash(key));
    if (slot < (unsigned)zxv_length(keys) && !lua_absent(lua_slot(keys, slot))) {
      lua_store(lua_slot(table, 3), slot, zxv_undefined());
    }
    return;
  }
  unsigned hash = lua_key_hash(key);
  for (;;) {
    zx_value keys = lua_slot(table, 2);
    unsigned slot = lua_hash_slot(keys, key, hash);
    if (slot < (unsigned)zxv_length(keys) &&
        !(!lua_absent(value) && lua_absent(lua_slot(keys, slot)) &&
          lua_hash_crowded(keys, slot, hash))) {
      if (!lua_absent(value) || !lua_absent(lua_slot(keys, slot))) {
        lua_store(keys, slot, key);
        lua_store(lua_slot(table, 3), slot, value);
      }
      return;
    }
    if (lua_absent(value)) {
      /* Clearing a key that is not there must not move the others: a
       * traversal may be under way. */
      return;
    }
    lua_hash_grow(table);
  }
}

static double lua_table_length(zx_value table) {
  unsigned high = (unsigned)zxv_length(lua_slot(table, 1)), low = 0;
  if (high && lua_absent(lua_table_get(table, zxv_number((double)high)))) {
    while (high - low > 1) {
      unsigned middle = low + (high - low) / 2;
      if (lua_absent(lua_table_get(table, zxv_number((double)middle)))) {
        high = middle;
      } else {
        low = middle;
      }
    }
    return (double)low;
  }
  low = high;
  high = high ? high * 2 : 1;
  while (!lua_absent(lua_table_get(table, zxv_number((double)high)))) {
    low = high;
    if (high > 1073741823u) {
      return (double)low;
    }
    high *= 2;
  }
  while (high - low > 1) {
    unsigned middle = low + (high - low) / 2;
    if (lua_absent(lua_table_get(table, zxv_number((double)middle)))) {
      high = middle;
    } else {
      low = middle;
    }
  }
  return (double)low;
}

static zx_value lua_table_entry(zx_value table, zx_value key) {
  zx_value dense = lua_slot(table, 1), keys = lua_slot(table, 2);
  unsigned length = (unsigned)zxv_length(dense), capacity = (unsigned)zxv_length(keys);
  unsigned at = 0;
  if (!lua_absent(key)) {
    int found = 0;
    if ((int)zxv_value_type(key) == T_NUMBER) {
      double index = zxv_as_number(key);
      if (lua_index_in_range(index, (double)length)) {
        at = (unsigned)index;
        found = 1;
      }
    }
    if (!found) {
      unsigned slot = lua_hash_slot(keys, key, lua_key_hash(key));
      if (slot >= capacity || lua_absent(lua_slot(keys, slot))) {
        zxv_throw(zxv_string("invalid key to 'next'"));
      }
      at = length + slot + 1;
    }
  }
  for (; at < length + capacity; at++) {
    zx_value next_key =
        at < length ? zxv_number((double)at + 1.0) : lua_slot(keys, at - length);
    zx_value item =
        at < length ? lua_slot(dense, at) : lua_slot(lua_slot(table, 3), at - length);
    if (!lua_absent(next_key) && !lua_absent(item)) {
      zx_value pair[2] = {next_key, item};
      return zxv_array_from(pair, 2);
    }
  }
  return zxv_undefined();
}

static zx_value lua_value_meta(zx_value value) {
  if (lua_is_proxy(value)) {
    return lua_slot(lua_slot(value, 0), 0);
  }
  if (lua_is_table(value)) {
    return lua_slot(value, 4);
  }
  zx_value metadata = zx_import("./state.c", "metadata");
  zx_value keys = lua_slot(metadata, 0), values = lua_slot(metadata, 1);
  int type = (int)zxv_value_type(value);
  zx_value key = type == T_USERDATA ? value : zxv_number((double)type);
  for (unsigned i = 0; i < (unsigned)zxv_length(keys); i++) {
    if (zxv_same(lua_slot(keys, i), key)) {
      return lua_slot(values, i);
    }
  }
  return zxv_undefined();
}

static zx_value weak_handle(zx_value value) {
  zx_value constructor = zxv_builtin(109);
  return zxv_construct(constructor, zxv_list(value), constructor);
}

/* A metatable can acquire or lose __mode after attachment. Track its users
 * weakly and compact dead handles even if Lua never requests a collection. */
static void track_metatable_user(zx_value table) {
  zx_value registry = zx_import("./state.c", "weak_tables");
  zx_value handles = lua_slot(registry, 0);
  unsigned count = (unsigned)zxv_length(handles);
  if (count >= 256 && (lua_absent(lua_slot(registry, 1)) ||
                       count >= zxv_as_number(lua_slot(registry, 1)))) {
    zx_value live = zxv_array();
    for (unsigned i = 0; i < count; i++) {
      zx_value handle = lua_slot(handles, i);
      if (!lua_absent(zxv_method0(handle, "deref"))) {
        lua_store(live, zxv_length(live), handle);
      }
    }
    handles = live;
    lua_store(registry, 0, handles);
    lua_store(registry, 1, zxv_number(256 + 2 * zxv_length(live)));
  }
  lua_store(handles, zxv_length(handles), weak_handle(table));
  zxv_set(table, zxv_string("[[ziran/lua:weak]]"), zxv_boolean(1));
}

static void lua_value_set_meta(zx_value value, zx_value meta) {
  if (lua_is_proxy(value)) {
    lua_store(lua_slot(value, 0), 0, meta);
    return;
  }
  if (lua_is_table(value)) {
    lua_store(value, 4, meta);
    if (lua_is_table(meta) &&
        !zxv_truth(zxv_get(value, zxv_string("[[ziran/lua:weak]]")))) {
      track_metatable_user(value);
    }
    return;
  }
  zx_value metadata = zx_import("./state.c", "metadata");
  zx_value keys = lua_slot(metadata, 0), values = lua_slot(metadata, 1);
  int type = (int)zxv_value_type(value);
  zx_value key = type == T_USERDATA ? value : zxv_number((double)type);
  unsigned count = (unsigned)zxv_length(keys);
  for (unsigned i = 0; i < count; i++) {
    if (zxv_same(lua_slot(keys, i), key)) {
      lua_store(values, i, meta);
      return;
    }
  }
  lua_store(keys, count, key);
  lua_store(values, count, meta);
}

static int lua_is_pack(zx_value value) {
  /* No table ever has this mark. */
  return (int)zxv_value_type(value) == T_ARRAY &&
         zxv_same(zxv_get(value, zxv_string("[[ziran/lua:pack]]")), zxv_boolean(1));
}

static zx_value lua_pack(zx_value values) {
  zxv_set(values, zxv_string("[[ziran/lua:pack]]"), zxv_boolean(1));
  return values;
}

/* Most text from other languages is long and plain ASCII without a NUL, whose
 * bytes are its characters. Read it at once: asking for every character costs far
 * more than the check. Other text answers undefined. */
static zx_value lua_plain_bytes(zx_value value, unsigned length) {
  if (length < 16) {
    return zxv_undefined();
  }
  char *bytes = zxv_utf8(value);
  if (!bytes) {
    return zxv_undefined();
  }
  int plain = strlen(bytes) == length;
  const unsigned *words = (const unsigned *)bytes;
  unsigned at = 0;
  for (; plain && at < length / 4; at++) {
    plain = !(words[at] & 0x80808080u);
  }
  for (at *= 4; plain && at < length; at++) {
    plain = (unsigned char)bytes[at] < 0x80;
  }
  zx_value result = plain ? zxv_bytes_from(bytes, length) : zxv_undefined();
  free(bytes);
  return result;
}

static zx_value lua_text_bytes(zx_value value) {
  unsigned length = (unsigned)zxv_length(value);
  zx_value plain = lua_plain_bytes(value, length);
  if (!zxv_equal(plain, zxv_undefined())) {
    return plain;
  }
  unsigned char *bytes = malloc((size_t)length * 3 + 1);
  unsigned count = 0;
  for (unsigned i = 0; i < length; i++) {
    unsigned code = (unsigned)zxv_char_code(value, (double)i);
    if (code >= 0xd800 && code <= 0xdbff && i + 1 < length) {
      unsigned low = (unsigned)zxv_char_code(value, (double)i + 1.0);
      if (low >= 0xdc00 && low <= 0xdfff) {
        code = 0x10000 + ((code - 0xd800) << 10) + low - 0xdc00;
        i++;
      }
    }
    if (code >= 0xd800 && code <= 0xdfff) {
      code = 0xfffd;
    }
    if (code < 0x80) {
      bytes[count++] = (unsigned char)code;
    } else if (code < 0x800) {
      bytes[count++] = (unsigned char)(0xc0 | (code >> 6));
      bytes[count++] = (unsigned char)(0x80 | (code & 63));
    } else if (code < 0x10000) {
      bytes[count++] = (unsigned char)(0xe0 | (code >> 12));
      bytes[count++] = (unsigned char)(0x80 | ((code >> 6) & 63));
      bytes[count++] = (unsigned char)(0x80 | (code & 63));
    } else {
      bytes[count++] = (unsigned char)(0xf0 | (code >> 18));
      bytes[count++] = (unsigned char)(0x80 | ((code >> 12) & 63));
      bytes[count++] = (unsigned char)(0x80 | ((code >> 6) & 63));
      bytes[count++] = (unsigned char)(0x80 | (code & 63));
    }
  }
  zx_value result = zxv_bytes_from(bytes, count);
  free(bytes);
  return result;
}

/* Names and literals come back all the time, so the latest short text in each
 * place keeps its bytes. The shared cell lets every family reuse conversions
 * and lets the linker share this helper instead of keeping per-unit state. */
enum { LUA_SHORT_TEXT = 64, LUA_TEXTS = 64 };

static zx_value lua_as_bytes(zx_value value) {
  if ((int)zxv_value_type(value) != T_STRING || zxv_is_bytes(value)) {
    return value;
  }
  double length = zxv_length(value);
  if (!(length > 0.0 && length <= LUA_SHORT_TEXT)) {
    return lua_text_bytes(value);
  }
  zx_value texts = zx_import("./state.c", "texts");
  if (zxv_length(texts) == 0.0) {
    lua_store(texts, LUA_TEXTS * 2 - 1, zxv_undefined());
  }
  unsigned at = 2 * (((unsigned)length * 31u +
                      (unsigned)zxv_char_code(value, length - 1.0) * 17u +
                      (unsigned)zxv_char_code(value, 0.0)) &
                     (LUA_TEXTS - 1));
  if (zxv_same(lua_slot(texts, at), value)) {
    return lua_slot(texts, at + 1);
  }
  zx_value bytes = lua_text_bytes(value);
  lua_store(texts, at, value);
  lua_store(texts, at + 1, bytes);
  return bytes;
}

/* The text a Lua string means to other languages. Valid UTF-8 becomes text,
 * embedded NULs included. Bytes that are not UTF-8 stay exactly as they are,
 * so no byte is replaced or lost, and other values pass through. */
static zx_value lua_as_text(zx_value value) {
  if ((int)zxv_value_type(value) != T_STRING || !zxv_is_bytes(value)) {
    return value;
  }
  unsigned length = (unsigned)zxv_length(value);
  char *bytes = zxv_utf8(value);
  if (!bytes) {
    zxv_throw(zxv_string("not enough memory"));
    return zxv_undefined();
  }
  zx_value text = zxv_string_from_utf8(bytes, length);
  free(bytes);
  /* Decoding replaces what it cannot read with U+FFFD. Text that has one is
   * valid only when it encodes back to the same bytes. */
  if (zxv_find(text, zxv_string("\357\277\275"), 0.0) >= 0.0 &&
      !zxv_same(lua_as_bytes(text), value)) {
    return value;
  }
  return text;
}

static zx_value lua_literal_bytes(zx_value value) {
  if ((int)zxv_value_type(value) != T_STRING || zxv_is_bytes(value)) {
    return value;
  }
  unsigned length = (unsigned)zxv_length(value);
  zx_value plain = lua_plain_bytes(value, length);
  if (!zxv_equal(plain, zxv_undefined())) {
    return plain;
  }
  unsigned char *bytes = malloc((size_t)length + 1);
  for (unsigned i = 0; i < length; i++) {
    unsigned code = (unsigned)zxv_char_code(value, (double)i);
    if (code > 255) {
      free(bytes);
      return lua_as_bytes(value);
    }
    bytes[i] = (unsigned char)code;
  }
  zx_value result = zxv_bytes_from(bytes, length);
  free(bytes);
  return result;
}

static zx_value lua_sequence_length(zx_value value) {
  int type = lua_value_type(value);
  if (type == T_ARRAY && !lua_is_pack(value) && !lua_is_proxy(value)) {
    return zxv_number(zxv_length(value));
  }
  if (type == T_USERDATA) {
    /* Every view over binary storage shares this class, whatever its elements. */
    if (zxv_same(zxv_userdata_class(value), zxv_string("TypedArray"))) {
      return zxv_number(zxv_length(value));
    }
  }
  return zxv_undefined();
}

/* A tail request: brand, callee, argument count and up to three arguments.
 * A negative count means the fourth field holds the whole argument array. */
enum { LUA_TAIL_BRAND = 1515736150, LUA_TAIL_LENGTH = 7 };

/* The module entries record the name a tail call gave its callee. */
#ifndef LUA_TAIL_SITE
#define LUA_TAIL_SITE(fn, name) ((void)(name))
#endif

static zx_value lua_tail_request(zx_value function, zx_value arguments) {
  zx_value none = zxv_undefined();
  return zxv_list(zxv_number(LUA_TAIL_BRAND), function, zxv_number(-1.0), arguments,
                  none, none, none);
}

/* Only the Lua frontend declares functions that return a result pack. */
static int lua_is_function(zx_value function) {
  return zxv_result_type(function) == 254.0;
}

static zx_value lua_finish_call(zx_value result) {
  while ((int)zxv_value_type(result) == T_ARRAY &&
         zxv_length(result) == (double)LUA_TAIL_LENGTH &&
         zxv_same(lua_slot(result, 0), zxv_number(LUA_TAIL_BRAND))) {
    /* Empty the request before its callee can make another in its place. */
    zx_value fn = lua_slot(result, 1);
    double count = zxv_as_number(lua_slot(result, 2));
    zx_value a = lua_slot(result, 3), b = lua_slot(result, 4), c = lua_slot(result, 5);
    zx_value name = lua_slot(result, 6);
    zx_value none = zxv_undefined();
    lua_store(result, 6, none);
    lua_store(result, 1, none);
    lua_store(result, 3, none);
    lua_store(result, 4, none);
    lua_store(result, 5, none);
    if ((int)zxv_value_type(name) == T_STRING) {
      LUA_TAIL_SITE(fn, name);
    }
    result = count < 0.0    ? zxv_invoke_values(fn, a)
             : count == 0.0 ? zxv_call0(fn)
             : count == 1.0 ? zxv_call1(fn, a)
             : count == 2.0 ? zxv_call2(fn, a, b)
                            : zxv_call3(fn, a, b, c);
  }
  return result;
}

static zx_value lua_invoke(zx_value function, zx_value arguments) {
  return lua_finish_call(zxv_invoke_values(function, arguments));
}

/* Call result handling is a module boundary. Ordinary engine calls return
 * the value unchanged; only Lua callers follow the module's tail requests. */
static zx_value lua_call0(zx_value function) {
  return lua_finish_call(zxv_call0(function));
}

static zx_value lua_call1(zx_value function, zx_value a) {
  return lua_finish_call(zxv_call1(function, a));
}

static zx_value lua_call2(zx_value function, zx_value a, zx_value b) {
  return lua_finish_call(zxv_call2(function, a, b));
}

static zx_value lua_call3(zx_value function, zx_value a, zx_value b, zx_value c) {
  return lua_finish_call(zxv_call3(function, a, b, c));
}

#undef zxv_call0
#undef zxv_call1
#undef zxv_call2
#undef zxv_call3
#define zxv_call0 lua_call0
#define zxv_call1 lua_call1
#define zxv_call2 lua_call2
#define zxv_call3 lua_call3

#undef zxv_table_new
#undef zxv_table_get
#undef zxv_table_set
#undef zxv_table_length
#undef zxv_table_entry
#undef zxv_table_meta
#undef zxv_table_set_meta
#undef zxv_value_meta
#undef zxv_value_set_meta
#undef zxv_is_pack
#undef zxv_pack
#undef zxv_as_bytes
#undef zxv_as_literal_bytes
#undef zxv_as_text
#undef zxv_sequence_length
#undef zxv_tail_request
#undef zxv_invoke_values
#define zxv_table_new lua_table_new
#define zxv_table_get lua_table_get
#define zxv_table_set lua_table_set
#define zxv_table_length lua_table_length
#define zxv_table_entry lua_table_entry
#define zxv_table_meta lua_value_meta
#define zxv_table_set_meta lua_value_set_meta
#define zxv_value_meta lua_value_meta
#define zxv_value_set_meta lua_value_set_meta
#define zxv_is_pack lua_is_pack
#define zxv_pack lua_pack
#define zxv_as_bytes lua_as_bytes
#define zxv_as_literal_bytes lua_literal_bytes
#define zxv_as_text lua_as_text
#define zxv_sequence_length lua_sequence_length
#define zxv_tail_request lua_tail_request
#define zxv_invoke_values lua_invoke
#endif
