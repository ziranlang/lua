/* The Lua io library as a ziran/lua standard library family over the C
 * stream natives of ziran/host. Files are the host's stream userdata with
 * the family's metatable; the host closes a stream its last reference
 * drops. Lua owns argument checks, formats, defaults, results and messages.
 * A runtime without the host natives (a guest) has no io library. */
#include <stdint.h>
#include <zx.h>
#include "library.h"

static int io_bound;
static zx_value io_methods, io_input, io_output;

/* The host natives, bound once when the family opens. */
static zx_value io_info_native, io_open_native, io_tmpfile_native, io_popen_native,
    io_close_native, io_flush_native, io_write_native, io_seek_native,
    io_setvbuf_native, io_read_native, io_line_native, io_scan_native, io_peek_native;

static int io_failed(zx_value result) {
  return is_kind(result, T_ARRAY);
}

/* nil, message, errno; the message leads with "name: " when one is given. */
static zx_value io_failure(zx_value name, zx_value failure) {
  zx_value message = zxv_as_bytes(zxv_get(failure, zxv_number(1.0)));
  if (!is_nothing(name)) {
    message = zxv_concat(zxv_concat(name, library_text(": ")), message);
  }
  zx_value items[3] = {undefined(), message, zxv_get(failure, zxv_number(0.0))};
  return library_values(items, 3);
}

/* [open, standard, address] for a host stream, nothing for other values. */
static zx_value io_info(zx_value value) {
  return zxv_call1(io_info_native, value);
}

static int io_is_open(zx_value info) {
  return zxv_truth(zxv_get(info, zxv_number(0.0)));
}

/* luaL_checkstring: strings and numbers (in their %.14g text) as bytes. */
static zx_value io_string(zx_value arguments, List list, unsigned index,
                          const char *function) {
  zx_value value = library_argument(arguments, list, index);
  if (is_kind(value, T_STRING)) {
    return zxv_as_bytes(value);
  }
  if (is_kind(value, T_NUMBER)) {
    char digits[40];
    format_number(zxv_as_number(value), digits);
    return library_text(digits);
  }
  library_type_error(arguments, list, index, function, zxv_string("string"));
  return undefined();
}

static zx_value io_optional_string(zx_value arguments, List list, unsigned index,
                                   const char *fallback, const char *function) {
  if (library_is_nil(library_argument(arguments, list, index))) {
    if (!fallback) {
      /* No default: luaL_checkstring's error for a missing string. */
      return library_type_error(arguments, list, index, function, zxv_string("string"));
    }
    return library_text(fallback);
  }
  return io_string(arguments, list, index, function);
}

/* luaL_checkudata(L, 1, "FILE*"), then the closed-file check. */
static zx_value io_check_file(zx_value arguments, List list, unsigned index,
                              const char *function) {
  zx_value file = library_argument(arguments, list, index);
  zx_value info = io_info(file);
  if (is_nothing(info) || !zxv_same(zxv_value_meta(file), zxv_value_meta(io_output))) {
    library_type_error(arguments, list, index, function, zxv_string("FILE*"));
  }
  if (!io_is_open(info)) {
    fail("attempt to use a closed file", "", "", "");
  }
  return file;
}

static zx_value io_new_file(zx_value stream) {
  zxv_value_set_meta(stream, zxv_get(io_methods, zxv_number(0.0)));
  return stream;
}

static zx_value io_close_file(zx_value file) {
  if (zxv_truth(zxv_get(io_info(file), zxv_number(1.0)))) {
    zx_value items[2] = {undefined(), library_text("cannot close standard file")};
    return library_values(items, 2);
  }
  zx_value result = zxv_call1(io_close_native, file);
  return io_failed(result) ? io_failure(undefined(), result) : zxv_boolean(1);
}

/* Default files: "standard input file is closed" when the default closed. */
static zx_value io_default(int output) {
  zx_value file = output ? io_output : io_input;
  if (!io_is_open(io_info(file))) {
    fail(output ? "standard output file is closed" : "standard input file is closed",
         "", "", "");
  }
  return file;
}

/* The C conversion of a number to ptrdiff_t or long, as lua_Integer and
 * luaL_optlong take it: truncation toward zero, and the x86-64 reference's
 * minimum, -2^63, for NaN, infinities and values outside the range. */
