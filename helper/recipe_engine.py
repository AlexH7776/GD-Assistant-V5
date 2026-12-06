"""
Recipe tools: the small, safe language Claude uses to define reusable editor
tools (the buttons the mod adds to the editor).

This is the reference implementation. The mod contains a C++ port
(mod/src/recipe/RecipeEngine.cpp) that must behave the same way; both are
checked against tests/recipe_vectors.json.

A recipe is JSON:

    {
      "id": "staircase", "name": "Staircase", "label": "Stairs",
      "description": "Builds stairs up and to the right of the selection",
      "selection": "required",            # required | optional | none
      "icon": 1,                          # optional object id shown on the button
      "params": [{"id": "steps", "label": "Steps", "type": "int",
                  "default": 5, "min": 1, "max": 200}],
      "run": [ ...actions... ]
    }

Actions:
    {"do": "set", "var": "a", "value": EXPR}
    {"do": "repeat", "count": EXPR, "var": "i", "body": [...]}     # i = 0..count-1
    {"do": "for_each", "var": "o", "body": [...]}                  # each selected object
    {"do": "if", "cond": EXPR, "then": [...], "else": [...]}
    {"do": "add", "props": {...}, "var": "n"}                      # var optional
    {"do": "copy", "of": "o", "props": {...}, "var": "n"}          # clone o + overrides
    {"do": "edit", "of": "o", "props": {...}, "unset": ["57"]}
    {"do": "delete", "of": "o"}

Prop values: JSON numbers/bools are literals; JSON strings are expressions.
A literal text value needs single quotes inside the string: "'1.2.3'".
Setting a prop to '' removes it.
"""

from __future__ import annotations

import math
import random
import re
from collections import OrderedDict

# --------------------------------------------------------------------------
# Object property aliases (shared with gdlevel.py and the C++ engine)
# name -> (key, type, default)   type: num | bool | str
# --------------------------------------------------------------------------
ALIASES: "OrderedDict[str, tuple[str, str, object]]" = OrderedDict([
    ("id", ("1", "num", 0)),
    ("x", ("2", "num", 0)),
    ("y", ("3", "num", 0)),
    ("flip_x", ("4", "bool", 0)),
    ("flip_y", ("5", "bool", 0)),
    ("rot", ("6", "num", 0)),
    ("rotation", ("6", "num", 0)),
    ("red", ("7", "num", 0)),
    ("green", ("8", "num", 0)),
    ("blue", ("9", "num", 0)),
    ("duration", ("10", "num", 0)),
    ("touch_triggered", ("11", "bool", 0)),
    ("editor_layer", ("20", "num", 0)),
    ("color1", ("21", "num", 0)),
    ("color2", ("22", "num", 0)),
    ("target_color", ("23", "num", 0)),
    ("z_layer", ("24", "num", 0)),
    ("z_order", ("25", "num", 0)),
    ("move_x", ("28", "num", 0)),
    ("move_y", ("29", "num", 0)),
    ("easing", ("30", "num", 0)),
    ("text", ("31", "str", "")),
    ("scale", ("32", "num", 1)),
    ("opacity", ("35", "num", 1)),
    ("target_group", ("51", "num", 0)),
    ("groups", ("57", "str", "")),
    ("editor_layer2", ("61", "num", 0)),
    ("spawn_triggered", ("62", "bool", 0)),
    ("multi_trigger", ("87", "bool", 0)),
    ("scale_x", ("128", "num", 1)),
    ("scale_y", ("129", "num", 1)),
])

FUNCTIONS = {
    # name: (min_args, max_args)
    "abs": (1, 1), "floor": (1, 1), "ceil": (1, 1), "round": (1, 1),
    "sqrt": (1, 1), "pow": (2, 2), "sin": (1, 1), "cos": (1, 1),
    "tan": (1, 1), "atan2": (2, 2), "hypot": (2, 2), "sign": (1, 1),
    "min": (1, 64), "max": (1, 64), "clamp": (3, 3), "lerp": (3, 3),
    "rad": (1, 1), "deg": (1, 1), "rand": (0, 0), "randint": (2, 2),
    "int": (1, 1), "num": (1, 1), "str": (1, 1), "len": (1, 1),
    "snap": (2, 2), "ingroup": (2, 2), "addgroup": (2, 2),
    "removegroup": (2, 2),
}

CONSTANTS = {"pi": math.pi, "true": 1.0, "false": 0.0}
RESERVED = set(CONSTANTS) | {"sel", "view"} | set(FUNCTIONS)

SEL_FIELDS = ("count", "min_x", "max_x", "min_y", "max_y", "cx", "cy", "w", "h")
VIEW_FIELDS = ("cx", "cy", "min_x", "max_x", "min_y", "max_y", "w", "h", "ground_y")

IDENT_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")
TOOL_ID_RE = re.compile(r"^[a-z0-9][a-z0-9_-]{0,39}$")
KEY_RE = re.compile(r"^[0-9]{1,4}$")

