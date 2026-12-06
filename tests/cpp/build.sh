#!/usr/bin/env bash
# Builds and runs the C++ recipe engine tests on Linux/macOS.
# Needs checkouts of geode-sdk/json (matjson v4.1.0), geode-sdk/result (v1.4.1),
# geode-sdk/ordered-map and fastfloat/fast_float (v8.3.2) in $DEPS.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
DEPS="${DEPS:-$ROOT/../deps}"
OUT="${OUT:-/tmp/cgd-recipe-test}"
mkdir -p "$OUT"
CXX="${CXX:-g++}"
"$CXX" -std=c++23 -O1 -g ${SAN:-} -Wall -Wextra -Wno-unused-parameter \
  -I"$DEPS/matjson/include" -I"$DEPS/result/include" -I"$DEPS/ordered-map/include" -I"$DEPS/fast_float/include" \
  "$ROOT/tests/cpp/test_recipe.cpp" "$ROOT/mod/src/recipe/RecipeEngine.cpp" \
  "$DEPS"/matjson/src/{value,impl,parser,dump,iterator}.cpp "$DEPS/matjson/src/external/zmij.cc" \
  -o "$OUT/test_recipe"
"$OUT/test_recipe" "$ROOT/tests/recipe_vectors.json"

# Lua script engine (Lua is compiled as C++, like in the mod)
"$CXX" -std=c++23 -O1 -g ${SAN:-} -Wall -Wextra -Wno-unused-parameter \
  -I"$DEPS/matjson/include" -I"$DEPS/result/include" -I"$DEPS/ordered-map/include" -I"$DEPS/fast_float/include" \
  "$ROOT/tests/cpp/test_script.cpp" "$ROOT/mod/src/script/ScriptCore.cpp" "$ROOT/mod/src/recipe/RecipeEngine.cpp" \
  "$ROOT/mod/src/script/LuaBuild.cpp" \
  "$DEPS"/matjson/src/{value,impl,parser,dump,iterator}.cpp "$DEPS/matjson/src/external/zmij.cc" \
  -o "$OUT/test_script"
"$OUT/test_script"

# Text made of objects (font outlines -> rectangles + triangles)
"$CXX" -std=c++23 -O2 -g ${SAN:-} -Wall -Wextra -Wno-unused-parameter \
  "$ROOT/tests/cpp/test_text.cpp" "$ROOT/mod/src/font/TextShapes.cpp" \
  -o "$OUT/test_text"
"$OUT/test_text"

# Search-based fitting of objects to letters
"$CXX" -std=c++23 -O2 -g ${SAN:-} -Wall -Wextra -Wno-unused-parameter \
  "$ROOT/tests/cpp/test_fit.cpp" "$ROOT/mod/src/font/ShapeFit.cpp" \
  -o "$OUT/test_fit"
"$OUT/test_fit"