static double io_integer(double number) {
  if (!(number > -9223372036854775808.0 && number < 9223372036854775808.0)) {
    return -9223372036854775808.0;
  }
  return number < 0 ? -floor(-number) : floor(number);
}

/* A read count as Lua 5.1 takes it, ptrdiff_t converted to size_t. Zero
 * tests for end of file. A negative count wraps to a size beyond any file,
 * so it reads to the end: infinity for the host. NaN, infinities and
 * out-of-range counts are negative after the conversion, so they read to
 * the end too. (LuaJIT fails these with "not enough memory".) */
static double io_read_count(double size) {
  double count = io_integer(size);
  return count < 0 ? INFINITY : count;
}

/* Reading ---------------------------------------------------------------*/

/* One read format at a time, stopping at the first that yields nil, as
 * Lua does; the format is checked only when its turn comes. Numbers read
 * that many bytes (0 tests for end of file); "n", "l", "L" and "a" may lead
 * with '*', as LuaJIT accepts. */
static zx_value io_read_values(zx_value file, zx_value arguments, List list,
                               unsigned first) {
  unsigned count = list_total(list) > first ? list_total(list) - first : 1;
  if (count > SIZE_MAX / sizeof(zx_value)) {
    return fail("not enough memory", "", "", "");
  }
  zx_value *values = malloc(count * sizeof *values);
  if (!values) {
    return fail("not enough memory", "", "", "");
  }
  unsigned used = 0;
  for (unsigned i = 0; i < count; i++) {
    zx_value format = list_total(list) > first
                          ? library_argument(arguments, list, first + i)
                          : library_text("*l");
    zx_value value;
    if (is_kind(format, T_NUMBER)) {
      double bytes = io_read_count(zxv_as_number(format));
      value = bytes ? zxv_call2(io_read_native, file, zxv_number(bytes))
                    : zxv_call1(io_peek_native, file);
      if (!bytes && !io_failed(value)) {
        value = zxv_truth(value) ? library_text("") : undefined();
      }
    } else {
      if (!is_kind(format, T_STRING)) {
        free(values);
        return library_argument_error(first + i, "read", "invalid option");
      }
      char text[8];
      unsigned length = copy_chars(format, text, sizeof text);
      unsigned at = text[0] == '*';
      char kind = length > at ? text[at] : 0;
      if (kind == 'n') {
        value = zxv_call1(io_scan_native, file);
      } else if (kind == 'l' || kind == 'L') {
        value = zxv_call2(io_line_native, file, zxv_boolean(kind == 'L'));
      } else if (kind == 'a') {
        /* Everything left, which is empty rather than nil at end of file. */
        value = zxv_call2(io_read_native, file, zxv_number(INFINITY));
        if (library_is_nil(value)) {
          value = library_text("");
        }
      } else {
        free(values);
        return library_argument_error(first + i, "read", "invalid format");
      }
    }
    if (io_failed(value)) {
      free(values);
      return io_failure(undefined(), value);
    }
    values[used++] = value;
    if (library_is_nil(value)) {
      break;
    }
  }
  zx_value result = library_values(values, used);
  free(values);
  return result;
}

/* Writing ---------------------------------------------------------------*/

static zx_value io_write_values(zx_value file, zx_value arguments, List list,
                                unsigned first) {
  for (unsigned i = first; i < list_total(list); i++) {
    zx_value value = library_argument(arguments, list, i);
    zx_value bytes;
    if (is_kind(value, T_NUMBER)) {
      char digits[40];
      format_number(zxv_as_number(value), digits);
      bytes = library_text(digits);
    } else if (is_kind(value, T_STRING)) {
      bytes = zxv_as_bytes(value);
    } else {
      return library_type_error(arguments, list, i, "write", zxv_string("string"));
    }
    zx_value result = zxv_call2(io_write_native, file, bytes);
    if (io_failed(result)) {
      return io_failure(undefined(), result);
    }
  }
  return zxv_boolean(1);
}

/* Lines -----------------------------------------------------------------*/