DEFAULT_LIMITS = {"max_ops": 200_000, "max_new": 20_000, "max_repeat": 100_000}


class RecipeError(Exception):
    pass


# --------------------------------------------------------------------------
# Numbers and strings
# --------------------------------------------------------------------------
def is_numeric_str(s: str) -> bool:
    """Same rule as the C++ isNumeric(): [+-]?(digits[.digits*]|.digits)([eE][+-]?digits)?"""
    n = len(s)
    i = 0
    if i < n and s[i] in "+-":
        i += 1
    digits = 0
    while i < n and s[i] in "0123456789":
        i += 1
        digits += 1
    if i < n and s[i] == ".":
        i += 1
        while i < n and s[i] in "0123456789":
            i += 1
            digits += 1
    if digits == 0:
        return False
    if i < n and s[i] in "eE":
        i += 1
        if i < n and s[i] in "+-":
            i += 1
        exp_digits = 0
        while i < n and s[i] in "0123456789":
            i += 1
            exp_digits += 1
        if exp_digits == 0:
            return False
    return i == n


def fmt_num(x: float) -> str:
    if not math.isfinite(x):
        raise RecipeError("a value became infinite or NaN (check for division by zero)")
    if x == math.floor(x) and abs(x) < 1e15:
        return str(int(x))
    s = "%.4f" % x
    if "." in s:
        s = s.rstrip("0").rstrip(".")
    if s in ("-0", ""):
        s = "0"
    return s


def to_num(v) -> float:
    if isinstance(v, float):
        return v
    if isinstance(v, str):
        if v == "":
            return 0.0
        if is_numeric_str(v):
            return float(v)
        raise RecipeError(f"'{v}' is not a number")
    if isinstance(v, Obj):
        raise RecipeError("an object can't be used as a number (use o.x, o.id, ...)")
    raise RecipeError("value is not a number")


def to_str(v) -> str:
    if isinstance(v, str):
        return v
    if isinstance(v, float):
        return fmt_num(v)
    raise RecipeError("an object can't be used as text")


def truthy(v) -> bool:
    if isinstance(v, float):
        return v != 0.0
    if isinstance(v, str):
        return v != ""
    return True


def _ffloor(x: float) -> float:
    return float(math.floor(x)) if math.isfinite(x) else x


def _fceil(x: float) -> float:
    return float(math.ceil(x)) if math.isfinite(x) else x


def _ftrunc(x: float) -> float:
    return float(math.trunc(x)) if math.isfinite(x) else x


def _safe_int(x: float) -> bool:
    return math.isfinite(x) and abs(x) <= 1e15


def parse_groups(s: str) -> list[int]:
    out = []
    for part in s.split("."):
        part = part.strip()
        if part and len(part) <= 9 and all(ch in "0123456789" for ch in part):
            out.append(int(part))
    return out


# --------------------------------------------------------------------------
# Tokenizer / parser
# --------------------------------------------------------------------------
_OPS2 = ("==", "!=", "<=", ">=", "&&", "||")
DIGITS = "0123456789"
IDENT_START = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_"
IDENT_CHARS = IDENT_START + DIGITS
_OPS1 = "<>+-*/%()!,.?:"


def tokenize(src: str):
    toks = []
    i = 0
    n = len(src)
    while i < n:
        c = src[i]
        if c in " \t\r\n":
            i += 1
            continue
        if c in DIGITS or (c == "." and i + 1 < n and src[i + 1] in DIGITS):
            j = i
            while j < n and src[j] in DIGITS:
                j += 1
            if j < n and src[j] == ".":
                j += 1
                while j < n and src[j] in DIGITS:
                    j += 1
            if j < n and src[j] in "eE":
                k = j + 1
                if k < n and src[k] in "+-":
                    k += 1
                if k < n and src[k] in DIGITS:
                    while k < n and src[k] in DIGITS:
                        k += 1
                    j = k
            toks.append(("num", float(src[i:j])))
            i = j
            continue
        if c in IDENT_START:
            j = i
            while j < n and src[j] in IDENT_CHARS:
                j += 1
            toks.append(("id", src[i:j]))
            i = j
            continue
        if c == "'":
            j = i + 1
            buf = []
            while True:
                if j >= n:
                    raise RecipeError(f"unterminated string in: {src}")
                ch = src[j]
                if ch == "\\" and j + 1 < n:
                    buf.append(src[j + 1])
                    j += 2
                    continue
                if ch == "'":
                    j += 1
                    break
                buf.append(ch)
                j += 1
            toks.append(("str", "".join(buf)))
            i = j
            continue
        two = src[i:i + 2]
        if two in _OPS2:
            toks.append(("op", two))
            i += 2
            continue
        if c in _OPS1:
            toks.append(("op", c))
            i += 1
            continue
        raise RecipeError(f"unexpected character '{c}' in: {src}")
    toks.append(("end", None))
    return toks


