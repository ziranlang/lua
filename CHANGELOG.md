# Changelog

## Unreleased

- `pcall` and coroutines return the error of a call that is too deep as text with its position.
- Link individual string and table functions and share number formatting and library metadata helpers; unused formatting, pattern replacement and sorting stay out of images.
- `require("ziran/lua/json").decode(text, null)` reads JSON into Lua tables in one C loop.
- Tables that keep gaining and losing keys release the old ones and stay fast.
- Other languages receive Lua strings as text when they are valid UTF-8, also in tables and callback results. Other bytes arrive unchanged, or raise an error where text is declared.
- Callbacks passed to other languages return one value, and a function field such as `name` or `call` is an error again.
- Set `_VERSION`, use Lua 5.1's default `package.path`, and bring the host provider to any project.
- `#` and numeric indexing work on byte and number arrays from other modules again.
- Calls with up to three arguments no longer build an argument list.
- `string.byte`, `sub`, `find` and `match` run directly, without an argument list.
- Table reads and writes, field lookups and array access are faster.
- Add the base, `table`, `string`, `math`, `package` and `debug` libraries as separate parts.
- Add `xpcall`, `getfenv`, `setfenv`, `collectgarbage` and `gcinfo`.
- Errors name the Lua line and function that caused them, as LuaJIT does.
- `string.format`, `find` and `gsub` match LuaJIT in rounding, padding and error messages.
- Zero and empty strings count as true in `string.find`'s plain option.
- Loading Lua source at run time links the compiler only when a program uses it.