/* The iterator closes a file io.lines opened once it reaches the end. */
static zx_value io_next_line(zx_value state, zx_value arguments) {
  (void)arguments;
  zx_value file = zxv_get(state, zxv_number(0.0));
  if (!io_is_open(io_info(file))) {
    return fail("file is already closed", "", "", "");
  }
  zx_value line = zxv_call2(io_line_native, file, zxv_boolean(0));
  if (io_failed(line)) {
    zx_value message = zxv_as_bytes(zxv_get(line, zxv_number(1.0)));
    zxv_throw(message);
  }
  if (library_is_nil(line) && zxv_truth(zxv_get(state, zxv_number(1.0)))) {
    zxv_call1(io_close_native, file);
  }
  return line;
}

static zx_value io_lines_of(zx_value file, int close) {
  zx_value state = zxv_array();
  zxv_set(state, zxv_number(0.0), file);
  zxv_set(state, zxv_number(1.0), zxv_boolean(close));
  return library_iterator(zxv_bind(io_next_line, state));
}

/* File methods ----------------------------------------------------------*/

static zx_value file_close(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  return io_close_file(io_check_file(arguments, list, 0, "close"));
}

static zx_value file_flush(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value result =
      zxv_call1(io_flush_native, io_check_file(arguments, list, 0, "flush"));
  return io_failed(result) ? io_failure(undefined(), result) : zxv_boolean(1);
}

static zx_value file_lines(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  return io_lines_of(io_check_file(arguments, list, 0, "lines"), 0);
}

static zx_value file_read(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  return io_read_values(io_check_file(arguments, list, 0, "read"), arguments, list, 1);
}

static int io_option(zx_value arguments, List list, unsigned index,
                     const char *fallback, const char *const *names, unsigned count,
                     const char *function) {
  zx_value value = io_optional_string(arguments, list, index, fallback, function);
  char name[64];
  copy_chars(value, name, sizeof name);
  for (unsigned i = 0; i < count; i++) {
    if (!strcmp(name, names[i]) && zxv_length(value) == strlen(name)) {
      return (int)i;
    }
  }
  char message[96];
  unsigned at = library_write(message, 0, sizeof message, "invalid option '");
  at = library_write(message, at, sizeof message, name);
  library_write(message, at, sizeof message, "'");
  library_argument_error(index, function, message);
  return 0;
}

static zx_value file_seek(zx_value context, zx_value arguments) {
  (void)context;
  static const char *const origins[] = {"set", "cur", "end"};
  List list = list_of(arguments);
  zx_value file = io_check_file(arguments, list, 0, "seek");
  int origin = io_option(arguments, list, 1, "cur", origins, 3, "seek");
  double offset = library_is_nil(library_argument(arguments, list, 2))
                      ? 0.0
                      : library_check_number(arguments, list, 2, "seek");
  /* luaL_optlong: the C conversion to long. */
  zx_value result = zxv_call3(io_seek_native, file, zxv_number(origin),
                              zxv_number(io_integer(offset)));
  return io_failed(result) ? io_failure(undefined(), result) : result;
}

static zx_value file_setvbuf(zx_value context, zx_value arguments) {
  (void)context;
  static const char *const modes[] = {"no", "full", "line"};
  List list = list_of(arguments);
  zx_value file = io_check_file(arguments, list, 0, "setvbuf");
  int mode = io_option(arguments, list, 1, NULL, modes, 3, "setvbuf");
  /* luaL_optinteger, LUAL_BUFFERSIZE by default; the host converts the
   * ptrdiff_t to size_t as C does. */
  double size = library_is_nil(library_argument(arguments, list, 2))
                    ? 8192.0
                    : io_integer(library_check_number(arguments, list, 2, "setvbuf"));
  zx_value result =
      zxv_call3(io_setvbuf_native, file, zxv_number(mode), zxv_number(size));
  return io_failed(result) ? io_failure(undefined(), result) : zxv_boolean(1);
}

static zx_value file_write(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  return io_write_values(io_check_file(arguments, list, 0, "write"), arguments, list,
                         1);
}

static zx_value file_gc(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value file = library_argument(arguments, list, 0);
  zx_value info = io_info(file);
  if (!is_nothing(info) && io_is_open(info) &&
      !zxv_truth(zxv_get(info, zxv_number(1.0)))) {
    zxv_call1(io_close_native, file);
  }
  return undefined();
}