class _Parser:
    def __init__(self, src: str):
        self.src = src
        self.toks = tokenize(src)
        self.pos = 0

    def peek(self):
        return self.toks[self.pos]

    def next(self):
        t = self.toks[self.pos]
        self.pos += 1
        return t

    def accept(self, op):
        t = self.peek()
        if t[0] == "op" and t[1] == op:
            self.pos += 1
            return True
        return False

    def expect(self, op):
        if not self.accept(op):
            raise RecipeError(f"expected '{op}' in: {self.src}")

    def parse(self):
        e = self.ternary()
        if self.peek()[0] != "end":
            raise RecipeError(f"unexpected '{self.peek()[1]}' in: {self.src}")
        return e

    def ternary(self):
        c = self.or_()
        if self.accept("?"):
            a = self.ternary()
            self.expect(":")
            b = self.ternary()
            return ("cond", c, a, b)
        return c

    def or_(self):
        l = self.and_()
        while self.accept("||"):
            l = ("or", l, self.and_())
        return l

    def and_(self):
        l = self.eq()
        while self.accept("&&"):
            l = ("and", l, self.eq())
        return l

    def eq(self):
        l = self.rel()
        while True:
            if self.accept("=="):
                l = ("bin", "==", l, self.rel())
            elif self.accept("!="):
                l = ("bin", "!=", l, self.rel())
            else:
                return l

    def rel(self):
        l = self.add()
        while True:
            for op in ("<=", ">=", "<", ">"):
                if self.accept(op):
                    l = ("bin", op, l, self.add())
                    break
            else:
                return l

    def add(self):
        l = self.mul()
        while True:
            if self.accept("+"):
                l = ("bin", "+", l, self.mul())
            elif self.accept("-"):
                l = ("bin", "-", l, self.mul())
            else:
                return l

    def mul(self):
        l = self.unary()
        while True:
            if self.accept("*"):
                l = ("bin", "*", l, self.unary())
            elif self.accept("/"):
                l = ("bin", "/", l, self.unary())
            elif self.accept("%"):
                l = ("bin", "%", l, self.unary())
            else:
                return l

    def unary(self):
        if self.accept("-"):
            return ("neg", self.unary())
        if self.accept("!"):
            return ("not", self.unary())
        if self.accept("+"):
            return self.unary()
        return self.postfix()

    def postfix(self):
        e = self.primary()
        while self.accept("."):
            t = self.next()
            if t[0] != "id":
                raise RecipeError(f"expected a name after '.' in: {self.src}")
            e = ("member", e, t[1])
        return e

    def primary(self):
        t = self.next()
        if t[0] == "num":
            return ("num", t[1])
        if t[0] == "str":
            return ("str", t[1])
        if t[0] == "id":
            name = t[1]
            if self.accept("("):
                args = []
                if not self.accept(")"):
                    while True:
                        args.append(self.ternary())
                        if self.accept(")"):
                            break
                        self.expect(",")
                if name not in FUNCTIONS:
                    raise RecipeError(f"unknown function '{name}' in: {self.src}")
                lo, hi = FUNCTIONS[name]
                if not (lo <= len(args) <= hi):
                    raise RecipeError(f"{name}() takes {lo}{'' if lo == hi else '-' + str(hi)} argument(s) in: {self.src}")
                return ("call", name, args)
            if name in CONSTANTS:
                return ("num", CONSTANTS[name])
            return ("var", name)
        if t[0] == "op" and t[1] == "(":
            e = self.ternary()
            self.expect(")")
            return e
        raise RecipeError(f"unexpected {'end of expression' if t[0] == 'end' else repr(t[1])} in: {self.src}")


def parse_expr(src) :
    if isinstance(src, bool):
        return ("num", 1.0 if src else 0.0)
    if isinstance(src, (int, float)):
        return ("num", float(src))
    if not isinstance(src, str):
        raise RecipeError(f"expected an expression string or number, got {type(src).__name__}")
    return _Parser(src).parse()


# --------------------------------------------------------------------------
# Runtime values
# --------------------------------------------------------------------------
class Obj:
    __slots__ = ("uid", "props", "is_new", "deleted", "dirty")

    def __init__(self, uid: int, props: "OrderedDict[str, str]", is_new: bool):
        self.uid = uid
        self.props = props
        self.is_new = is_new
        self.deleted = False
        self.dirty = False

    def get_member(self, name: str):
        if name == "uid":
            return float(self.uid)
        if name in ALIASES:
            key, typ, default = ALIASES[name]
            raw = self.props.get(key)
            if typ == "str":
                return raw if raw is not None else default
            if raw is None or raw == "":
                return float(default)
            if is_numeric_str(raw):
                return float(raw)
            return raw
        if len(name) > 1 and name[0] in "kn" and all(ch in "0123456789" for ch in name[1:]):
            key = str(int(name[1:]))
            raw = self.props.get(key)
            if name[0] == "k":
                return raw if raw is not None else ""
            if raw is None or raw == "":
                return 0.0
            return to_num(raw)
        raise RecipeError(f"unknown object property '{name}' (use an alias like x, y, rot, groups, or k<key>/n<key>)")


