"""
Builds tests/recipe_vectors.json from the Python reference engine.
Run: python3 tests/make_vectors.py
Each case's expected output is produced by the Python engine; a few are also
checked by hand in test_engine.py. The C++ engine test runs the same file.
"""
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "helper"))
import recipe_engine as RE  # noqa: E402

SEL3 = [
    {"uid": 10, "data": "1,1,2,15,3,15"},
    {"uid": 11, "data": "1,8,2,45,3,15,6,90,57,1.20"},
    {"uid": 12, "data": "1,1,2,105,3,75,21,1004,128,2,129,0.5"},
]
VIEW = {"cx": 300, "cy": 200, "min_x": 0, "max_x": 600, "min_y": 50, "max_y": 350, "w": 600, "h": 300, "ground_y": 0}


def R(run, **kw):
    r = {"id": "t", "name": "Test", "run": run}
    r.update(kw)
    return r


CASES = [
    ("group_param", R([{"do": "add", "props": {"id": 1, "x": "g", "y": 0, "groups": "str(g) + '.' + str(g + 1)"}}],
                      params=[{"id": "g", "type": "group", "default": 1, "count": 2, "min": 1}]), {"g": "3.7"}, [], None),
    ("add_basic", R([{"do": "add", "props": {"id": 1, "x": 15, "y": "15+30"}}]), {}, [], None),
    ("precedence", R([{"do": "add", "props": {"id": 1, "x": "2+3*4-6/3", "y": "(2+3)*4 % 7", "6": "-2*-3", "32": "1/3"}}]), {}, [], None),
    ("string_concat", R([{"do": "add", "props": {"id": 914, "x": 0, "y": 0, "text": "'a' + 1 + 2.5", "57": "1 + '.' + 2"}}]), {}, [], None),
    ("number_format", R([{"do": "add", "props": {"id": 1, "x": "0.1+0.2", "y": "-0.00001", "6": "1e3", "32": "2/3", "128": "123456.123456"}}]), {}, [], None),
    ("repeat_params", R([{"do": "repeat", "count": "n", "var": "i", "body": [
        {"do": "add", "props": {"id": 8, "x": "sx + 30*i", "y": 15}}]}],
        params=[{"id": "n", "type": "int", "default": 3, "min": 1, "max": 10}, {"id": "sx", "type": "number", "default": 100}]),
     {"n": 4.7}, [], None),
    ("param_clamp", R([{"do": "repeat", "count": "n", "body": [{"do": "add", "props": {"id": 1, "x": "i", "y": 0}}]}],
                      params=[{"id": "n", "type": "int", "default": 2, "min": 1, "max": 3}]), {"n": 99}, [], None),
    ("param_bool_text", R([{"do": "if", "cond": "b", "then": [{"do": "add", "props": {"id": 914, "x": 1, "y": 2, "text": "t"}}],
                           "else": [{"do": "add", "props": {"id": 1, "x": 0, "y": 0}}]}],
                          params=[{"id": "b", "type": "bool", "default": False}, {"id": "t", "type": "text", "default": "hi"}]),
     {"b": "true"}, [], None),
    ("for_each_copy", R([{"do": "for_each", "var": "o", "body": [
        {"do": "copy", "of": "o", "props": {"x": "o.x + 300", "rot": "o.rot + 45"}}]}], selection="required"), {}, SEL3, None),
    ("for_each_edit_swap", R([{"do": "for_each", "var": "o", "body": [
        {"do": "edit", "of": "o", "props": {"x": "o.y", "y": "o.x"}}]}]), {}, SEL3, None),
    ("edit_unset_and_empty", R([{"do": "for_each", "var": "o", "body": [
        {"do": "edit", "of": "o", "props": {"57": "''", "25": 3}, "unset": ["21", "scale_x"]}]}]), {}, SEL3, None),
    ("delete_if", R([{"do": "for_each", "var": "o", "body": [
        {"do": "if", "cond": "o.id == 8", "then": [{"do": "delete", "of": "o"}]}]}]), {}, SEL3, None),
    ("sel_fields", R([{"do": "add", "props": {"id": 1, "x": "sel.cx", "y": "sel.cy", "6": "sel.count", "32": "sel.w", "128": "sel.h",
                                              "129": "sel.min_x + sel.max_y"}}]), {}, SEL3, None),
    ("sel_empty", R([{"do": "add", "props": {"id": 1, "x": "sel.cx", "y": "sel.count"}}]), {}, [], None),
    ("view_fields", R([{"do": "add", "props": {"id": 1, "x": "view.cx", "y": "view.ground_y + 15", "6": "view.w"}}]), {}, [], None),
    ("groups_funcs", R([{"do": "for_each", "var": "o", "body": [
        {"do": "edit", "of": "o", "props": {"groups": "addgroup(removegroup(o.groups, 1), 7)", "25": "ingroup(o.groups, 20)"}}]}]),
     {}, SEL3, None),
    ("raw_keys", R([{"do": "for_each", "var": "o", "body": [
        {"do": "add", "props": {"id": 914, "x": "o.n21", "y": "o.n999", "text": "'[' + o.k57 + '|' + o.k999 + ']'"}}]}]),
     {}, SEL3, None),
    ("alias_defaults", R([{"do": "for_each", "var": "o", "body": [
        {"do": "add", "props": {"id": 1, "x": "o.scale_x", "y": "o.scale_y + o.scale", "6": "o.rot", "25": "o.flip_x"}}]}]),
     {}, SEL3, None),
    ("ternary_logic", R([{"do": "repeat", "count": 5, "var": "i", "body": [
        {"do": "add", "props": {"id": "i % 2 == 0 ? 1 : 8", "x": "i*30", "y": "(i > 1 && i < 4) || !i ? 100 : 0"}}]}]), {}, [], None),
    ("comparisons_mixed", R([{"do": "add", "props": {"id": 1, "x": "('5' == 5) + ('' == 0) + ('a' == 0)*10 + ('abc' == 'abc')*100",
                                                     "y": "('10' > 9) + (2 >= 2) + (1 != 1)"}}]), {}, [], None),
    ("math_funcs", R([{"do": "add", "props": {"id": 1, "x": "round(2.5) + round(-2.5) + floor(-1.5) + ceil(1.2)",
                                              "y": "abs(-3) + sqrt(16) + pow(2,10) + min(5,2,9) + max(1,7)",
                                              "6": "round(deg(atan2(1,1)))", "32": "round(sin(rad(30))*1000)/1000",
                                              "128": "clamp(15, 0, 10) + lerp(0, 10, 0.25) + sign(-4) + int(-3.7)",
                                              "129": "snap(47, 30) + hypot(3,4) + 7 % 3 + -7 % 3 + len('héllo')"}}]), {}, [], None),
    ("set_vars", R([{"do": "set", "var": "a", "value": 5}, {"do": "set", "var": "a", "value": "a*2"},
                    {"do": "set", "var": "s", "value": "'g' + a"},
                    {"do": "add", "props": {"id": 1, "x": "a", "y": 0, "text": "s"}}]), {}, [], None),
    ("add_var_then_edit", R([{"do": "add", "var": "n", "props": {"id": 1, "x": 0, "y": 0}},
                             {"do": "edit", "of": "n", "props": {"x": "n.x + 60", "groups": "'3'"}},
                             {"do": "copy", "of": "n", "var": "m", "props": {"y": 30}},
                             {"do": "delete", "of": "n"}]), {}, [], None),
    ("nested_loops", R([{"do": "repeat", "count": 3, "var": "r", "body": [
        {"do": "repeat", "count": "r+1", "var": "c", "body": [
            {"do": "add", "props": {"id": 1, "x": "15 + 30*c", "y": "15 + 30*r"}}]}]}]), {}, [], None),
    ("bool_literals", R([{"do": "add", "props": {"id": 1, "x": 0, "y": 0, "flip_x": True, "flip_y": False, "11": "true"}}]), {}, [], None),
    ("string_escape", R([{"do": "add", "props": {"id": 914, "x": 0, "y": 0, "text": "'it\\'s' + ' ' + 'a\\\\b'"}}]), {}, [], None),
    ("delete_then_skip", R([{"do": "for_each", "var": "o", "body": [{"do": "delete", "of": "o"}]},
                            {"do": "for_each", "var": "o", "body": [{"do": "copy", "of": "o"}]}]), {}, SEL3, None),
    ("err_div_zero", R([{"do": "add", "props": {"id": 1, "x": "1/0", "y": 0}}]), {}, [], "division by zero"),
    ("err_unknown_var", R([{"do": "add", "props": {"id": 1, "x": "foo", "y": 0}}]), {}, [], "unknown variable 'foo'"),
    ("err_required_sel", R([{"do": "add", "props": {"id": 1, "x": 0, "y": 0}}], selection="required"), {}, [], "select some objects first"),
    ("err_not_number", R([{"do": "add", "props": {"id": 1, "x": "'abc' * 2", "y": 0}}]), {}, [], "'abc' is not a number"),
    ("err_repeat_big", R([{"do": "repeat", "count": 200000, "body": []}]), {}, [], "is too large"),
    ("err_deleted_edit", R([{"do": "for_each", "var": "o", "body": [{"do": "delete", "of": "o"}, {"do": "edit", "of": "o", "props": {"x": 1}}]}]),
     {}, SEL3, "was already deleted"),
    ("err_obj_member_on_num", R([{"do": "set", "var": "a", "value": 1}, {"do": "add", "props": {"id": 1, "x": "a.x", "y": 0}}]),
     {}, [], "isn't an object"),
    ("err_max_new", R([{"do": "repeat", "count": 30, "body": [{"do": "add", "props": {"id": 1, "x": 0, "y": 0}}]}]),
     {}, [], "more than 25 objects", {"max_new": 25}),
]

