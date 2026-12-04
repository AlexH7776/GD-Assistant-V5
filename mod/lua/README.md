# Lua 5.4.9 (vendored)

Unmodified source files from https://github.com/lua/lua (tag v5.4.9), used for the
Build Assistant's script tools. Only the core and the safe standard libraries are
included (no io, os, package or debug libraries).

They are compiled as C++ by `mod/src/script/LuaBuild.cpp`, so Lua errors unwind
C++ code safely. License: MIT (see LICENSE).
