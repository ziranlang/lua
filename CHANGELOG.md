# Changelog

## Unreleased

- Set `_VERSION`, use Lua 5.1's default `package.path`, and bring the host provider to any project.
- `#` and numeric indexing work on byte and number arrays from other modules again.
- Calls with up to three arguments no longer build an argument list.
- `string.byte`, `sub`, `find` and `match` run directly, without an argument list.
- Table reads and writes, field lookups and array access are faster.
- Add the base, `table`, `string`, `math`, `package` and `debug` libraries as separate parts.
- Add `xpcall`, `getfenv`, `setfenv`, `collectgarbage` and `gcinfo`.
- Errors name the Lua line and function that caused them, as LuaJIT does.
- `string.format`, `find` and `gsub` match LuaJIT in rounding, padding and error messages.
- Joined byte strings stay byte strings; text passed to other languages is decoded as UTF-8.
- Zero and empty strings count as true in `string.find`'s plain option.
- Loading Lua source at run time links the compiler only when a program uses it.
