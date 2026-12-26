/* C types are interned within a Lua state. Field records pair a byte offset
 * with the field type. Arrays and records use the same storage as scalars. */
enum { C_KIND, C_SIZE, C_ALIGN, C_ELEMENT, C_FIELDS, C_ID, C_META };

enum { C_SIGNED, C_UNSIGNED, C_FLOAT, C_ARRAY, C_STRUCT };

static zx_value types, by_id, declarations;
static unsigned next_id;
#define C_NUM(t, i) ((unsigned)zxv_as_number(lua_slot(t, i)))
#define C_ARG(i) library_argument(args, list, i)

static zx_value c_table(void) {
  return zxv_table_new(zxv_number(0), zxv_number(4));
}

static void c_put(zx_value t, const char *key, zx_value value) {
  zxv_table_set(t, library_text(key), value);
}

static zx_value c_get(zx_value t, const char *key) {
  return zxv_table_get(t, library_text(key));
}

static zx_value c_type(unsigned kind, unsigned size, unsigned align, zx_value element,
                       zx_value fields) {
  zx_value t = zxv_list(zxv_number(kind), zxv_number(size), zxv_number(align), element,
                        fields, zxv_number(++next_id), undefined());
  lua_store(by_id, next_id, t);
  return t;
}

static void c_primitive(const char *name, unsigned kind, unsigned size,
                        const char *alias) {
  zx_value t = c_type(kind, size, size, undefined(), undefined());
  c_put(types, name, t);
  if (alias) {
    c_put(types, alias, t);
  }
}

static void c_init(void) {
  types = c_table();
  by_id = zxv_array();
  declarations = c_table();
  c_primitive("char", C_SIGNED, 1, "int8_t");
  c_primitive("unsigned char", C_UNSIGNED, 1, "uint8_t");
  c_primitive("short", C_SIGNED, 2, "int16_t");
  c_primitive("unsigned short", C_UNSIGNED, 2, "uint16_t");
  c_primitive("int", C_SIGNED, 4, "int32_t");
  c_primitive("unsigned int", C_UNSIGNED, 4, "uint32_t");
  c_primitive("long", C_SIGNED, 8, "int64_t");
  c_primitive("unsigned long", C_UNSIGNED, 8, "uint64_t");
  c_primitive("float", C_FLOAT, 4, NULL);
  c_primitive("double", C_FLOAT, 8, NULL);
  c_put(types, "unsigned", c_get(types, "unsigned int"));
  c_put(types, "size_t", c_get(types, "uint64_t"));
  c_put(types, "signed char", c_get(types, "char"));
}

static void c_space(const char **p) {
  while (**p == ' ' || **p == '\n' || **p == '\t' || **p == '\r') {
    (*p)++;
  }
}

static int c_take(const char **p, char token) {
  c_space(p);
  if (**p != token) {
    return 0;
  }
  (*p)++;
  return 1;
}

static void c_expect(const char **p, char token) {
  if (!c_take(p, token)) {
    library_error("invalid C declaration");
  }
}