def resolve_key(name: str) -> str:
    if name in ALIASES:
        return ALIASES[name][0]
    if KEY_RE.match(name):
        return str(int(name))
    raise RecipeError(f"unknown property '{name}' (use an alias like x, y, rot, groups, or a numeric GD key)")


def parse_object_string(s: str) -> "OrderedDict[str, str]":
    parts = s.strip().rstrip(";").split(",")
    props: "OrderedDict[str, str]" = OrderedDict()
    for i in range(0, len(parts) - 1, 2):
        k = parts[i].strip()
        if k == "":
            continue
        props[k] = parts[i + 1]
    return props


def serialize_object(props: "OrderedDict[str, str]") -> str:
    out = []
    if "1" in props:
        out.append("1," + props["1"])
    for k, v in props.items():
        if k == "1":
            continue
        out.append(f"{k},{v}")
    return ",".join(out)


# --------------------------------------------------------------------------
# Validation
# --------------------------------------------------------------------------
PARAM_TYPES = ("number", "int", "bool", "text", "group")
MAX_SCRIPT = 100000
BUTTON_COLORS = ("green", "cyan", "pink", "orange", "gray", "blue", "magenta", "salmon")
PLACEMENTS = ("edit_tab", "side_menu")  # where a tool's buttons go in the editor


def _check_var(name, where):
    if not isinstance(name, str) or not IDENT_RE.match(name):
        raise RecipeError(f"{where}: '{name}' is not a valid variable name")
    if name in RESERVED:
        raise RecipeError(f"{where}: '{name}' is a reserved name")


def _validate_props(props, where):
    if not isinstance(props, dict):
        raise RecipeError(f"{where}: props must be an object")
    if len(props) > 64:
        raise RecipeError(f"{where}: too many props")
    for k, v in props.items():
        resolve_key(k)
        parse_expr(v)


def _validate_actions(actions, where, depth, counter):
    if not isinstance(actions, list):
        raise RecipeError(f"{where}: must be a list of actions")
    if depth > 16:
        raise RecipeError(f"{where}: actions are nested too deeply")
    for idx, a in enumerate(actions):
        counter[0] += 1
        if counter[0] > 500:
            raise RecipeError("recipe has too many actions (max 500)")
        w = f"{where}[{idx}]"
        if not isinstance(a, dict) or "do" not in a:
            raise RecipeError(f"{w}: each action needs a \"do\" field")
        op = a["do"]
        if op == "set":
            _check_var(a.get("var"), w)
            if "value" not in a:
                raise RecipeError(f"{w}: set needs \"value\"")
            parse_expr(a["value"])
        elif op == "repeat":
            if "count" not in a:
                raise RecipeError(f"{w}: repeat needs \"count\"")
            parse_expr(a["count"])
            _check_var(a.get("var", "i"), w)
            _validate_actions(a.get("body", []), w + ".body", depth + 1, counter)
        elif op == "for_each":
            _check_var(a.get("var", "o"), w)
            _validate_actions(a.get("body", []), w + ".body", depth + 1, counter)
        elif op == "if":
            if "cond" not in a:
                raise RecipeError(f"{w}: if needs \"cond\"")
            parse_expr(a["cond"])
            _validate_actions(a.get("then", []), w + ".then", depth + 1, counter)
            _validate_actions(a.get("else", []), w + ".else", depth + 1, counter)
        elif op in ("add", "copy", "edit"):
            if op in ("copy", "edit"):
                _check_var(a.get("of"), w)
            props = a.get("props", {})
            _validate_props(props, w)
            if op == "add":
                keys = {resolve_key(k) for k in props}
                if "1" not in keys:
                    raise RecipeError(f"{w}: add needs an \"id\" prop (the object ID)")
            if op in ("add", "copy") and "var" in a:
                _check_var(a["var"], w)
            if op == "edit":
                unset = a.get("unset", [])
                if not isinstance(unset, list):
                    raise RecipeError(f"{w}: unset must be a list")
                for k in unset:
                    resolve_key(str(k))
        elif op == "delete":
            _check_var(a.get("of"), w)
        else:
            raise RecipeError(f"{w}: unknown action \"{op}\" (use set, repeat, for_each, if, add, copy, edit, delete)")


