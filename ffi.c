/* LuaJIT FFI for the portable guest ABI. Typed views keep their backing
 * storage alive. No guest integer is ever treated as a host pointer. */
#include <zx.h>
#include "library.h"
#include "abi.h"
#include "ffi_types.h"

static zx_value c_state(zx_value object) {
  if (!lua_cdata(object)) {
    return library_error("cdata expected");
  }
  return lua_slot(object, 0);
}

static zx_value c_scalar(zx_value state, zx_value type, unsigned offset, zx_value value,
                         int write) {
  zx_value view = lua_slot(state, DATA_VIEW), at = zxv_number(offset),
           le = zxv_boolean(1);
  unsigned size = C_NUM(type, C_SIZE), kind = C_NUM(type, C_KIND);
  if (write && !is_kind(value, T_NUMBER)) {
    return library_error("numeric initializer expected");
  }
#define ACCESS(name)                                                                   \
  do {                                                                                 \
    if (write) {                                                                       \
      zxv_method3(view, "set" name, at, value, le);                                    \
      return undefined();                                                              \
    }                                                                                  \
    return zxv_method2(view, "get" name, at, le);                                      \
  } while (0)
  if (kind == C_FLOAT) {
    if (size == 4) {
      ACCESS("Float32");
    }
    ACCESS("Float64");
  }
  if (kind == C_UNSIGNED) {
    if (size == 1) {
      ACCESS("Uint8");
    }
    if (size == 2) {
      ACCESS("Uint16");
    }
    if (size == 4) {
      ACCESS("Uint32");
    }
  }
  if (kind == C_SIGNED) {
    if (size == 1) {
      ACCESS("Int8");
    }
    if (size == 2) {
      ACCESS("Int16");
    }
    if (size == 4) {
      ACCESS("Int32");
    }
  }
#undef ACCESS
  if (size == 8 && kind <= C_UNSIGNED) {
    if (write) {
      double n = trunc(zxv_as_number(value));
      zxv_method3(view, "setUint32", at, value, le);
      zxv_method3(view, "setUint32", zxv_number(offset + 4),
                  zxv_number(floor(n / 4294967296.0)), le);
      return undefined();
    }
    zx_value high = kind == C_SIGNED
                        ? zxv_method2(view, "getInt32", zxv_number(offset + 4), le)
                        : zxv_method2(view, "getUint32", zxv_number(offset + 4), le);
    return zxv_number(zxv_as_number(high) * 4294967296.0 +
                      zxv_as_number(zxv_method2(view, "getUint32", at, le)));
  }
  return library_error("scalar type expected");
}

static zx_value c_object(zx_value type, zx_value bytes, unsigned offset);

static zx_value c_member(zx_value context, zx_value args) {
  List list = list_of(args);
  zx_value obj = C_ARG(0), key = C_ARG(1), state = c_state(obj),
           type = lua_slot(state, DATA_TYPE);
  int write = zxv_truth(context);
  unsigned offset = C_NUM(state, DATA_OFFSET);
  if (C_NUM(type, C_KIND) == C_ARRAY && is_kind(key, T_NUMBER)) {
    zx_value element = lua_slot(type, C_ELEMENT);
    double i = zxv_as_number(key);
    if (!(i >= 0 && i == floor(i) &&
          i < C_NUM(type, C_SIZE) / C_NUM(element, C_SIZE))) {
      return library_error("array index out of bounds");
    }
    offset += (unsigned)i * C_NUM(element, C_SIZE);
    type = element;
  } else {
    zx_value field = c_field(type, key);
    if (is_nothing(field)) {
      zx_value meta = lua_slot(type, C_META);
      if (!is_nothing(meta)) {
        zx_value handler = c_get(meta, write ? "__newindex" : "__index");
        if (is_kind(handler, T_FUNCTION)) {
          return zxv_call(handler, args);
        }
        if (lua_is_table(handler)) {
          if (write) {
            zxv_table_set(handler, key, C_ARG(2));
          }
          return zxv_table_get(handler, key);
        }
      }
      return library_error("unknown cdata member");
    }
    offset += C_NUM(field, 2);
    type = lua_slot(field, 1);
  }
  if (C_NUM(type, C_KIND) >= C_ARRAY && !write) {
    return c_object(type, lua_slot(state, DATA_BYTES), offset);
  }
  return c_scalar(state, type, offset, C_ARG(2), write);
}