static int c_letter(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static zx_value c_word(const char **p) {
  c_space(p);
  const char *start = *p;
  if (!c_letter(**p)) {
    return library_error("C identifier expected");
  }
  while (c_letter(**p) || (**p >= '0' && **p <= '9')) {
    (*p)++;
  }
  return zxv_bytes_from(start, (unsigned)(*p - start));
}

static unsigned c_align(unsigned offset, unsigned alignment) {
  return (offset + alignment - 1) / alignment * alignment;
}

static zx_value c_array(zx_value type, const char **p, int extent) {
  if (!c_take(p, '[')) {
    return type;
  }
  unsigned n = 0, width = C_NUM(type, C_SIZE);
  c_space(p);
  if (c_take(p, '?')) {
    if (extent < 0) {
      return library_error("variable array size required");
    }
    n = extent;
  } else {
    if (**p < '0' || **p > '9') {
      return library_error("array length expected");
    }
    while (**p >= '0' && **p <= '9') {
      if (n > UINT_MAX / 10 - 1) {
        return library_error("array too large");
      }
      n = n * 10 + (*(*p)++ - '0');
    }
  }
  c_expect(p, ']');
  if (!width || n > INT_MAX / width) {
    return library_error("invalid array size");
  }
  for (unsigned i = 1; i <= next_id; i++) {
    zx_value old = lua_slot(by_id, i);
    if (C_NUM(old, C_KIND) == C_ARRAY && zxv_same(lua_slot(old, C_ELEMENT), type) &&
        C_NUM(old, C_SIZE) == n * width) {
      return old;
    }
  }
  return c_type(C_ARRAY, n * width, C_NUM(type, C_ALIGN), type, undefined());
}

static zx_value c_base(const char **p, unsigned depth) {
  if (depth > 32) {
    return library_error("C declaration too deep");
  }
  zx_value name = c_word(p);
  if (zxv_same(name, library_text("const"))) {
    name = c_word(p);
  }
  if (zxv_same(name, library_text("struct"))) {
    c_space(p);
    zx_value tag = undefined();
    if (c_letter(**p)) {
      tag = zxv_concat(library_text("struct "), c_word(p));
    }
    if (!c_take(p, '{')) {
      zx_value known = zxv_table_get(types, tag);
      if (is_nothing(known)) {
        return library_error("unknown struct");
      }
      return known;
    }
    zx_value fields = zxv_array();
    unsigned size = 0, align = 1;
    while (!c_take(p, '}')) {
      zx_value base = c_base(p, depth + 1);
      do {
        zx_value field = c_word(p), type = c_array(base, p, -1);
        unsigned a = C_NUM(type, C_ALIGN);
        if (a > align) {
          align = a;
        }
        size = c_align(size, a);
        if (C_NUM(type, C_SIZE) > INT_MAX - size) {
          return library_error("struct too large");
        }
        lua_store(fields, zxv_length(fields), zxv_list(field, type, zxv_number(size)));
        size += C_NUM(type, C_SIZE);
      } while (c_take(p, ','));
      c_expect(p, ';');
    }
    zx_value type = c_type(C_STRUCT, c_align(size, align), align, undefined(), fields);
    if (!is_nothing(tag)) {
      zxv_table_set(types, tag, type);
    }
    return type;
  }
  if (zxv_same(name, library_text("unsigned")) ||
      zxv_same(name, library_text("signed"))) {
    c_space(p);
    const char *saved = *p;
    if (c_letter(**p)) {
      zx_value word = c_word(p);
      if (zxv_same(word, library_text("char")) ||
          zxv_same(word, library_text("short")) ||
          zxv_same(word, library_text("long")) || zxv_same(word, library_text("int"))) {
        name = zxv_same(name, library_text("signed"))
                   ? word
                   : zxv_concat(library_text("unsigned "), word);
      } else {
        *p = saved;
      }
    }
  }
  zx_value t = zxv_table_get(types, name);
  if (is_nothing(t)) {
    return library_error("unknown C type");
  }
  return t;
}

static zx_value c_resolve(zx_value spec, int extent) {
  if (lua_cdata(spec)) {
    zx_value t = lua_slot(lua_slot(spec, 0), 1);
    if (!is_nothing(t)) {
      return t;
    }
  }
  if (!is_kind(spec, T_STRING)) {
    return library_error("C type expected");
  }
  char *text = zxv_utf8(spec);
  const char *p = text;
  zx_value t = c_base(&p, 0);
  t = c_array(t, &p, extent);
  c_space(&p);
  int trailing = *p;
  free(text);
  if (trailing) {
    return library_error("invalid C type");
  }
  return t;
}

static zx_value c_field(zx_value type, zx_value key) {
  zx_value fields = lua_slot(type, C_FIELDS);
  if (!is_nothing(fields)) {
    for (unsigned i = 0; i < zxv_length(fields); i++) {
      zx_value field = lua_slot(fields, i);
      if (zxv_same(lua_slot(field, 0), key)) {
        return field;
      }
    }
  }
  return undefined();
}
