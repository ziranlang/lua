# Changelog

## Unreleased

- Add entries for calls, tail calls, fields and records with up to three fixed
  arguments, so ordinary Lua calls no longer build an argument list.

- Add `xpcall` to the base library. The message handler runs before the
  failing frames unwind and returns its first result, extra arguments go to
  the body, and a failing handler reports `error in error handling`.

- Position operation and math argument errors at their Lua caller. Share the
  library stack metadata without a cyclic import through the library API.

- Reuse table slots for ASCII field literals. Check the live key on each
  read so table growth, deletion and metatable lookups retain Lua semantics.

- Locate short field hints directly from the length, middle and last code
  units. Verify the full name and live table key before reading a cached slot.

- Add `collectgarbage` and `gcinfo` to the base library over the engine's
  collector controls, with LuaJIT 2.1's options and result types.

- Add `getfenv` and `setfenv` to the base library over `levels.h`, position
  `error` messages at their level, and give library errors, argument
  errors and `assert` messages the caller's position as LuaJIT does.

- Construct the math callback table when the math family opens, so unused math
  functions are not retained by file-scope pointer initialization.

- Add the `debug` library as its own family over the engine's neutral frame
  and function reflection, and `module` in the `package` family. Both match
  LuaJIT 2.1 in their recorded cases (debug 32, environments and `module`
  34) on the interpreter and native code. Stack levels and frame locals are
  read in the same walk, so they never shift between helper frames.

- Check bounded Lua array indices and hash common numeric keys without
  calling general math functions on each access.

- Decode Lua byte strings as UTF-8 when passing text to other languages.
  Preserve embedded NULs and the types of non-string array and record values.

- Reuse short field names and hashes across Lua table reads and writes.
  Fill positional constructor slots directly and keep diagnostic buffers
  out of successful assignments.

- Share one names table per state across the library families, so an
  argument error and a stack level recognize a library function whichever
  family bound it.

- Read in-bounds byte ranges directly and reuse short text conversions.
  Search literals with the bulk string operation and reuse byte membership
  for a single bracket class. Treat zero and empty strings as true when
  selecting plain searches in `string.find`.

- Update existing array slots directly on tables without metatables. Skip
  redundant hash probes and reuse field lookup data within each read.

- Adapt foreign table access and callable exports inside the Lua module,
  selecting one result, resolving tail requests and decoding byte text.

- Reuse the two most recent field lookup offsets for each short name length.
  Validate the name and live table key on every read, including after a resize.

- Return scalar results from short Lua calls directly and read dense numeric
  indices without repeating table checks. Retain the function name when a
  tail call to a library closure raises an argument error.

- Select the compiler-owned Lua source-to-ZX01 package only when a loader
  reaches lua.compile. Use the same optional provider on every target.

- Record Lua environment capture indices as explicit function properties and
  resolve callable tail targets in the module before ordinary engine calls.

- Add the `package` library as its own family: `require` and its four
  searchers, `package.loaded`, `preload`, `path`, `cpath`, `config`,
  `searchpath`, `loadlib` and `seeall`. It matches LuaJIT 2.1 in 53 of 79
  recorded cases on the interpreter and native code; the rest need runtime
  chunk compilation or caller positions. Add `levels.h`, which counts Lua
  stack levels over the engine's frame reflection.

- Add the base library as its own family with a `globals()` bootstrap and
  stable `rawset`, `tonumber` and `tostring` exports for host modules, and
  the table library with Lua 5.1's quicksort. `assert` returns its
  arguments as results.

- Store Lua tables, metatables, result packs and tail requests in ordinary
  module-owned arrays; compile their operations into each ZX01 image.

- Reuse the UTF-8 bytes and last known slot of short text field names.
  Check the key in the current table before reading its latest value.
- Inline Lua table slot reads, writes, brand checks and nil checks to avoid
  extra function calls during indexing.
- Skip table brand checks for scalar arguments and inspect the brand only
  when distinguishing Lua tables from ordinary arrays.
- Compare numbers and strings using their raw value tags. Check for Lua
  table and userdata equality handlers only when distinct values can use them.
- Move the `string` library into its own family over neutral byte-string
  builtins, with patterns on the shared `ziran/text` matcher and exact
  `printf` digits from `ziran/math`. `format` now rounds ties to even, pads
  `%c`, writes `%a` subnormals normalized and reports a missing argument as
  "no value". `find` clips its start to the string, `gsub` treats a trailing
  `%` as a NUL byte, a nil argument reads "got nil", `%b` without
  delimiters reports "unbalanced pattern", and `%s` takes a number from
  `__tostring`.
- Keep the result of concatenating byte strings a byte string, so
  `"x" .. string.char(233)` stays one byte per character instead of turning
  into text that later re-encodes as UTF-8.

- Avoid allocating sequence and error storage on ordinary Lua table reads.
  When an `__index` chain reaches an invalid value, report its type without
  attributing it to the original variable.