VALIDATION = [
    ("bad_id", {"id": "Bad Id", "name": "x", "run": [{"do": "add", "props": {"id": 1}}]}, "id must be"),
    ("no_run", {"id": "a", "name": "x", "run": []}, "run must be"),
    ("unknown_action", {"id": "a", "name": "x", "run": [{"do": "explode"}]}, "unknown action"),
    ("add_needs_id", {"id": "a", "name": "x", "run": [{"do": "add", "props": {"x": 1}}]}, "add needs an \"id\""),
    ("bad_expr", {"id": "a", "name": "x", "run": [{"do": "add", "props": {"id": "1 +", "x": 0}}]}, "unexpected end of expression"),
    ("bad_func", {"id": "a", "name": "x", "run": [{"do": "add", "props": {"id": "boom(1)"}}]}, "unknown function 'boom'"),
    ("bad_arity", {"id": "a", "name": "x", "run": [{"do": "add", "props": {"id": "pow(1)"}}]}, "pow() takes 2"),
    ("reserved_var", {"id": "a", "name": "x", "run": [{"do": "set", "var": "sel", "value": 1}]}, "reserved name"),
    ("bad_prop", {"id": "a", "name": "x", "run": [{"do": "add", "props": {"id": 1, "wibble": 2}}]}, "unknown property 'wibble'"),
    ("long_label", {"id": "a", "name": "x", "label": "this label is way too long", "run": [{"do": "add", "props": {"id": 1}}]}, "label"),
    ("bad_param_type", {"id": "a", "name": "x", "params": [{"id": "p", "type": "color"}], "run": [{"do": "add", "props": {"id": 1}}]}, "type must be"),
    ("ok_minimal", {"id": "ok-1", "name": "Fine", "run": [{"do": "add", "props": {"id": 1}}]}, None),
    ("script_ok", {"id": "s", "name": "S", "script": "function run(p) end",
                   "params": [{"id": "g", "type": "group", "count": 2, "button": {"label": "Next", "call": "next_free"}}]}, None),
    ("script_and_run", {"id": "s", "name": "S", "script": "x = 1", "run": [{"do": "add", "props": {"id": 1}}]}, "either a script"),
    ("empty_script", {"id": "s", "name": "S", "script": ""}, "script must be"),
    ("button_needs_script", {"id": "s", "name": "S", "params": [{"id": "g", "button": {"label": "Go", "call": "f"}}],
                             "run": [{"do": "add", "props": {"id": 1}}]}, "only for script tools"),
    ("bad_button", {"id": "s", "name": "S", "script": "x = 1", "params": [{"id": "g", "button": {"label": "Go", "call": "1f"}}]},
     "button needs"),
    ("count_not_group", {"id": "s", "name": "S", "script": "x = 1", "params": [{"id": "g", "type": "int", "count": 2}]},
     "count must be"),
    ("no_run_no_script", {"id": "s", "name": "S"}, "or give a script"),
]