static zx_value c_new(zx_value context, zx_value args);

static zx_value c_object(zx_value type, zx_value bytes, unsigned offset) {
  zx_value obj = zxv_call1(zx_import("./base.c", "newproxy"), zxv_boolean(1));
  zx_value state = lua_slot(obj, 0), meta = lua_slot(state, 0);
  zxv_set(state, zxv_string("[[ziran/lua:cdata]]"), zxv_boolean(1));
  lua_store(state, DATA_TYPE, type);
  lua_store(state, DATA_BYTES, bytes);
  lua_store(state, DATA_OFFSET, zxv_number(offset));
  if (is_nothing(bytes)) {
    c_put(meta, "__call", zxv_bind(c_new, undefined()));
    lua_store(state, DATA_NUMBER, lua_slot(type, C_ID));
  } else {
    lua_store(state, DATA_VIEW,
              zxv_new_data_view(zxv_get(bytes, zxv_string("buffer"))));
    c_put(meta, "__index", zxv_bind(c_member, zxv_boolean(0)));
    c_put(meta, "__newindex", zxv_bind(c_member, zxv_boolean(1)));
    zx_value custom = lua_slot(type, C_META);
    if (!is_nothing(custom)) {
      c_put(meta, "__gc", c_get(custom, "__gc"));
    }
  }
  return obj;
}

static int c_variable(zx_value spec) {
  if (is_kind(spec, T_STRING)) {
    for (unsigned i = 0; i < zxv_length(spec); i++) {
      if (zxv_char_code(spec, i) == '?') {
        return 1;
      }
    }
  }
  return 0;
}

static int c_extent(zx_value args, List list) {
  double n = library_check_number(args, list, 1, "new");
  if (!(n >= 0 && n <= INT_MAX && n == floor(n))) {
    library_error("invalid element count");
  }
  return (int)n;
}

static zx_value c_new(zx_value context, zx_value args) {
  (void)context;
  List list = list_of(args);
  zx_value spec = C_ARG(0);
  int variable = c_variable(spec);
  zx_value type = c_resolve(spec, variable ? c_extent(args, list) : -1);
  unsigned start = variable ? 2 : 1, size = C_NUM(type, C_SIZE),
           kind = C_NUM(type, C_KIND);
  zx_value obj = c_object(type, zxv_new_bytes(zxv_number(size)), 0),
           state = c_state(obj);
  unsigned count = list_total(list) - start;
  if (kind < C_ARRAY) {
    if (count > 1) {
      return library_error("too many initializers");
    }
    if (count) {
      c_scalar(state, type, 0, C_ARG(start), 1);
    }
    lua_store(state, DATA_NUMBER, c_scalar(state, type, 0, undefined(), 0));
    return obj;
  }
  zx_value fields = lua_slot(type, C_FIELDS), element = lua_slot(type, C_ELEMENT);
  unsigned limit =
      kind == C_ARRAY ? size / C_NUM(element, C_SIZE) : (unsigned)zxv_length(fields);
  zx_value first_value = C_ARG(start);
  int table = lua_is_table(first_value);
  if (kind == C_ARRAY && C_NUM(element, C_SIZE) == 1 &&
      is_kind(first_value, T_STRING)) {
    zx_value bytes = lua_slot(state, DATA_BYTES);
    for (unsigned i = 0; i < size && i < zxv_length(first_value); i++) {
      lua_store(bytes, i, zxv_number(zxv_char_code(first_value, i)));
    }
    return obj;
  }
  if (!table && count > limit) {
    return library_error("too many initializers");
  }
  if (!count) {
    return obj;
  }
  for (unsigned i = 0; i < limit; i++) {
    zx_value field = kind == C_ARRAY ? undefined() : lua_slot(fields, i);
    zx_value item = kind == C_ARRAY ? element : lua_slot(field, 1);
    unsigned offset = kind == C_ARRAY ? i * C_NUM(item, C_SIZE) : C_NUM(field, 2);
    zx_value v;
    if (table) {
      v = zxv_table_get(first_value, zxv_number(i + 1));
      if (library_is_nil(v) && kind == C_STRUCT) {
        v = zxv_table_get(first_value, lua_slot(field, 0));
      }
      if (library_is_nil(v)) {
        continue;
      }
    } else if (i < count) {
      v = C_ARG(start + i);
    } else if (count == 1 && kind == C_ARRAY) {
      v = first_value;
    } else {
      break;
    }
    c_scalar(state, item, offset, v, 1);
  }
  return obj;
}

