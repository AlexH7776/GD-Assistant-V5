"""
Generates random recipes/expressions and writes tests/fuzz_vectors.json with the
Python engine's results, so the C++ engine can be checked against many more
cases than the hand-written vectors. Run:
    python3 tests/fuzz_vectors.py [count] [seed]
    tests/cpp/build.sh   (with VECTORS=tests/fuzz_vectors.json)
"""
import json
import os
import random
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "helper"))
import recipe_engine as RE  # noqa: E402

SEL = [
    {"uid": 10, "data": "1,1,2,15,3,15"},
    {"uid": 11, "data": "1,8,2,45,3,15,6,90,57,1.20"},
    {"uid": 12, "data": "1,1,2,105.5,3,75,21,1004,128,2,129,0.5,31,aGk="},
]
VIEW = {"cx": 300, "cy": 200, "min_x": 0, "max_x": 600, "min_y": 50, "max_y": 350, "w": 600, "h": 300, "ground_y": 90}

NUMS = ["0", "1", "2", "3", "-1", "0.5", "1.25", "30", "15", "1e2", ".5", "7", "100", "0.1"]
STRS = ["'a'", "'1.2'", "''", "'5'", "'x y'", "'3.0'"]
VARS = ["p", "q", "s", "i"]
MEMBERS = ["o.x", "o.y", "o.id", "o.rot", "o.groups", "o.scale_x", "o.k57", "o.n21", "o.k31", "o.uid", "o.text", "o.flip_x"]
SELF = ["sel.cx", "sel.count", "sel.w", "sel.min_y", "view.cx", "view.ground_y", "view.h"]
BIN = ["+", "-", "*", "/", "%", "==", "!=", "<", "<=", ">", ">=", "&&", "||"]
FUNCS1 = ["abs", "floor", "ceil", "round", "sqrt", "sin", "cos", "rad", "deg", "int", "num", "str", "len", "sign"]
FUNCS2 = ["pow", "atan2", "hypot", "snap", "ingroup", "addgroup", "removegroup", "min", "max"]


def expr(r, depth, in_obj):
    if depth <= 0 or r.random() < 0.25:
        pool = NUMS + STRS + VARS + SELF + (MEMBERS if in_obj else [])
        return r.choice(pool)
    k = r.random()
    if k < 0.45:
        return f"({expr(r, depth - 1, in_obj)} {r.choice(BIN)} {expr(r, depth - 1, in_obj)})"
    if k < 0.55:
        return f"-{expr(r, depth - 1, in_obj)}"
    if k < 0.6:
        return f"!{expr(r, depth - 1, in_obj)}"
    if k < 0.7:
        return f"({expr(r, depth - 1, in_obj)} ? {expr(r, depth - 1, in_obj)} : {expr(r, depth - 1, in_obj)})"
    if k < 0.85:
        return f"{r.choice(FUNCS1)}({expr(r, depth - 1, in_obj)})"
    return f"{r.choice(FUNCS2)}({expr(r, depth - 1, in_obj)}, {expr(r, depth - 1, in_obj)})"


def main():
    count = int(sys.argv[1]) if len(sys.argv) > 1 else 3000
    seed = int(sys.argv[2]) if len(sys.argv) > 2 else 12345
    r = random.Random(seed)
    cases = []
    params = [{"id": "p", "type": "number", "default": 2.5}, {"id": "q", "type": "int", "default": 3},
              {"id": "s", "type": "text", "default": "1.7"}]
    for n in range(count):
        in_obj = r.random() < 0.6
        props = {"id": 1, "x": expr(r, 3, in_obj), "y": expr(r, 3, in_obj), "57": expr(r, 2, in_obj)}
        body = [{"do": "set", "var": "i", "value": expr(r, 2, in_obj)}, {"do": "add", "props": props}]
        if in_obj:
            run = [{"do": "for_each", "var": "o", "body": body}]
        else:
            run = [{"do": "set", "var": "i", "value": "0"}] + body
        recipe = {"id": "f", "name": "Fuzz", "params": params, "run": run}
        try:
            rec = RE.validate_recipe(recipe)
        except RE.RecipeError:
            continue
        selection = [(s["uid"], RE.parse_object_string(s["data"])) for s in SEL]
        entry = {"name": f"fuzz{n}", "recipe": rec, "params": {"p": r.choice([1, -3.5, "4", "x", True])},
                 "selection": SEL, "view": VIEW}
        try:
            entry["expect"] = RE.run_recipe(rec, entry["params"], selection, VIEW, None, seed=1)
        except RE.RecipeError as e:
            entry["expect_error"] = str(e)
        cases.append(entry)
    out = {"cases": cases, "validation": []}
    with open(os.path.join(HERE, "fuzz_vectors.json"), "w", encoding="utf-8") as f:
        json.dump(out, f, ensure_ascii=False)
    errs = sum(1 for c in cases if "expect_error" in c)
    print(f"wrote {len(cases)} fuzz cases ({errs} expected errors)")


if __name__ == "__main__":
    main()