/* "file (0x...)" with the C stream's address, or "file (closed)". */
static zx_value file_tostring(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value info = io_info(library_argument(arguments, list, 0));
  if (is_nothing(info) || !io_is_open(info)) {
    return library_text("file (closed)");
  }
  double address = zxv_as_number(zxv_get(info, zxv_number(2.0)));
  /* The host gives the stream's address as a whole number below 2^64. */
  if (!(address >= 0 && address < 18446744073709551616.0 &&
        address == floor(address))) {
    return fail("host.stream_info gave an invalid stream address", "", "", "");
  }
  char text[40] = "file (0x";
  char digits[20];
  unsigned count = 0;
  do {
    double next = floor(address / 16.0);
    digits[count++] = "0123456789abcdef"[(int)(address - next * 16.0)];
    address = next;
  } while (address > 0 && count < sizeof digits);
  unsigned at = 8;
  while (count) {
    text[at++] = digits[--count];
  }
  text[at++] = ')';
  text[at] = 0;
  return library_text(text);
}

/* io functions ----------------------------------------------------------*/

static zx_value io_open_file(zx_value name, zx_value mode) {
  zx_value stream = zxv_call2(io_open_native, name, mode);
  return io_failed(stream) ? io_failure(name, stream) : io_new_file(stream);
}

static zx_value io_close_function(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  if (library_is_nil(library_argument(arguments, list, 0))) {
    return io_close_file(io_default(1));
  }
  return io_close_file(io_check_file(arguments, list, 0, "close"));
}

static zx_value io_flush_function(zx_value context, zx_value arguments) {
  (void)context;
  (void)arguments;
  zx_value result = zxv_call1(io_flush_native, io_default(1));
  return io_failed(result) ? io_failure(undefined(), result) : zxv_boolean(1);
}

/* io.input and io.output: a file name opens in the default's mode and an
 * open failure is an argument error naming the file. */
static zx_value io_select(zx_value arguments, int output) {
  List list = list_of(arguments);
  const char *function = output ? "output" : "input";
  zx_value value = library_argument(arguments, list, 0);
  if (!library_is_nil(value)) {
    zx_value file;
    if (is_kind(value, T_STRING) || is_kind(value, T_NUMBER)) {
      zx_value name = io_string(arguments, list, 0, function);
      zx_value stream =
          zxv_call2(io_open_native, name, library_text(output ? "w" : "r"));
      if (io_failed(stream)) {
        zx_value message = zxv_concat(zxv_concat(name, library_text(": ")),
                                      zxv_as_bytes(zxv_get(stream, zxv_number(1.0))));
        char text[300];
        copy_chars(message, text, sizeof text);
        return library_argument_error(0, function, text);
      }
      file = io_new_file(stream);
    } else {
      file = io_check_file(arguments, list, 0, function);
    }
    if (output) {
      io_output = file;
    } else {
      io_input = file;
    }
  }
  return output ? io_output : io_input;
}

static zx_value io_input_function(zx_value context, zx_value arguments) {
  (void)context;
  return io_select(arguments, 0);
}

static zx_value io_output_function(zx_value context, zx_value arguments) {
  (void)context;
  return io_select(arguments, 1);
}

static zx_value io_lines_function(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  if (library_is_nil(library_argument(arguments, list, 0))) {
    return io_lines_of(io_default(0), 0);
  }
  zx_value name = io_string(arguments, list, 0, "lines");
  zx_value stream = zxv_call2(io_open_native, name, library_text("r"));
  if (io_failed(stream)) {
    zx_value message = zxv_concat(zxv_concat(name, library_text(": ")),
                                  zxv_as_bytes(zxv_get(stream, zxv_number(1.0))));
    char text[300];
    copy_chars(message, text, sizeof text);
    return library_argument_error(0, "lines", text);
  }
  return io_lines_of(io_new_file(stream), 1);
}

static zx_value io_open_function(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value name = io_string(arguments, list, 0, "open");
  zx_value mode = io_optional_string(arguments, list, 1, "r", "open");
  return io_open_file(name, mode);
}

static zx_value io_popen_function(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  zx_value command = io_string(arguments, list, 0, "popen");
  zx_value mode = io_optional_string(arguments, list, 1, "r", "popen");
  zx_value stream = zxv_call2(io_popen_native, command, mode);
  return io_failed(stream) ? io_failure(command, stream) : io_new_file(stream);
}

static zx_value io_read_function(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  return io_read_values(io_default(0), arguments, list, 0);
}

