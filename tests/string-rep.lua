-- Run unchanged with LuaJIT and ZX. Exercise both direct and checked calls.
local rep = string.rep
assert(rep('a', 0) == '' and rep('b', -1) == '')
assert(rep('ab', 2.9) == 'abab' and ('ab'):rep(3) == 'ababab')
assert(rep('', 4, '-') == '---' and rep('a', 3, '') == 'aaa')
assert(rep(12, '3', 7) == '12712712')
assert(rep('q', 3, nil) == 'qqq')
assert(rep('x', 3, ',', 99) == 'x,x,x')
assert(not pcall(rep, {}, 3) and not pcall(rep, 'a', false))
assert(not pcall(rep, 'a', 1, {}) and not pcall(rep, 'a', 2^31 - 1))
local block = string.char(0, 255, 254, 128, 27)
local other = string.char(0, 255, 253, 128, 27)
local large = rep(block, 41000)
collectgarbage('collect')
for _, n in ipairs({1, 37, 819, 820, 12000, 41000}) do
    local prefix = rep(block, n)
    assert(#prefix == n * 5 and prefix == large:sub(1, n * 5))
    assert(prefix:sub(-5) == block)
end
assert(rep(block, 3, other) == block .. other .. block .. other .. block)
assert(rep(other, 41000) ~= large and rep(other, 3) == other .. other .. other)
assert(rep(block, 41000) == large and rep(block, 60000):sub(1, #large) == large)
assert(rep(block, 41000, '') == large)
print('string.rep checks passed')
