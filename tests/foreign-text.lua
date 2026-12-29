-- Text from another language reaches Lua as its UTF-8 bytes, however long it is.
local long = string.rep("Plain text of a reply. ", 60)
local expected = {
  plain = long, odd = long .. "x", accent = long .. "\195\169", first = "\195\169" .. long,
  zero = long .. "\0" .. long, both = "\195\169\0" .. long, high = long .. "\195\191\196\128",
  emoji = long .. "\240\159\152\128", alone = long .. "\239\191\189", short = "abc", empty = "",
}
local foreign = {}
function foreign.check(texts)
  for name, bytes in pairs(expected) do
    local text = texts[name]
    assert(#text == #bytes, name .. " length " .. #text .. " is not " .. #bytes)
    assert(text == bytes and string.sub(text, 1, #bytes) == bytes, name)
    for at = 1, #bytes, 97 do assert(string.byte(text, at) == string.byte(bytes, at), name .. " at " .. at) end
    assert(string.byte(text, #bytes) == string.byte(bytes, #bytes), name)
  end
  print("Foreign text keeps its bytes")
end
return foreign