static zx_value c_typeof(zx_value context, zx_value args) {
  List list = list_of(args);
  zx_value type = c_resolve(C_ARG(0), -1);
  if (zxv_truth(context)) {
    zx_value meta = C_ARG(1);
    if (!lua_is_table(meta) || C_NUM(type, C_KIND) != C_STRUCT) {
      return library_error("struct and metatable expected");
    }
    if (!is_nothing(lua_slot(type, C_META))) {
      return library_error("cannot change a protected metatable");
    }
    lua_store(type, C_META, meta);
  }
  return c_object(type, undefined(), 0);
}

static zx_value c_measure(zx_value context, zx_value args) {
  List list = list_of(args);
  zx_value spec = C_ARG(0);
  zx_value t = c_resolve(spec, c_variable(spec) ? c_extent(args, list) : -1);
  unsigned op = (unsigned)zxv_as_number(context);
  if (op == C_FIELDS) {
    zx_value field = c_field(t, C_ARG(1));
    return is_nothing(field) ? library_none() : lua_slot(field, 2);
  }
  if (op == C_ID) {
    zx_value obj = C_ARG(1);
    return zxv_boolean(lua_is_proxy(obj) &&
                       zxv_same(lua_slot(lua_slot(obj, 0), DATA_TYPE), t));
  }
  return lua_slot(t, op);
}

static zx_value c_info(zx_value context, zx_value args) {
  (void)context;
  List list = list_of(args);
  double i = library_check_number(args, list, 0, "typeinfo");
  if (!(i >= 1 && i <= next_id && floor(i) == i)) {
    return library_none();
  }
  zx_value t = lua_slot(by_id, i), info = c_table();
  c_put(info, "size", lua_slot(t, C_SIZE));
  c_put(info, "info", lua_slot(t, C_KIND));
  return info;
}

static zx_value c_gc(zx_value context, zx_value args) {
  (void)context;
  List list = list_of(args);
  zx_value obj = C_ARG(0), state = c_state(obj);
  c_put(lua_slot(state, 0), "__gc", C_ARG(1));
  return obj;
}

static unsigned c_count(zx_value n, unsigned limit) {
  if (!is_kind(n, T_NUMBER)) {
    library_error("byte count expected");
  }
  double size = zxv_as_number(n);
  if (!(size >= 0 && size <= limit && size == floor(size))) {
    library_error("byte count out of bounds");
  }
  return (unsigned)size;
}

