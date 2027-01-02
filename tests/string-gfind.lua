-- Lua 5.1.5 compatibility alias. Exercise the fully opened string library.
local methods = getmetatable('').__index
assert(methods.gfind == string.gmatch)
local it = ('red:1 blue:2'):gfind('(%a+):(%d+)')
local a, b = it()
assert(a == 'red' and b == '1')
a, b = it()
assert(a == 'blue' and b == '2' and it() == nil)
string.gmatch = nil
assert(string.gfind('again', '%a+')() == 'again')
print('gfind passed')