def validate_recipe(recipe) -> dict:
    """Validates a recipe and returns a normalized copy. Raises RecipeError."""
    if not isinstance(recipe, dict):
        raise RecipeError("recipe must be a JSON object")
    rid = recipe.get("id")
    if not isinstance(rid, str) or not TOOL_ID_RE.match(rid):
        raise RecipeError("id must be 1-40 chars of a-z, 0-9, - or _ (starting with a letter or digit)")
    name = recipe.get("name")
    if not isinstance(name, str) or not (1 <= len(name) <= 40):
        raise RecipeError("name must be 1-40 characters")
    label = recipe.get("label", name)
    if not isinstance(label, str) or not (1 <= len(label) <= 14):
        raise RecipeError("label (button text) must be 1-14 characters")
    desc = recipe.get("description", "")
    if not isinstance(desc, str) or len(desc) > 300:
        raise RecipeError("description must be at most 300 characters")
    sel = recipe.get("selection", "optional")
    if sel not in ("required", "optional", "none"):
        raise RecipeError("selection must be required, optional or none")
    icon = recipe.get("icon")
    if icon is not None and (isinstance(icon, bool) or not isinstance(icon, int) or icon <= 0):
        raise RecipeError("icon must be a positive object id")
    color = recipe.get("color", "cyan")
    if color not in BUTTON_COLORS:
        raise RecipeError(f"color must be one of {', '.join(BUTTON_COLORS)}")
    placement = recipe.get("placement")
    if placement is not None and (not isinstance(placement, list)
                                  or any(not isinstance(p, str) or p not in PLACEMENTS for p in placement)
                                  or len(set(placement)) != len(placement)):
        raise RecipeError(f"placement must be a list of distinct places: {', '.join(PLACEMENTS)}")
    popup_scale = recipe.get("popup_scale")
    if popup_scale is not None and (isinstance(popup_scale, bool) or not isinstance(popup_scale, (int, float))
                                    or not (0.4 <= popup_scale <= 1.5)):
        raise RecipeError("popup_scale must be a number from 0.4 to 1.5")
    script = recipe.get("script")
    if script is not None and (not isinstance(script, str) or not (1 <= len(script) <= MAX_SCRIPT)):
        raise RecipeError(f"script must be Lua source text (1-{MAX_SCRIPT} characters)")
    if script is not None and "run" in recipe:
        raise RecipeError("a tool has either a script or run actions, not both")
    params = recipe.get("params", [])
    if not isinstance(params, list) or len(params) > 10:
        raise RecipeError("params must be a list of at most 10 params")
    seen = set()
    norm_params = []
    for p in params:
        if not isinstance(p, dict):
            raise RecipeError("each param must be an object")
        pid = p.get("id")
        _check_var(pid, "param")
        if pid in seen:
            raise RecipeError(f"duplicate param '{pid}'")
        seen.add(pid)
        ptype = p.get("type", "number")
        if ptype not in PARAM_TYPES:
            raise RecipeError(f"param '{pid}': type must be one of {', '.join(PARAM_TYPES)}")
        plabel = p.get("label", pid)
        if not isinstance(plabel, str) or not (1 <= len(plabel) <= 24):
            raise RecipeError(f"param '{pid}': label must be 1-24 characters")
        default = p.get("default", "" if ptype == "text" else 0)
        if ptype == "text":
            if not isinstance(default, str):
                raise RecipeError(f"param '{pid}': default must be text")
        elif ptype == "bool":
            if not isinstance(default, (bool, int, float)):
                raise RecipeError(f"param '{pid}': default must be true/false")
            default = bool(default)
        else:
            if isinstance(default, bool) or not isinstance(default, (int, float)):
                raise RecipeError(f"param '{pid}': default must be a number")
        np = {"id": pid, "label": plabel, "type": ptype, "default": default}
        for bound in ("min", "max"):
            if bound in p:
                if ptype not in ("number", "int", "group") or isinstance(p[bound], bool) or not isinstance(p[bound], (int, float)):
                    raise RecipeError(f"param '{pid}': {bound} must be a number (only for number/int/group params)")
                np[bound] = p[bound]
        if "count" in p:
            c = p["count"]
            if ptype != "group" or isinstance(c, bool) or not isinstance(c, int) or not (1 <= c <= 10):
                raise RecipeError(f"param '{pid}': count must be 1-10 (only for group params)")
            np["count"] = c
        if "button" in p:
            b = p["button"]
            if script is None:
                raise RecipeError(f"param '{pid}': buttons are only for script tools")
            if not isinstance(b, dict) or not isinstance(b.get("label"), str) or not (1 <= len(b["label"]) <= 14) \
                    or not isinstance(b.get("call"), str) or not IDENT_RE.match(b["call"]):
                raise RecipeError(f"param '{pid}': button needs a label (1-14 characters) and call (a function name)")
            np["button"] = {"label": b["label"], "call": b["call"]}
        if "slider" in p:
            s = p["slider"]
            if not isinstance(s, bool):
                raise RecipeError(f"param '{pid}': slider must be true/false")
            if s:
                if ptype not in ("number", "int") or "min" not in np or "max" not in np or not (np["max"] > np["min"]):
                    raise RecipeError(f"param '{pid}': slider needs a number/int param with min < max")
                np["slider"] = True
        if "auto_free" in p:
            a = p["auto_free"]
            if not isinstance(a, bool):
                raise RecipeError(f"param '{pid}': auto_free must be true/false")
            if a:
                if ptype != "group":
                    raise RecipeError(f"param '{pid}': auto_free is only for group params")
                np["auto_free"] = True
        if "picker" in p:
            if p["picker"] != "font" or ptype != "text":
                raise RecipeError(f"param '{pid}': picker must be \"font\" (only for text params)")
            np["picker"] = "font"
        norm_params.append(np)
    out = {
        "id": rid, "name": name, "label": label, "description": desc,
        "selection": sel, "color": color, "params": norm_params,
    }
    if script is not None:
        out["script"] = script
    else:
        run = recipe.get("run")
        if not isinstance(run, list) or not run:
            raise RecipeError("run must be a non-empty list of actions (or give a script)")
        _validate_actions(run, "run", 0, [0])
        out["run"] = run
    if icon is not None:
        out["icon"] = icon
    if placement is not None:
        out["placement"] = list(placement)
    if popup_scale is not None:
        out["popup_scale"] = popup_scale
    return out