static zx_value c_memory(zx_value context, zx_value args) {
  List list = list_of(args);
  zx_value state = c_state(C_ARG(0)), bytes = lua_slot(state, DATA_BYTES),
           second = C_ARG(1), third = C_ARG(2);
  unsigned offset = C_NUM(state, DATA_OFFSET),
           size = C_NUM(lua_slot(state, DATA_TYPE), C_SIZE);
  if (is_nothing(bytes)) {
    return library_error("data expected");
  }
  int op = (int)zxv_as_number(context);
  if (op == 0) {
    unsigned n = 0;
    if (library_is_nil(second)) {
      while (n < size && zxv_as_number(lua_slot(bytes, offset + n))) {
        n++;
      }
    } else {
      n = c_count(second, size);
    }
    char *data = malloc(n ? n : 1);
    for (unsigned i = 0; i < n; i++) {
      data[i] = (char)zxv_as_number(lua_slot(bytes, offset + i));
    }
    zx_value result = zxv_bytes_from(data, n);
    free(data);
    return result;
  }
  if (op == 1) {
    unsigned n = c_count(second, size);
    zx_value value = library_is_nil(third) ? zxv_number(0) : third;
    for (unsigned i = 0; i < n; i++) {
      lua_store(bytes, offset + i, value);
    }
  } else {
    int text = is_kind(second, T_STRING);
    zx_value source = text ? undefined() : c_state(second);
    unsigned available = text ? (unsigned)zxv_length(second) + 1
                              : C_NUM(lua_slot(source, DATA_TYPE), C_SIZE);
    unsigned n =
        c_count(text && library_is_nil(third) ? zxv_number(available) : third, size);
    if (n > available) {
      return library_error("read past source");
    }
    for (unsigned i = 0; i < n; i++) {
      zx_value value =
          text ? zxv_number(i + 1 == available ? 0 : zxv_char_code(second, i))
               : lua_slot(lua_slot(source, DATA_BYTES), C_NUM(source, DATA_OFFSET) + i);
      lua_store(bytes, offset + i, value);
    }
  }
  return library_none();
}

static zx_value c_namespaces, c_math, c_module;
static int c_errno_value;

static zx_value c_errno(zx_value context, zx_value args) {
  (void)context;
  List list = list_of(args);
  int old = c_errno_value;
  if (list_total(list)) {
    c_errno_value = (int)library_check_number(args, list, 0, "errno");
  }
  return zxv_number(old);
}

static zx_value c_abi(zx_value context, zx_value args) {
  (void)context;
  List list = list_of(args);
  zx_value name = library_check_string(args, list, 0, "abi");
  return zxv_boolean(
      zxv_same(name, library_text("64bit")) || zxv_same(name, library_text("le")) ||
      zxv_same(name, library_text("fpu")) || zxv_same(name, library_text("hardfp")) ||
      zxv_same(name, library_text("gc64")));
}

static zx_value c_call(zx_value signature, zx_value args) {
  List list = list_of(args);
  zx_value parameters = lua_slot(signature, 1), fn = lua_slot(signature, 2);
  unsigned count = (unsigned)zxv_length(parameters);
  if (count != list_total(list)) {
    return library_error("wrong number of C arguments");
  }
  zx_value values = zxv_array();
  for (unsigned i = 0; i < count; i++) {
    zx_value arg = C_ARG(i);
    if (lua_is_proxy(arg)) {
      arg = lua_slot(c_state(arg), DATA_NUMBER);
    }
    if (!is_kind(arg, T_NUMBER)) {
      return library_error("numeric C argument expected");
    }
    if (C_NUM(lua_slot(parameters, i), C_KIND) != C_FLOAT) {
      arg = zxv_number(trunc(zxv_as_number(arg)));
    }
    lua_store(values, i, arg);
  }
  zx_value result = first(zxv_call(fn, values));
  return C_NUM(lua_slot(signature, 0), C_KIND) == C_FLOAT
             ? result
             : zxv_number(trunc(zxv_as_number(result)));
}

static zx_value c_lookup(zx_value context, zx_value args) {
  List list = list_of(args);
  zx_value key = C_ARG(1), signature = zxv_table_get(declarations, key);
  if (is_nothing(signature)) {
    return library_error("missing declaration for C symbol");
  }
  zx_value fn = zxv_table_get(c_math, key);
  if (!is_kind(fn, T_FUNCTION) ||
      (zxv_truth(context) && !zxv_same(key, library_text("abs")))) {
    return library_error("unavailable C symbol");
  }
  return zxv_bind(c_call, zxv_list(lua_slot(signature, 0), lua_slot(signature, 1), fn));
}

