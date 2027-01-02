# Changelog

## Unreleased
- `string.gfind` aliases `string.gmatch` as in Lua 5.1.
- Lua reads array elements, unpacks array ranges and looks up byte string keys faster.
- Uncaught table errors print the LuaJIT diagnostic. Protected calls keep the original table.
- Longer plain text from other languages becomes Lua bytes in one step instead of one character at a time.
- Lua avoids temporary allocations for short decimal strings, mask checks and successful assertions.
- Lua callbacks avoid copying module paths. Native methods and new tables need fewer allocations.
- Numeric field loops check each record layout once per row. String joins validate repeated spans in bulk.
- `string.rep` avoids argument packing for numeric counts and reuses repeated byte padding.
- Native functions can accept Lua byte strings directly while other calls keep their text conversions.
- Supported hosts can batch record construction, updates and sums, array fills, numeric sorts and string joins.

- Start Lua programs with only the OS functions they use and build byte strings directly from C buffers.

- Control and inspect portable numeric loop traces with `jit` and `jit.util`.

- Use `ffi` for typed buffers, C struct layouts, metatypes and declared portable math calls.

- `string.dump` saves Lua functions for reloading in Ziran, including varargs and nested closures.

- Load Lua source from strings, readers (including numeric chunks), files and `package.path`, and run commands in `debug.debug`.

- `debug.upvalueid` identifies shared variables and `debug.upvaluejoin` redirects a closure to another variable.
- Explicit collection honors changes to `__mode` and releases keys when weak values disappear.
- `newproxy` supports shared metatables, `__len` and finalization during `collectgarbage`.
- `debug.sethook` and `debug.gethook` track Lua function calls, returns and line events.
- LuaJIT tables support overlapping `table.move` and loading `table.new` and `table.clear` through `require`.
- `pcall` returns the error of C code that is nested too deeply as text, too.
- Internal text and call-site metadata helpers use direct calls without unused tail-result handling.
- Source-line and argument labels use integer formatting, keeping floating-point formatting out of images that do not need it.
- Methods of lists and byte views of other languages take a colon, as in `bytes:subarray(1)`; with a dot the error says so.
- `pcall` and coroutines return the error of a call that is too deep as text with its position.
- Link individual string and table functions and share numeric parsing, number and string argument checks, formatting, text conversion and its cache, argument type classification and error formatting, empty results, error positions and library metadata helpers; unused formatting, pattern replacement and sorting stay out of images.
- `require("ziran/lua/json").decode(text, null)` reads JSON into Lua tables in one C loop.
- Other languages loop over a table's sequence, spread it and call list methods on it.
- `string.gsub` with a single bracket class skips straight to the next match.
- Most library calls, method calls and field reads take far fewer steps.
- `table.sort`, `table.concat` and number-to-text conversion are faster.
- A program can load its own Lua files by name with `chunk_add` and `chunk_new`.
- Records made from tables list their keys in a fixed order, shorter names first, so `margin` no longer overrides `marginTop`.
- `ipairs`, `pairs`, `next` and `unpack` take lists and records of other languages again, and the `table` functions now take them too.
- Functions of built-in types, inherited static methods and static getters of other languages work again; a field they lack is `nil`.
- Library functions, string methods and metamethod lookups are up to eight times faster.
- `for ... in` with `pairs`, `ipairs` or `next` is about ten times faster on Lua tables.
- Tables that keep gaining and losing keys release the old ones and stay fast.
- Other languages receive Lua strings as text when they are valid UTF-8, also in tables and callback results. Other bytes arrive unchanged, or raise an error where text is declared.
- Native code gets every result of a Lua callback again, so `ImageData:mapPixel` works.
- Callbacks passed to other languages return one value, and a function field such as `name` or `call` is an error again.
- Set `_VERSION`, use Lua 5.1's default `package.path`, and bring the host provider to any project.
- Small calls and common string operations skip argument lists.
- `string.byte`, `sub`, `find` and `match` run directly, without an argument list.
- Table reads and writes, field lookups and array access are faster.
- Add the base, `table`, `string`, `math`, `package` and `debug` libraries, including protected calls and garbage collection controls.
- Errors name the Lua line and function that caused them, as LuaJIT does.
- `string.format`, `find` and `gsub` match LuaJIT in rounding, padding and error messages.
- Zero and empty strings count as true in `string.find`'s plain option.
- Loading Lua source at run time links the compiler only when a program uses it.