static zx_value io_tmpfile_function(zx_value context, zx_value arguments) {
  (void)context;
  (void)arguments;
  zx_value stream = zxv_call0(io_tmpfile_native);
  return io_failed(stream) ? io_failure(undefined(), stream) : io_new_file(stream);
}

/* "file", "closed file" or nil: a value carrying this family's metatable. */
static zx_value io_type_function(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  if (!list_total(list)) {
    return library_argument_error(0, "type", "value expected");
  }
  zx_value value = library_argument(arguments, list, 0);
  zx_value info = io_info(value);
  if (is_nothing(info) ||
      !zxv_same(zxv_value_meta(value), zxv_get(io_methods, zxv_number(0.0)))) {
    return undefined();
  }
  return library_text(io_is_open(info) ? "file" : "closed file");
}

static zx_value io_write_function(zx_value context, zx_value arguments) {
  (void)context;
  List list = list_of(arguments);
  return io_write_values(io_default(1), arguments, list, 0);
}

static const LuaLibraryEntry file_functions[] = {
    {"close", file_close}, {"flush", file_flush}, {"lines", file_lines},
    {"read", file_read},   {"seek", file_seek},   {"setvbuf", file_setvbuf},
    {"write", file_write},
};

static const LuaLibraryEntry io_functions[] = {
    {"close", io_close_function},     {"flush", io_flush_function},
    {"input", io_input_function},     {"lines", io_lines_function},
    {"open", io_open_function},       {"output", io_output_function},
    {"popen", io_popen_function},     {"read", io_read_function},
    {"tmpfile", io_tmpfile_function}, {"type", io_type_function},
    {"write", io_write_function},
};

static zx_value io_probe(zx_value context, zx_value arguments) {
  (void)context;
  (void)arguments;
  return zxv_native("host.fopen");
}

static zx_value io_open_family(zx_value context, zx_value arguments) {
  (void)context;
  zx_value environment = library_opening(arguments, io_bound);
  if (is_nothing(environment)) {
    return undefined();
  }
  io_bound = 1;
  if (!zxv_truth(
          zxv_get(zxv_protect(zxv_bind(io_probe, undefined())), zxv_number(0.0)))) {
    return undefined();
  }
  io_info_native = zxv_native("host.stream_info");
  io_open_native = zxv_native("host.fopen");
  io_tmpfile_native = zxv_native("host.tmpfile");
  io_popen_native = zxv_native("host.popen");
  io_close_native = zxv_native("host.fclose");
  io_flush_native = zxv_native("host.fflush");
  io_write_native = zxv_native("host.fwrite");
  io_seek_native = zxv_native("host.fseek");
  io_setvbuf_native = zxv_native("host.setvbuf");
  io_read_native = zxv_native("host.fread");
  io_line_native = zxv_native("host.fgets");
  io_scan_native = zxv_native("host.fscanf");
  io_peek_native = zxv_native("host.fpeek");
  /* As in Lua, the methods live in the metatable, which is its own __index. */
  zx_value metatable =
      library_table(file_functions, sizeof file_functions / sizeof file_functions[0]);
  zxv_table_set(metatable, key_of(zxv_string("__index")), metatable);
  zxv_table_set(metatable, key_of(zxv_string("__gc")), zxv_bind(file_gc, undefined()));
  zxv_table_set(metatable, key_of(zxv_string("__tostring")),
                zxv_bind(file_tostring, undefined()));
  io_methods = zxv_array();
  zxv_set(io_methods, zxv_number(0.0), metatable);
  zx_value table =
      library_table(io_functions, sizeof io_functions / sizeof io_functions[0]);
  zx_value standard = zxv_native("host.stream");
  io_input = io_new_file(zxv_call1(standard, zxv_number(0.0)));
  io_output = io_new_file(zxv_call1(standard, zxv_number(1.0)));
  zxv_table_set(table, key_of(zxv_string("stdin")), io_input);
  zxv_table_set(table, key_of(zxv_string("stdout")), io_output);
  zxv_table_set(table, key_of(zxv_string("stderr")),
                io_new_file(zxv_call1(standard, zxv_number(2.0))));
  library_register(environment, "io", table);
  return table;
}

static void zx_module_init(void) {
  zxv_export("open", zxv_bind(io_open_family, undefined()));
}