static zx_value c_namespace(int libc) {
  zx_value ns = c_table(), meta = c_table();
  c_put(meta, "__index", zxv_bind(c_lookup, zxv_boolean(libc)));
  zxv_table_set_meta(ns, meta);
  return ns;
}

static zx_value c_load(zx_value context, zx_value args) {
  (void)context;
  List list = list_of(args);
  zx_value name = library_check_string(args, list, 0, "load");
  zx_value ns = zxv_table_get(c_namespaces, name);
  if (is_nothing(ns)) {
    return library_error("unavailable C library");
  }
  return ns;
}

static zx_value c_def(zx_value context, zx_value args) {
  (void)context;
  List list = list_of(args);
  char *text = zxv_utf8(library_check_string(args, list, 0, "cdef"));
  const char *p = text;
  c_space(&p);
  while (*p) {
    const char *start = p;
    zx_value first_word = c_word(&p);
    int alias = zxv_same(first_word, library_text("typedef"));
    if (!alias) {
      p = start;
    }
    zx_value t = c_base(&p, 0);
    if (!alias && c_take(&p, ';')) {
      c_space(&p);
      continue;
    }
    zx_value name = c_word(&p);
    if (alias) {
      zxv_table_set(types, name, c_array(t, &p, -1));
    } else {
      c_expect(&p, '(');
      zx_value parameters = zxv_array();
      if (!c_take(&p, ')')) {
        do {
          zx_value param = c_base(&p, 0);
          lua_store(parameters, zxv_length(parameters), param);
          c_space(&p);
          if (c_letter(*p)) {
            c_word(&p);
          }
        } while (c_take(&p, ','));
        c_expect(&p, ')');
      }
      zxv_table_set(declarations, name, zxv_list(t, parameters));
    }
    c_space(&p);
    if (*p) {
      c_expect(&p, ';');
    }
    c_space(&p);
  }
  free(text);
  return library_none();
}

static const LuaLibraryEntry c_functions[] = {
    {"abi", c_abi},     {"new", c_new}, {"cast", c_new},      {"cdef", c_def},
    {"errno", c_errno}, {"gc", c_gc},   {"typeinfo", c_info}, {"load", c_load}};

static zx_value c_open(zx_value context, zx_value args) {
  (void)context;
  if (lua_is_table(c_module)) {
    return c_module;
  }
  c_init();
  c_math = lua_slot(args, 0);
  c_module = library_table(c_functions, sizeof c_functions / sizeof c_functions[0]);
  c_put(c_module, "os", library_text(LUA_ABI_OS));
  c_put(c_module, "arch", library_text(LUA_ABI_ARCH));
  c_put(c_module, "typeof", zxv_bind(c_typeof, zxv_boolean(0)));
  c_put(c_module, "metatype", zxv_bind(c_typeof, zxv_boolean(1)));
  c_put(c_module, "sizeof", zxv_bind(c_measure, zxv_number(C_SIZE)));
  c_put(c_module, "alignof", zxv_bind(c_measure, zxv_number(C_ALIGN)));
  c_put(c_module, "offsetof", zxv_bind(c_measure, zxv_number(C_FIELDS)));
  c_put(c_module, "istype", zxv_bind(c_measure, zxv_number(C_ID)));
  c_put(c_module, "string", zxv_bind(c_memory, zxv_number(0)));
  c_put(c_module, "fill", zxv_bind(c_memory, zxv_number(1)));
  c_put(c_module, "copy", zxv_bind(c_memory, zxv_number(2)));
  c_namespaces = c_table();
  c_put(c_namespaces, "m", c_namespace(0));
  c_put(c_namespaces, "c", c_namespace(1));
  c_put(c_module, "C", c_namespace(0));
  return c_module;
}

static void zx_module_init(void) {
  zxv_export("open", zxv_bind(c_open, undefined()));
}