def coerce_params(recipe: dict, given: dict | None) -> dict:
    given = given or {}
    out = {}
    for p in recipe.get("params", []):
        pid, ptype = p["id"], p.get("type", "number")
        v = given.get(pid, p.get("default"))
        if ptype == "text":
            out[pid] = v if isinstance(v, str) else to_str(float(v)) if isinstance(v, (int, float)) else ""
            continue
        if ptype == "bool":
            if isinstance(v, str):
                v = v.strip().lower() in ("1", "true", "yes", "on")
            out[pid] = 1.0 if v else 0.0
            continue
        try:
            x = to_num(v) if isinstance(v, str) else float(v)
        except (RecipeError, TypeError, ValueError):
            x = float(p.get("default", 0))
        if not math.isfinite(x):
            x = float(p.get("default", 0))
        if ptype in ("int", "group"):
            x = float(math.trunc(x))
        if "min" in p:
            x = max(x, float(p["min"]))
        if "max" in p:
            x = min(x, float(p["max"]))
        out[pid] = x
    return out


# --------------------------------------------------------------------------
# Execution
# --------------------------------------------------------------------------
class _Run:
    def __init__(self, recipe, params, selection, view, limits, rng):
        self.recipe = recipe
        self.vars = dict(params)
        self.selected = [Obj(uid, OrderedDict(props), False) for uid, props in selection]
        self.new_objs: list[Obj] = []
        self.next_ref = -1
        self.ops = 0
        self.limits = limits
        self.rng = rng
        self.sel = self._sel_record()
        v = view or {}
        self.view = {k: float(v.get(k, 0.0)) for k in VIEW_FIELDS}
        self.ast_cache = {}

    def _sel_record(self):
        rec = {k: 0.0 for k in SEL_FIELDS}
        xs, ys = [], []
        for o in self.selected:
            xs.append(o.get_member("x") if isinstance(o.get_member("x"), float) else 0.0)
            ys.append(o.get_member("y") if isinstance(o.get_member("y"), float) else 0.0)
        if xs:
            rec["count"] = float(len(xs))
            rec["min_x"], rec["max_x"] = min(xs), max(xs)
            rec["min_y"], rec["max_y"] = min(ys), max(ys)
            rec["cx"] = (rec["min_x"] + rec["max_x"]) / 2
            rec["cy"] = (rec["min_y"] + rec["max_y"]) / 2
            rec["w"] = rec["max_x"] - rec["min_x"]
            rec["h"] = rec["max_y"] - rec["min_y"]
        return rec

    def tick(self):
        self.ops += 1
        if self.ops > self.limits["max_ops"]:
            raise RecipeError(f"tool ran too long (more than {self.limits['max_ops']} steps)")

    def ast(self, src):
        key = (type(src).__name__, src)
        a = self.ast_cache.get(key)
        if a is None:
            a = parse_expr(src)
            self.ast_cache[key] = a
        return a

    # ---- expressions ----
    def ev(self, node):
        self.tick()
        t = node[0]
        if t == "num" or t == "str":
            return node[1]
        if t == "var":
            name = node[1]
            if name in self.vars:
                return self.vars[name]
            if name in ("sel", "view"):
                raise RecipeError(f"'{name}' needs a field, like {name}.cx")
            raise RecipeError(f"unknown variable '{name}'")
        if t == "member":
            base = node[1]
            name = node[2]
            if base[0] == "var" and base[1] == "sel" and "sel" not in self.vars:
                if name not in SEL_FIELDS:
                    raise RecipeError(f"sel has no field '{name}' (use {', '.join(SEL_FIELDS)})")
                return self.sel[name]
            if base[0] == "var" and base[1] == "view" and "view" not in self.vars:
                if name not in VIEW_FIELDS:
                    raise RecipeError(f"view has no field '{name}' (use {', '.join(VIEW_FIELDS)})")
                return self.view[name]
            v = self.ev(base)
            if not isinstance(v, Obj):
                raise RecipeError(f"'.{name}' used on something that isn't an object")
            return v.get_member(name)
        if t == "neg":
            return -to_num(self.ev(node[1]))
        if t == "not":
            return 0.0 if truthy(self.ev(node[1])) else 1.0
        if t == "and":
            return 1.0 if (truthy(self.ev(node[1])) and truthy(self.ev(node[2]))) else 0.0
        if t == "or":
            return 1.0 if (truthy(self.ev(node[1])) or truthy(self.ev(node[2]))) else 0.0
        if t == "cond":
            return self.ev(node[2]) if truthy(self.ev(node[1])) else self.ev(node[3])
        if t == "bin":
            return self.binop(node[1], self.ev(node[2]), self.ev(node[3]))
        if t == "call":
            return self.call(node[1], [self.ev(a) for a in node[2]])
        raise RecipeError("bad expression")

    def binop(self, op, a, b):
        if op == "+":
            if isinstance(a, str) or isinstance(b, str):
                return to_str(a) + to_str(b)
            return to_num(a) + to_num(b)
        if op == "-":
            return to_num(a) - to_num(b)
        if op == "*":
            return to_num(a) * to_num(b)
        if op == "/":
            d = to_num(b)
            if d == 0:
                raise RecipeError("division by zero")
            return to_num(a) / d
        if op == "%":
            d = to_num(b)
            if d == 0:
                raise RecipeError("modulo by zero")
            return math.fmod(to_num(a), d)
        if op in ("==", "!="):
            eq = self.equal(a, b)
            return 1.0 if (eq if op == "==" else not eq) else 0.0
        x, y = to_num(a), to_num(b)
        r = {"<": x < y, "<=": x <= y, ">": x > y, ">=": x >= y}[op]
        return 1.0 if r else 0.0

    @staticmethod
    def equal(a, b):
        if isinstance(a, Obj) or isinstance(b, Obj):
            return a is b
        if isinstance(a, float) and isinstance(b, float):
            return a == b
        if isinstance(a, str) and isinstance(b, str):
            return a == b
        s = a if isinstance(a, str) else b
        n = b if isinstance(a, str) else a
        if s == "":
            return n == 0.0
        if is_numeric_str(s):
            return float(s) == n
        return False

    def call(self, name, args):
        N = to_num
        if name == "abs": return abs(N(args[0]))
        if name == "floor": return _ffloor(N(args[0]))
        if name == "ceil": return _fceil(N(args[0]))
        if name == "round": return _ffloor(N(args[0]) + 0.5)
        if name == "sqrt":
            x = N(args[0])
            if x < 0: raise RecipeError("sqrt of a negative number")
            return math.sqrt(x)
        if name == "pow":
            a, b = N(args[0]), N(args[1])
            try:
                r = math.pow(a, b)
            except (ValueError, OverflowError):
                raise RecipeError("pow() result is not a real number")
            return r
        if name == "sin": return math.sin(N(args[0]))
        if name == "cos": return math.cos(N(args[0]))
        if name == "tan": return math.tan(N(args[0]))
        if name == "atan2": return math.atan2(N(args[0]), N(args[1]))
        if name == "hypot": return math.hypot(N(args[0]), N(args[1]))
        if name == "sign":
            x = N(args[0])
            return 1.0 if x > 0 else (-1.0 if x < 0 else 0.0)
        if name == "min": return min(N(a) for a in args)
        if name == "max": return max(N(a) for a in args)
        if name == "clamp": return min(max(N(args[0]), N(args[1])), N(args[2]))
        if name == "lerp":
            a, b, t = N(args[0]), N(args[1]), N(args[2])
            return a + (b - a) * t
        if name == "rad": return N(args[0]) * math.pi / 180.0
        if name == "deg": return N(args[0]) * 180.0 / math.pi
        if name == "rand": return self.rng.random()
        if name == "randint":
            a, b = N(args[0]), N(args[1])
            if not (_safe_int(a) and _safe_int(b)):
                raise RecipeError("randint() needs numbers between -1e15 and 1e15")
            lo, hi = math.trunc(a), math.trunc(b)
            if hi < lo: lo, hi = hi, lo
            return float(self.rng.randint(lo, hi))
        if name == "int": return _ftrunc(N(args[0]))
        if name == "num": return N(args[0])
        if name == "str": return to_str(args[0])
        if name == "len": return float(len(to_str(args[0]).encode("utf-8")))
        if name == "snap":
            g = N(args[1])
            if g == 0: raise RecipeError("snap() grid size can't be 0")
            return _ffloor(N(args[0]) / g + 0.5) * g
        if name in ("ingroup", "addgroup", "removegroup"):
            gs = parse_groups(to_str(args[0]))
            gn = N(args[1])
            if not (math.isfinite(gn) and abs(gn) <= 1e9):
                raise RecipeError("group ID out of range")
            g = math.trunc(gn)
            if name == "ingroup":
                return 1.0 if g in gs else 0.0
            if name == "addgroup":
                if g <= 0:
                    raise RecipeError("group IDs must be positive")
                if g not in gs:
                    gs.append(g)
            else:
                gs = [x for x in gs if x != g]
            return ".".join(str(x) for x in gs)
        raise RecipeError(f"unknown function {name}")

    # ---- actions ----
    def resolve_obj(self, name, where):
        v = self.vars.get(name)
        if not isinstance(v, Obj):
            raise RecipeError(f"{where}: '{name}' is not an object (use a for_each variable or an add/copy var)")
        if v.deleted:
            raise RecipeError(f"{where}: '{name}' was already deleted")
        return v

    def eval_props(self, props):
        out = []
        for k, src in props.items():
            key = resolve_key(k)
            v = self.ev(self.ast(src))
            if isinstance(v, Obj):
                raise RecipeError(f"prop '{k}' can't be set to an object")
            out.append((key, to_str(v)))
        return out

    @staticmethod
    def apply_props(obj, pairs):
        for key, val in pairs:
            if val == "":
                obj.props.pop(key, None)
            else:
                obj.props[key] = val

    def new_obj(self, props):
        if len(self.new_objs) >= self.limits["max_new"]:
            raise RecipeError(f"tool tried to create more than {self.limits['max_new']} objects")
        o = Obj(self.next_ref, props, True)
        self.next_ref -= 1
        self.new_objs.append(o)
        return o

    def run_actions(self, actions):
        for a in actions:
            self.tick()
            op = a["do"]
            if op == "set":
                v = self.ev(self.ast(a["value"]))
                self.vars[a["var"]] = v
            elif op == "repeat":
                n = to_num(self.ev(self.ast(a["count"])))
                if not math.isfinite(n):
                    raise RecipeError("repeat count must be a finite number")
                n = math.trunc(n)
                if n > self.limits["max_repeat"]:
                    raise RecipeError(f"repeat count {n} is too large (max {self.limits['max_repeat']})")
                var = a.get("var", "i")
                body = a.get("body", [])
                for i in range(max(0, n)):
                    self.vars[var] = float(i)
                    self.run_actions(body)
            elif op == "for_each":
                var = a.get("var", "o")
                body = a.get("body", [])
                for o in list(self.selected):
                    if o.deleted:
                        continue
                    self.vars[var] = o
                    self.run_actions(body)
            elif op == "if":
                if truthy(self.ev(self.ast(a["cond"]))):
                    self.run_actions(a.get("then", []))
                else:
                    self.run_actions(a.get("else", []))
            elif op == "add":
                pairs = self.eval_props(a.get("props", {}))
                o = self.new_obj(OrderedDict())
                self.apply_props(o, pairs)
                if "1" not in o.props:
                    raise RecipeError("add: object id evaluated to ''")
                if "var" in a:
                    self.vars[a["var"]] = o
            elif op == "copy":
                src = self.resolve_obj(a["of"], "copy")
                pairs = self.eval_props(a.get("props", {}))
                o = self.new_obj(OrderedDict(src.props))
                self.apply_props(o, pairs)
                if "var" in a:
                    self.vars[a["var"]] = o
            elif op == "edit":
                o = self.resolve_obj(a["of"], "edit")
                pairs = self.eval_props(a.get("props", {}))
                self.apply_props(o, pairs)
                for k in a.get("unset", []):
                    o.props.pop(resolve_key(str(k)), None)
                o.dirty = True
            elif op == "delete":
                o = self.resolve_obj(a["of"], "delete")
                o.deleted = True
                if o.is_new:
                    self.new_objs = [x for x in self.new_objs if x is not o]
            else:
                raise RecipeError(f"unknown action {op}")

    def result(self):
        removed, replaced, added, select = [], [], [], []
        for o in self.selected:
            if o.deleted:
                removed.append(o.uid)
            elif o.dirty:
                replaced.append({"uid": o.uid, "data": serialize_object(o.props)})
                select.append(o.uid)
        for o in self.new_objs:
            added.append({"ref": o.uid, "data": serialize_object(o.props)})
            select.append(o.uid)
        return {"remove": removed, "replace": replaced, "add": added, "select": select}


def run_recipe(recipe: dict, params: dict | None, selection: list, view: dict | None = None,
               limits: dict | None = None, seed: int | None = None) -> dict:
    """
    selection: list of (uid, props_dict) for the selected objects.
    Returns {"remove": [uid], "replace": [{uid, data}], "add": [{ref, data}], "select": [...]}.
    """
    lim = dict(DEFAULT_LIMITS)
    if limits:
        lim.update(limits)
    if recipe.get("selection") == "required" and not selection:
        raise RecipeError("select some objects first")
    r = _Run(recipe, coerce_params(recipe, params), selection, view, lim, random.Random(seed))
    r.run_actions(recipe["run"])
    return r.result()