def main():
    out = {"cases": [], "validation": []}
    for c in CASES:
        name, recipe, params, sel, err = c[:5]
        limits = c[5] if len(c) > 5 else None
        rec = RE.validate_recipe(recipe)
        selection = [(s["uid"], RE.parse_object_string(s["data"])) for s in sel]
        entry = {"name": name, "recipe": rec, "params": params, "selection": sel, "view": VIEW}
        if limits:
            entry["limits"] = limits
        try:
            res = RE.run_recipe(rec, params, selection, VIEW, limits, seed=1)
            if err:
                raise SystemExit(f"{name}: expected error '{err}' but got {res}")
            entry["expect"] = res
        except RE.RecipeError as e:
            if not err:
                raise SystemExit(f"{name}: unexpected error {e}")
            if err not in str(e):
                raise SystemExit(f"{name}: error '{e}' doesn't contain '{err}'")
            entry["expect_error"] = err
        out["cases"].append(entry)
    for name, recipe, err in VALIDATION:
        try:
            RE.validate_recipe(recipe)
            if err:
                raise SystemExit(f"validation {name}: expected error '{err}'")
        except RE.RecipeError as e:
            if not err or err not in str(e):
                raise SystemExit(f"validation {name}: got '{e}', expected '{err}'")
        out["validation"].append({"name": name, "recipe": recipe, "expect_error": err})
    with open(os.path.join(HERE, "recipe_vectors.json"), "w", encoding="utf-8") as f:
        json.dump(out, f, indent=1, ensure_ascii=False)
    print(f"wrote {len(out['cases'])} cases, {len(out['validation'])} validation cases")


if __name__ == "__main__":
    main()
