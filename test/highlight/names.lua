local function collect(...args)
--                     ^^^ variable.parameter
--                        ^^^^ variable.parameter
end

local obj = { print = 1, math = 2 }
--            ^^^^^ property
--                       ^^^^ property
local member = obj.print
--                 ^^^^^ property
local module = obj.math
--                 ^^^^ property
local builtin = print
--              ^^^^^ function.builtin
local library = math
--              ^^^^ variable.builtin
