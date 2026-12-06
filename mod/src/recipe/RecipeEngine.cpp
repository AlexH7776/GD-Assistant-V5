// C++ port of helper/recipe_engine.py. Keep the two in sync: the same
// tests/recipe_vectors.json is checked against both.

#include "RecipeEngine.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <optional>
#include <random>
#include <set>
#include <stdexcept>
#include <variant>

namespace cgd {

// ---------------------------------------------------------------------------
// Props
// ---------------------------------------------------------------------------
std::string const* Props::get(std::string_view key) const {
    for (auto const& [k, v] : items) {
        if (k == key) return &v;
    }
    return nullptr;
}

void Props::set(std::string const& key, std::string value) {
    for (auto& [k, v] : items) {
        if (k == key) {
            v = std::move(value);
            return;
        }
    }
    items.emplace_back(key, std::move(value));
}

void Props::erase(std::string_view key) {
    std::erase_if(items, [&](auto const& p) { return p.first == key; });
}

static std::string_view trimView(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) s.remove_suffix(1);
    return s;
}

Props parseObjectString(std::string_view str) {
    str = trimView(str);
    while (!str.empty() && str.back() == ';') str.remove_suffix(1);
    std::vector<std::string_view> parts;
    size_t start = 0;
    for (size_t i = 0; i <= str.size(); ++i) {
        if (i == str.size() || str[i] == ',') {
            parts.push_back(str.substr(start, i - start));
            start = i + 1;
        }
    }
    Props props;
    for (size_t i = 0; i + 1 < parts.size(); i += 2) {
        auto k = trimView(parts[i]);
        if (k.empty()) continue;
        props.set(std::string(k), std::string(parts[i + 1]));
    }
    return props;
}

std::string serializeObject(Props const& props) {
    std::string out;
    if (auto id = props.get("1")) {
        out += "1,";
        out += *id;
    }
    for (auto const& [k, v] : props.items) {
        if (k == "1") continue;
        if (!out.empty()) out += ',';
        out += k;
        out += ',';
        out += v;
    }
    return out;
}

static bool isDigit(char c) { return c >= '0' && c <= '9'; }
static bool isIdentStart(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static bool isIdentChar(char c) { return isIdentStart(c) || isDigit(c); }

bool isNumeric(std::string_view s) {
    size_t n = s.size(), i = 0;
    if (i < n && (s[i] == '+' || s[i] == '-')) ++i;
    int digits = 0;
    while (i < n && isDigit(s[i])) { ++i; ++digits; }
    if (i < n && s[i] == '.') {
        ++i;
        while (i < n && isDigit(s[i])) { ++i; ++digits; }
    }
    if (digits == 0) return false;
    if (i < n && (s[i] == 'e' || s[i] == 'E')) {
        ++i;
        if (i < n && (s[i] == '+' || s[i] == '-')) ++i;
        int ed = 0;
        while (i < n && isDigit(s[i])) { ++i; ++ed; }
        if (ed == 0) return false;
    }
    return i == n;
}

bool parseNumber(std::string_view s, double& out) {
    if (!isNumeric(s)) return false;
    if (!s.empty() && s[0] == '+') s.remove_prefix(1);
    auto res = std::from_chars(s.data(), s.data() + s.size(), out, std::chars_format::general);
    return res.ec == std::errc() && res.ptr == s.data() + s.size();
}

struct RecipeError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

std::string formatNumber(double x) {
    if (!std::isfinite(x)) throw RecipeError("a value became infinite or NaN (check for division by zero)");
    if (x == std::floor(x) && std::fabs(x) < 1e15) {
        return std::to_string(static_cast<long long>(x));
    }
    char buf[512];
    auto res = std::to_chars(buf, buf + sizeof(buf), x, std::chars_format::fixed, 4);
    if (res.ec != std::errc()) throw RecipeError("number is too large");
    std::string s(buf, res.ptr);
    if (s.find('.') != std::string::npos) {
        while (!s.empty() && s.back() == '0') s.pop_back();
        if (!s.empty() && s.back() == '.') s.pop_back();
    }
    if (s == "-0" || s.empty()) s = "0";
    return s;
}

// ---------------------------------------------------------------------------
// Aliases / functions (must match recipe_engine.py)
// ---------------------------------------------------------------------------
struct Alias {
    char const* name;
    char const* key;
    char type; // n=num b=bool s=str
    double def;
};

static constexpr Alias ALIASES[] = {
    {"id", "1", 'n', 0}, {"x", "2", 'n', 0}, {"y", "3", 'n', 0},
    {"flip_x", "4", 'b', 0}, {"flip_y", "5", 'b', 0},
    {"rot", "6", 'n', 0}, {"rotation", "6", 'n', 0},
    {"red", "7", 'n', 0}, {"green", "8", 'n', 0}, {"blue", "9", 'n', 0},
    {"duration", "10", 'n', 0}, {"touch_triggered", "11", 'b', 0},
    {"editor_layer", "20", 'n', 0}, {"color1", "21", 'n', 0}, {"color2", "22", 'n', 0},
    {"target_color", "23", 'n', 0}, {"z_layer", "24", 'n', 0}, {"z_order", "25", 'n', 0},
    {"move_x", "28", 'n', 0}, {"move_y", "29", 'n', 0}, {"easing", "30", 'n', 0},
    {"text", "31", 's', 0}, {"scale", "32", 'n', 1}, {"opacity", "35", 'n', 1},
    {"target_group", "51", 'n', 0}, {"groups", "57", 's', 0}, {"editor_layer2", "61", 'n', 0},
    {"spawn_triggered", "62", 'b', 0}, {"multi_trigger", "87", 'b', 0},
    {"scale_x", "128", 'n', 1}, {"scale_y", "129", 'n', 1},
};

static Alias const* findAlias(std::string_view name) {
    for (auto const& a : ALIASES) {
        if (name == a.name) return &a;
    }
    return nullptr;
}

struct FuncInfo {
    char const* name;
    int minArgs, maxArgs;
};

static constexpr FuncInfo FUNCTIONS[] = {
    {"abs", 1, 1}, {"floor", 1, 1}, {"ceil", 1, 1}, {"round", 1, 1},
    {"sqrt", 1, 1}, {"pow", 2, 2}, {"sin", 1, 1}, {"cos", 1, 1},
    {"tan", 1, 1}, {"atan2", 2, 2}, {"hypot", 2, 2}, {"sign", 1, 1},
    {"min", 1, 64}, {"max", 1, 64}, {"clamp", 3, 3}, {"lerp", 3, 3},
    {"rad", 1, 1}, {"deg", 1, 1}, {"rand", 0, 0}, {"randint", 2, 2},
    {"int", 1, 1}, {"num", 1, 1}, {"str", 1, 1}, {"len", 1, 1},
    {"snap", 2, 2}, {"ingroup", 2, 2}, {"addgroup", 2, 2}, {"removegroup", 2, 2},
};

static FuncInfo const* findFunc(std::string_view name) {
    for (auto const& f : FUNCTIONS) {
        if (name == f.name) return &f;
    }
    return nullptr;
}

static constexpr double PI = 3.141592653589793;

static bool isReserved(std::string_view name) {
    return name == "pi" || name == "true" || name == "false" || name == "sel" || name == "view" || findFunc(name);
}

static constexpr char const* SEL_FIELDS[] = {"count", "min_x", "max_x", "min_y", "max_y", "cx", "cy", "w", "h"};
static constexpr char const* VIEW_FIELDS[] = {"cx", "cy", "min_x", "max_x", "min_y", "max_y", "w", "h", "ground_y"};

static std::string joinFields(char const* const* begin, char const* const* end) {
    std::string out;
    for (auto it = begin; it != end; ++it) {
        if (!out.empty()) out += ", ";
        out += *it;
    }
    return out;
}

static bool allDigits(std::string_view s) {
    if (s.empty()) return false;
    for (char c : s) if (!isDigit(c)) return false;
    return true;
}

static std::string stripLeadingZeros(std::string_view digits) {
    size_t i = 0;
    while (i + 1 < digits.size() && digits[i] == '0') ++i;
    return std::string(digits.substr(i));
}

// resolve_key(): alias name or 1-4 digit key
static std::string resolveKey(std::string_view name) {
    if (auto a = findAlias(name)) return a->key;
    if (allDigits(name) && name.size() <= 4) return stripLeadingZeros(name);
    throw RecipeError("unknown property '" + std::string(name) + "' (use an alias like x, y, rot, groups, or a numeric GD key)");
}

// ---------------------------------------------------------------------------
// Expressions
// ---------------------------------------------------------------------------
struct Expr {
    enum Kind { Num, Str, Var, Member, Call, Neg, Not, And, Or, Cond, Bin } kind;
    double num = 0;
    std::string str; // string literal / var name / member name / function name / binary op
    std::vector<std::unique_ptr<Expr>> kids;
};
using ExprPtr = std::unique_ptr<Expr>;

static ExprPtr mk(Expr::Kind k) {
    auto e = std::make_unique<Expr>();
    e->kind = k;
    return e;
}

struct Token {
    enum Type { TNum, TId, TStr, TOp, TEnd } type;
    double num = 0;
    std::string text;
};

static std::vector<Token> tokenize(std::string const& src) {
    std::vector<Token> toks;
    size_t i = 0, n = src.size();
    while (i < n) {
        char c = src[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { ++i; continue; }
        if (isDigit(c) || (c == '.' && i + 1 < n && isDigit(src[i + 1]))) {
            size_t j = i;
            while (j < n && isDigit(src[j])) ++j;
            if (j < n && src[j] == '.') {
                ++j;
                while (j < n && isDigit(src[j])) ++j;
            }
            if (j < n && (src[j] == 'e' || src[j] == 'E')) {
                size_t k = j + 1;
                if (k < n && (src[k] == '+' || src[k] == '-')) ++k;
                if (k < n && isDigit(src[k])) {
                    while (k < n && isDigit(src[k])) ++k;
                    j = k;
                }
            }
            Token t{Token::TNum, 0, {}};
            std::string_view sv(src.data() + i, j - i);
            auto res = std::from_chars(sv.data(), sv.data() + sv.size(), t.num, std::chars_format::general);
            if (res.ec != std::errc()) throw RecipeError("bad number in: " + src);
            toks.push_back(std::move(t));
            i = j;
            continue;
        }
        if (isIdentStart(c)) {
            size_t j = i;
            while (j < n && isIdentChar(src[j])) ++j;
            toks.push_back(Token{Token::TId, 0, src.substr(i, j - i)});
            i = j;
            continue;
        }
        if (c == '\'') {
            size_t j = i + 1;
            std::string buf;
            while (true) {
                if (j >= n) throw RecipeError("unterminated string in: " + src);
                char ch = src[j];
                if (ch == '\\' && j + 1 < n) {
                    buf += src[j + 1];
                    j += 2;
                    continue;
                }
                if (ch == '\'') { ++j; break; }
                buf += ch;
                ++j;
            }
            toks.push_back(Token{Token::TStr, 0, std::move(buf)});
            i = j;
            continue;
        }
        if (i + 1 < n) {
            std::string two = src.substr(i, 2);
            if (two == "==" || two == "!=" || two == "<=" || two == ">=" || two == "&&" || two == "||") {
                toks.push_back(Token{Token::TOp, 0, two});
                i += 2;
                continue;
            }
        }
        if (std::string_view("<>+-*/%()!,.?:").find(c) != std::string_view::npos) {
            toks.push_back(Token{Token::TOp, 0, std::string(1, c)});
            ++i;
            continue;
        }
        throw RecipeError(std::string("unexpected character '") + c + "' in: " + src);
    }
    toks.push_back(Token{Token::TEnd, 0, {}});
    return toks;
}

class Parser {
public:
    explicit Parser(std::string const& src) : m_src(src), m_toks(tokenize(src)) {}

    ExprPtr parse() {
        auto e = ternary();
        if (peek().type != Token::TEnd) throw RecipeError("unexpected '" + peek().text + "' in: " + m_src);
        return e;
    }

private:
    std::string const& m_src;
    std::vector<Token> m_toks;
    size_t m_pos = 0;

    Token const& peek() const { return m_toks[m_pos]; }
    Token const& next() { return m_toks[m_pos++]; }
    bool accept(char const* op) {
        auto const& t = peek();
        if (t.type == Token::TOp && t.text == op) { ++m_pos; return true; }
        return false;
    }
    void expect(char const* op) {
        if (!accept(op)) throw RecipeError(std::string("expected '") + op + "' in: " + m_src);
    }
    ExprPtr bin(char const* op, ExprPtr l, ExprPtr r) {
        auto e = mk(Expr::Bin);
        e->str = op;
        e->kids.push_back(std::move(l));
        e->kids.push_back(std::move(r));
        return e;
    }
    ExprPtr ternary() {
        auto c = orExpr();
        if (accept("?")) {
            auto a = ternary();
            expect(":");
            auto b = ternary();
            auto e = mk(Expr::Cond);
            e->kids.push_back(std::move(c));
            e->kids.push_back(std::move(a));
            e->kids.push_back(std::move(b));
            return e;
        }
        return c;
    }
    ExprPtr orExpr() {
        auto l = andExpr();
        while (accept("||")) {
            auto e = mk(Expr::Or);
            e->kids.push_back(std::move(l));
            e->kids.push_back(andExpr());
            l = std::move(e);
        }
        return l;
    }
    ExprPtr andExpr() {
        auto l = eq();
        while (accept("&&")) {
            auto e = mk(Expr::And);
            e->kids.push_back(std::move(l));
            e->kids.push_back(eq());
            l = std::move(e);
        }
        return l;
    }
    ExprPtr eq() {
        auto l = rel();
        while (true) {
            if (accept("==")) l = bin("==", std::move(l), rel());
            else if (accept("!=")) l = bin("!=", std::move(l), rel());
            else return l;
        }
    }
    ExprPtr rel() {
        auto l = add();
        while (true) {
            if (accept("<=")) l = bin("<=", std::move(l), add());
            else if (accept(">=")) l = bin(">=", std::move(l), add());
            else if (accept("<")) l = bin("<", std::move(l), add());
            else if (accept(">")) l = bin(">", std::move(l), add());
            else return l;
        }
    }
    ExprPtr add() {
        auto l = mul();
        while (true) {
            if (accept("+")) l = bin("+", std::move(l), mul());
            else if (accept("-")) l = bin("-", std::move(l), mul());
            else return l;
        }
    }
    ExprPtr mul() {
        auto l = unary();
        while (true) {
            if (accept("*")) l = bin("*", std::move(l), unary());
            else if (accept("/")) l = bin("/", std::move(l), unary());
            else if (accept("%")) l = bin("%", std::move(l), unary());
            else return l;
        }
    }
    ExprPtr unary() {
        if (accept("-")) {
            auto e = mk(Expr::Neg);
            e->kids.push_back(unary());
            return e;
        }
        if (accept("!")) {
            auto e = mk(Expr::Not);
            e->kids.push_back(unary());
            return e;
        }
        if (accept("+")) return unary();
        return postfix();
    }
    ExprPtr postfix() {
        auto e = primary();
        while (accept(".")) {
            auto const& t = next();
            if (t.type != Token::TId) throw RecipeError("expected a name after '.' in: " + m_src);
            auto m = mk(Expr::Member);
            m->str = t.text;
            m->kids.push_back(std::move(e));
            e = std::move(m);
        }
        return e;
    }
    ExprPtr primary() {
        auto const& t = next();
        if (t.type == Token::TNum) {
            auto e = mk(Expr::Num);
            e->num = t.num;
            return e;
        }
        if (t.type == Token::TStr) {
            auto e = mk(Expr::Str);
            e->str = t.text;
            return e;
        }
        if (t.type == Token::TId) {
            std::string name = t.text;
            if (accept("(")) {
                auto e = mk(Expr::Call);
                e->str = name;
                if (!accept(")")) {
                    while (true) {
                        e->kids.push_back(ternary());
                        if (accept(")")) break;
                        expect(",");
                    }
                }
                auto f = findFunc(name);
                if (!f) throw RecipeError("unknown function '" + name + "' in: " + m_src);
                int argc = static_cast<int>(e->kids.size());
                if (argc < f->minArgs || argc > f->maxArgs) {
                    std::string range = std::to_string(f->minArgs);
                    if (f->minArgs != f->maxArgs) range += "-" + std::to_string(f->maxArgs);
                    throw RecipeError(name + "() takes " + range + " argument(s) in: " + m_src);
                }
                return e;
            }
            if (name == "pi" || name == "true" || name == "false") {
                auto e = mk(Expr::Num);
                e->num = name == "pi" ? PI : (name == "true" ? 1.0 : 0.0);
                return e;
            }
            auto e = mk(Expr::Var);
            e->str = name;
            return e;
        }
        if (t.type == Token::TOp && t.text == "(") {
            auto e = ternary();
            expect(")");
            return e;
        }
        if (t.type == Token::TEnd) throw RecipeError("unexpected end of expression in: " + m_src);
        throw RecipeError("unexpected '" + t.text + "' in: " + m_src);
    }
};

static ExprPtr parseExpr(matjson::Value const& v) {
    if (v.isBool()) {
        auto e = mk(Expr::Num);
        e->num = v.asBool().unwrapOr(false) ? 1.0 : 0.0;
        return e;
    }
    if (v.isNumber()) {
        auto e = mk(Expr::Num);
        e->num = v.asDouble().unwrapOr(0.0);
        return e;
    }
    if (v.isString()) {
        std::string src = v.asString().unwrapOr("");
        return Parser(src).parse();
    }
    throw RecipeError("expected an expression string or number");
}

// ---------------------------------------------------------------------------
// Compiled actions
// ---------------------------------------------------------------------------
struct Action {
    enum Kind { Set, Repeat, ForEach, If, Add, Copy, Edit, Delete } kind;
    std::string var;  // set/repeat/for_each var, add/copy result var
    std::string of;   // copy/edit/delete target
    ExprPtr expr;     // set value / repeat count / if cond
    std::vector<std::pair<std::string, ExprPtr>> props; // resolved key -> expr
    std::vector<std::string> unset;
    std::vector<Action> body, elseBody;
};

struct CompiledRecipe {
    std::vector<Action> run;
};

static std::string typeName(matjson::Value const& v) {
    if (v.isNull()) return "null";
    if (v.isArray()) return "list";
    if (v.isObject()) return "object";
    return "value";
}

static void checkVar(matjson::Value const& v, std::string const& where) {
    if (!v.isString()) throw RecipeError(where + ": '" + typeName(v) + "' is not a valid variable name");
    std::string name = v.asString().unwrapOr("");
    bool ok = !name.empty() && isIdentStart(name[0]);
    for (char c : name) ok = ok && isIdentChar(c);
    if (!ok) throw RecipeError(where + ": '" + name + "' is not a valid variable name");
    if (isReserved(name)) throw RecipeError(where + ": '" + name + "' is a reserved name");
}

static std::string getStr(matjson::Value const& obj, char const* key, std::string def) {
    auto const& v = obj[key];
    if (v.isString()) return v.asString().unwrapOr(def);
    return def;
}

static std::vector<Action> compileActions(matjson::Value const& list, std::string const& where, int depth, int& counter);

static void compileProps(matjson::Value const& props, Action& a, std::string const& where) {
    if (props.isNull()) return;
    if (!props.isObject()) throw RecipeError(where + ": props must be an object");
    if (props.size() > 64) throw RecipeError(where + ": too many props");
    for (auto const& v : props) {
        std::string key = resolveKey(v.getKey().value_or(""));
        a.props.emplace_back(key, parseExpr(v));
    }
}

static std::vector<Action> compileActions(matjson::Value const& list, std::string const& where, int depth, int& counter) {
    if (list.isNull()) return {};
    if (!list.isArray()) throw RecipeError(where + ": must be a list of actions");
    if (depth > 16) throw RecipeError(where + ": actions are nested too deeply");
    std::vector<Action> out;
    size_t idx = 0;
    for (auto const& a : list) {
        if (++counter > 500) throw RecipeError("recipe has too many actions (max 500)");
        std::string w = where + "[" + std::to_string(idx++) + "]";
        if (!a.isObject() || !a.contains("do")) throw RecipeError(w + ": each action needs a \"do\" field");
        std::string op = getStr(a, "do", "");
        Action act{};
        if (op == "set") {
            act.kind = Action::Set;
            checkVar(a["var"], w);
            act.var = getStr(a, "var", "");
            if (!a.contains("value")) throw RecipeError(w + ": set needs \"value\"");
            act.expr = parseExpr(a["value"]);
        }
        else if (op == "repeat") {
            act.kind = Action::Repeat;
            if (!a.contains("count")) throw RecipeError(w + ": repeat needs \"count\"");
            act.expr = parseExpr(a["count"]);
            if (a.contains("var")) checkVar(a["var"], w);
            act.var = getStr(a, "var", "i");
            act.body = compileActions(a["body"], w + ".body", depth + 1, counter);
        }
        else if (op == "for_each") {
            act.kind = Action::ForEach;
            if (a.contains("var")) checkVar(a["var"], w);
            act.var = getStr(a, "var", "o");
            act.body = compileActions(a["body"], w + ".body", depth + 1, counter);
        }
        else if (op == "if") {
            act.kind = Action::If;
            if (!a.contains("cond")) throw RecipeError(w + ": if needs \"cond\"");
            act.expr = parseExpr(a["cond"]);
            act.body = compileActions(a["then"], w + ".then", depth + 1, counter);
            act.elseBody = compileActions(a["else"], w + ".else", depth + 1, counter);
        }
        else if (op == "add" || op == "copy" || op == "edit") {
            act.kind = op == "add" ? Action::Add : (op == "copy" ? Action::Copy : Action::Edit);
            if (op != "add") {
                checkVar(a["of"], w);
                act.of = getStr(a, "of", "");
            }
            compileProps(a["props"], act, w);
            if (op == "add") {
                bool hasId = false;
                for (auto const& [k, e] : act.props) hasId = hasId || k == "1";
                if (!hasId) throw RecipeError(w + ": add needs an \"id\" prop (the object ID)");
            }
            if (op != "edit" && a.contains("var")) {
                checkVar(a["var"], w);
                act.var = getStr(a, "var", "");
            }
            if (op == "edit" && a.contains("unset")) {
                auto const& unset = a["unset"];
                if (!unset.isArray()) throw RecipeError(w + ": unset must be a list");
                for (auto const& k : unset) {
                    std::string ks;
                    if (k.isString()) ks = k.asString().unwrapOr("");
                    else if (k.isNumber()) ks = formatNumber(k.asDouble().unwrapOr(0));
                    act.unset.push_back(resolveKey(ks));
                }
            }
        }
        else if (op == "delete") {
            act.kind = Action::Delete;
            checkVar(a["of"], w);
            act.of = getStr(a, "of", "");
        }
        else {
            throw RecipeError(w + ": unknown action \"" + op + "\" (use set, repeat, for_each, if, add, copy, edit, delete)");
        }
        out.push_back(std::move(act));
    }
    return out;
}

static bool validToolId(std::string const& id) {
    if (id.empty() || id.size() > 40) return false;
    auto okc = [](char c) { return (c >= 'a' && c <= 'z') || isDigit(c); };
    if (!okc(id[0])) return false;
    for (char c : id) {
        if (!(okc(c) || c == '-' || c == '_')) return false;
    }
    return true;
}

bool compileRecipe(matjson::Value const& json, Recipe& out, std::string& error) {
    try {
        if (!json.isObject()) throw RecipeError("recipe must be a JSON object");
        Recipe r;
        r.json = json;
        r.id = getStr(json, "id", "");
        if (!json["id"].isString() || !validToolId(r.id))
            throw RecipeError("id must be 1-40 chars of a-z, 0-9, - or _ (starting with a letter or digit)");
        r.name = getStr(json, "name", "");
        if (!json["name"].isString() || r.name.empty() || r.name.size() > 40) throw RecipeError("name must be 1-40 characters");
        r.label = json.contains("label") ? getStr(json, "label", "") : r.name;
        if (r.label.empty() || r.label.size() > 14) throw RecipeError("label (button text) must be 1-14 characters");
        r.description = getStr(json, "description", "");
        if (r.description.size() > 300) throw RecipeError("description must be at most 300 characters");
        r.selection = json.contains("selection") ? getStr(json, "selection", "") : "optional";
        if (r.selection != "required" && r.selection != "optional" && r.selection != "none")
            throw RecipeError("selection must be required, optional or none");
        if (json.contains("icon") && !json["icon"].isNull()) {
            auto const& icon = json["icon"];
            if (!icon.isNumber() || icon.asDouble().unwrapOr(0) <= 0) throw RecipeError("icon must be a positive object id");
            r.icon = static_cast<int>(icon.asInt().unwrapOr(0));
        }
        r.color = json.contains("color") ? getStr(json, "color", "") : "cyan";
        static constexpr char const* COLORS[] = {"green", "cyan", "pink", "orange", "gray", "blue", "magenta", "salmon"};
        if (std::find_if(std::begin(COLORS), std::end(COLORS), [&](char const* c) { return r.color == c; }) == std::end(COLORS))
            throw RecipeError("color must be one of green, cyan, pink, orange, gray, blue, magenta, salmon");
        if (json.contains("placement") && !json["placement"].isNull()) {
            auto const& pl = json["placement"];
            static constexpr char const* PLACEMENT_ERR = "placement must be a list of distinct places: edit_tab, side_menu";
            if (!pl.isArray()) throw RecipeError(PLACEMENT_ERR);
            r.placement.clear();
            for (auto const& p : pl) {
                if (!p.isString()) throw RecipeError(PLACEMENT_ERR);
                auto s = p.asString().unwrap();
                if ((s != "edit_tab" && s != "side_menu") || r.placedIn(s)) throw RecipeError(PLACEMENT_ERR);
                r.placement.push_back(std::move(s));
            }
        }
        if (json.contains("popup_scale") && !json["popup_scale"].isNull()) {
            auto const& ps = json["popup_scale"];
            double v = ps.isNumber() ? ps.asDouble().unwrapOr(0) : 0;
            if (!ps.isNumber() || v < 0.4 || v > 1.5) throw RecipeError("popup_scale must be a number from 0.4 to 1.5");
            r.popupScale = static_cast<float>(v);
        }

        bool hasScript = json.contains("script");
        if (hasScript) {
            auto const& sc = json["script"];
            if (!sc.isString() || sc.asString().unwrap().empty() || sc.asString().unwrap().size() > MAX_SCRIPT)
                throw RecipeError("script must be Lua source text (1-" + std::to_string(MAX_SCRIPT) + " characters)");
            if (json.contains("run")) throw RecipeError("a tool has either a script or run actions, not both");
            r.script = sc.asString().unwrap();
        }
        auto const& params = json["params"];
        if (!params.isNull()) {
            if (!params.isArray() || params.size() > 10) throw RecipeError("params must be a list of at most 10 params");
            std::set<std::string> seen;
            for (auto const& p : params) {
                if (!p.isObject()) throw RecipeError("each param must be an object");
                checkVar(p["id"], "param");
                ParamInfo info;
                info.id = getStr(p, "id", "");
                if (!seen.insert(info.id).second) throw RecipeError("duplicate param '" + info.id + "'");
                info.type = p.contains("type") ? getStr(p, "type", "") : "number";
                if (info.type != "number" && info.type != "int" && info.type != "bool" && info.type != "text" && info.type != "group")
                    throw RecipeError("param '" + info.id + "': type must be one of number, int, bool, text, group");
                info.label = p.contains("label") ? getStr(p, "label", "") : info.id;
                if (info.label.empty() || info.label.size() > 24) throw RecipeError("param '" + info.id + "': label must be 1-24 characters");
                if (p.contains("default")) info.defaultValue = p["default"];
                else info.defaultValue = info.type == "text" ? matjson::Value("") : matjson::Value(0.0);
                auto const& d = info.defaultValue;
                if (info.type == "text" && !d.isString()) throw RecipeError("param '" + info.id + "': default must be text");
                if (info.type == "bool") {
                    if (!d.isBool() && !d.isNumber()) throw RecipeError("param '" + info.id + "': default must be true/false");
                    info.defaultValue = matjson::Value(d.isBool() ? d.asBool().unwrapOr(false) : d.asDouble().unwrapOr(0) != 0);
                }
                bool numeric = info.type == "number" || info.type == "int" || info.type == "group";
                if (numeric && !d.isNumber())
                    throw RecipeError("param '" + info.id + "': default must be a number");
                for (char const* bound : {"min", "max"}) {
                    if (!p.contains(bound)) continue;
                    auto const& b = p[bound];
                    if (!numeric || !b.isNumber())
                        throw RecipeError("param '" + info.id + "': " + bound + " must be a number (only for number/int/group params)");
                    if (bound[1] == 'i') { info.hasMin = true; info.min = b.asDouble().unwrapOr(0); }
                    else { info.hasMax = true; info.max = b.asDouble().unwrapOr(0); }
                }
                if (p.contains("count")) {
                    auto const& c = p["count"];
                    double cv = c.isNumber() ? c.asDouble().unwrapOr(0) : 0;
                    if (info.type != "group" || !c.isNumber() || std::floor(cv) != cv || cv < 1 || cv > 10)
                        throw RecipeError("param '" + info.id + "': count must be 1-10 (only for group params)");
                    info.count = static_cast<int>(cv);
                }
                if (p.contains("button")) {
                    auto const& b = p["button"];
                    if (!hasScript) throw RecipeError("param '" + info.id + "': buttons are only for script tools");
                    auto label = b.isObject() && b["label"].isString() ? b["label"].asString().unwrap() : std::string();
                    auto call = b.isObject() && b["call"].isString() ? b["call"].asString().unwrap() : std::string();
                    bool callOk = !call.empty() && !std::isdigit(static_cast<unsigned char>(call[0])) &&
                        std::all_of(call.begin(), call.end(), [](char ch) { return std::isalnum(static_cast<unsigned char>(ch)) || ch == '_'; });
                    if (label.empty() || label.size() > 14 || !callOk)
                        throw RecipeError("param '" + info.id + "': button needs a label (1-14 characters) and call (a function name)");
                    info.buttonLabel = label;
                    info.buttonCall = call;
                }
                if (p.contains("slider")) {
                    auto const& s = p["slider"];
                    if (!s.isBool()) throw RecipeError("param '" + info.id + "': slider must be true/false");
                    info.slider = s.asBool().unwrapOr(false);
                    if (info.slider && ((info.type != "number" && info.type != "int") || !info.hasMin || !info.hasMax || info.max <= info.min))
                        throw RecipeError("param '" + info.id + "': slider needs a number/int param with min < max");
                }
                if (p.contains("auto_free")) {
                    auto const& a = p["auto_free"];
                    if (!a.isBool()) throw RecipeError("param '" + info.id + "': auto_free must be true/false");
                    info.autoFree = a.asBool().unwrapOr(false);
                    if (info.autoFree && info.type != "group")
                        throw RecipeError("param '" + info.id + "': auto_free is only for group params");
                }
                if (p.contains("picker")) {
                    auto const& pk = p["picker"];
                    if (!pk.isString() || pk.asString().unwrap() != "font" || info.type != "text")
                        throw RecipeError("param '" + info.id + "': picker must be \"font\" (only for text params)");
                    info.picker = "font";
                }
                r.params.push_back(std::move(info));
            }
        }
        if (!hasScript) {
            auto const& run = json["run"];
            if (!run.isArray() || run.size() == 0) throw RecipeError("run must be a non-empty list of actions (or give a script)");
            int counter = 0;
            auto compiled = std::make_shared<CompiledRecipe>();
            compiled->run = compileActions(run, "run", 0, counter);
            r.compiled = std::move(compiled);
        }
        out = std::move(r);
        return true;
    }
    catch (std::exception const& e) {
        error = e.what();
        return false;
    }
}

// ---------------------------------------------------------------------------
// Runtime
// ---------------------------------------------------------------------------
struct Obj {
    int uid = 0;
    Props props;
    bool isNew = false, deleted = false, dirty = false;
};

using Value = std::variant<double, std::string, Obj*>;

static double toNum(Value const& v) {
    if (auto d = std::get_if<double>(&v)) return *d;
    if (auto s = std::get_if<std::string>(&v)) {
        if (s->empty()) return 0.0;
        double out;
        if (parseNumber(*s, out)) return out;
        throw RecipeError("'" + *s + "' is not a number");
    }
    throw RecipeError("an object can't be used as a number (use o.x, o.id, ...)");
}

static std::string toStr(Value const& v) {
    if (auto s = std::get_if<std::string>(&v)) return *s;
    if (auto d = std::get_if<double>(&v)) return formatNumber(*d);
    throw RecipeError("an object can't be used as text");
}

static bool truthy(Value const& v) {
    if (auto d = std::get_if<double>(&v)) return *d != 0.0;
    if (auto s = std::get_if<std::string>(&v)) return !s->empty();
    return true;
}

static std::vector<long long> parseGroups(std::string const& s) {
    std::vector<long long> out;
    size_t start = 0;
    for (size_t i = 0; i <= s.size(); ++i) {
        if (i == s.size() || s[i] == '.') {
            auto part = trimView(std::string_view(s).substr(start, i - start));
            if (allDigits(part) && part.size() <= 9) out.push_back(std::stoll(std::string(part)));
            start = i + 1;
        }
    }
    return out;
}

static Value getMember(Obj const& o, std::string const& name) {
    if (name == "uid") return static_cast<double>(o.uid);
    if (auto a = findAlias(name)) {
        auto raw = o.props.get(a->key);
        if (a->type == 's') return raw ? *raw : std::string();
        if (!raw || raw->empty()) return a->def;
        double d;
        if (parseNumber(*raw, d)) return d;
        return *raw;
    }
    if (name.size() > 1 && (name[0] == 'k' || name[0] == 'n') && allDigits(std::string_view(name).substr(1))) {
        std::string key = stripLeadingZeros(std::string_view(name).substr(1));
        auto raw = o.props.get(key);
        if (name[0] == 'k') return raw ? *raw : std::string();
        if (!raw || raw->empty()) return 0.0;
        return toNum(*raw);
    }
    throw RecipeError("unknown object property '" + name + "' (use an alias like x, y, rot, groups, or k<key>/n<key>)");
}

class Runner {
public:
    Runner(Recipe const& recipe, std::map<std::string, Value> params, std::vector<SelectedObject> const& sel,
           std::map<std::string, double> const& view, Limits const& limits, uint64_t seed)
        : m_recipe(recipe), m_vars(std::move(params)), m_limits(limits), m_rng(seed) {
        for (auto const& s : sel) {
            auto o = std::make_unique<Obj>();
            o->uid = s.uid;
            o->props = s.props;
            m_selected.push_back(std::move(o));
        }
        for (auto f : SEL_FIELDS) m_sel[f] = 0.0;
        if (!m_selected.empty()) {
            double minX = 0, maxX = 0, minY = 0, maxY = 0;
            bool first = true;
            for (auto const& o : m_selected) {
                auto xv = getMember(*o, "x");
                auto yv = getMember(*o, "y");
                double x = std::holds_alternative<double>(xv) ? std::get<double>(xv) : 0.0;
                double y = std::holds_alternative<double>(yv) ? std::get<double>(yv) : 0.0;
                if (first) { minX = maxX = x; minY = maxY = y; first = false; }
                minX = std::min(minX, x); maxX = std::max(maxX, x);
                minY = std::min(minY, y); maxY = std::max(maxY, y);
            }
            m_sel["count"] = static_cast<double>(m_selected.size());
            m_sel["min_x"] = minX; m_sel["max_x"] = maxX;
            m_sel["min_y"] = minY; m_sel["max_y"] = maxY;
            m_sel["cx"] = (minX + maxX) / 2; m_sel["cy"] = (minY + maxY) / 2;
            m_sel["w"] = maxX - minX; m_sel["h"] = maxY - minY;
        }
        for (auto f : VIEW_FIELDS) {
            auto it = view.find(f);
            m_view[f] = it == view.end() ? 0.0 : it->second;
        }
    }

    void run() { runActions(m_recipe.compiled->run); }

    RunResult result() const {
        RunResult r;
        for (auto const& o : m_selected) {
            if (o->deleted) r.remove.push_back(o->uid);
            else if (o->dirty) {
                r.replace.emplace_back(o->uid, serializeObject(o->props));
                r.select.push_back(o->uid);
            }
        }
        for (auto const& o : m_new) {
            if (o->deleted) continue;
            r.add.emplace_back(o->uid, serializeObject(o->props));
            r.select.push_back(o->uid);
        }
        return r;
    }

private:
    Recipe const& m_recipe;
    std::map<std::string, Value> m_vars;
    Limits m_limits;
    std::mt19937_64 m_rng;
    std::vector<std::unique_ptr<Obj>> m_selected;
    std::vector<std::unique_ptr<Obj>> m_new;
    long long m_liveNew = 0;
    int m_nextRef = -1;
    long long m_ops = 0;
    std::map<std::string, double> m_sel, m_view;

    void tick() {
        if (++m_ops > m_limits.maxOps)
            throw RecipeError("tool ran too long (more than " + std::to_string(m_limits.maxOps) + " steps)");
    }

    static bool equal(Value const& a, Value const& b) {
        auto ao = std::get_if<Obj*>(&a);
        auto bo = std::get_if<Obj*>(&b);
        if (ao || bo) return ao && bo && *ao == *bo;
        auto ad = std::get_if<double>(&a);
        auto bd = std::get_if<double>(&b);
        if (ad && bd) return *ad == *bd;
        auto as = std::get_if<std::string>(&a);
        auto bs = std::get_if<std::string>(&b);
        if (as && bs) return *as == *bs;
        std::string const& s = as ? *as : *bs;
        double n = ad ? *ad : *bd;
        if (s.empty()) return n == 0.0;
        double sv;
        if (parseNumber(s, sv)) return sv == n;
        return false;
    }

    Value ev(Expr const& e) {
        tick();
        switch (e.kind) {
            case Expr::Num: return e.num;
            case Expr::Str: return e.str;
            case Expr::Var: {
                auto it = m_vars.find(e.str);
                if (it != m_vars.end()) return it->second;
                if (e.str == "sel" || e.str == "view") throw RecipeError("'" + e.str + "' needs a field, like " + e.str + ".cx");
                throw RecipeError("unknown variable '" + e.str + "'");
            }
            case Expr::Member: {
                auto const& base = *e.kids[0];
                if (base.kind == Expr::Var && base.str == "sel" && !m_vars.contains("sel")) {
                    auto it = m_sel.find(e.str);
                    if (it == m_sel.end())
                        throw RecipeError("sel has no field '" + e.str + "' (use " + joinFields(std::begin(SEL_FIELDS), std::end(SEL_FIELDS)) + ")");
                    return it->second;
                }
                if (base.kind == Expr::Var && base.str == "view" && !m_vars.contains("view")) {
                    auto it = m_view.find(e.str);
                    if (it == m_view.end())
                        throw RecipeError("view has no field '" + e.str + "' (use " + joinFields(std::begin(VIEW_FIELDS), std::end(VIEW_FIELDS)) + ")");
                    return it->second;
                }
                auto v = ev(base);
                auto o = std::get_if<Obj*>(&v);
                if (!o) throw RecipeError("'." + e.str + "' used on something that isn't an object");
                return getMember(**o, e.str);
            }
            case Expr::Neg: return -toNum(ev(*e.kids[0]));
            case Expr::Not: return truthy(ev(*e.kids[0])) ? 0.0 : 1.0;
            case Expr::And: return (truthy(ev(*e.kids[0])) && truthy(ev(*e.kids[1]))) ? 1.0 : 0.0;
            case Expr::Or: return (truthy(ev(*e.kids[0])) || truthy(ev(*e.kids[1]))) ? 1.0 : 0.0;
            case Expr::Cond: return truthy(ev(*e.kids[0])) ? ev(*e.kids[1]) : ev(*e.kids[2]);
            case Expr::Bin: {
                auto a = ev(*e.kids[0]);
                auto b = ev(*e.kids[1]);
                return binop(e.str, a, b);
            }
            case Expr::Call: {
                std::vector<Value> args;
                args.reserve(e.kids.size());
                for (auto const& k : e.kids) args.push_back(ev(*k));
                return call(e.str, args);
            }
        }
        throw RecipeError("bad expression");
    }

    Value binop(std::string const& op, Value const& a, Value const& b) {
        // Operands are converted left to right (like the Python engine) so errors match.
        if (op == "+") {
            if (std::holds_alternative<std::string>(a) || std::holds_alternative<std::string>(b)) {
                std::string l = toStr(a);
                std::string r = toStr(b);
                return l + r;
            }
            double x = toNum(a);
            double y = toNum(b);
            return x + y;
        }
        if (op == "-") { double x = toNum(a); double y = toNum(b); return x - y; }
        if (op == "*") { double x = toNum(a); double y = toNum(b); return x * y; }
        if (op == "/") {
            double d = toNum(b);
            if (d == 0) throw RecipeError("division by zero");
            return toNum(a) / d;
        }
        if (op == "%") {
            double d = toNum(b);
            if (d == 0) throw RecipeError("modulo by zero");
            return std::fmod(toNum(a), d);
        }
        if (op == "==" || op == "!=") {
            bool eq = equal(a, b);
            return (op == "==" ? eq : !eq) ? 1.0 : 0.0;
        }
        double x = toNum(a), y = toNum(b);
        bool r = op == "<" ? x < y : op == "<=" ? x <= y : op == ">" ? x > y : x >= y;
        return r ? 1.0 : 0.0;
    }

    Value call(std::string const& name, std::vector<Value> const& args) {
        auto N = [&](size_t i) { return toNum(args[i]); };
        if (name == "abs") return std::fabs(N(0));
        if (name == "floor") return std::floor(N(0));
        if (name == "ceil") return std::ceil(N(0));
        if (name == "round") return std::floor(N(0) + 0.5);
        if (name == "sqrt") {
            double x = N(0);
            if (x < 0) throw RecipeError("sqrt of a negative number");
            return std::sqrt(x);
        }
        if (name == "pow") {
            double a = N(0);
            double b = N(1);
            double r = std::pow(a, b);
            // Python's math.pow raises for domain errors and overflow with finite inputs.
            if ((std::isnan(r) && !std::isnan(a) && !std::isnan(b)) ||
                (std::isinf(r) && std::isfinite(a) && std::isfinite(b)))
                throw RecipeError("pow() result is not a real number");
            return r;
        }
        if (name == "sin") return std::sin(N(0));
        if (name == "cos") return std::cos(N(0));
        if (name == "tan") return std::tan(N(0));
        if (name == "atan2") { double y = N(0); double x = N(1); return std::atan2(y, x); }
        if (name == "hypot") { double a = N(0); double b = N(1); return std::hypot(a, b); }
        if (name == "sign") {
            double x = N(0);
            return x > 0 ? 1.0 : (x < 0 ? -1.0 : 0.0);
        }
        if (name == "min" || name == "max") {
            double r = N(0);
            for (size_t i = 1; i < args.size(); ++i) r = name == "min" ? std::min(r, N(i)) : std::max(r, N(i));
            return r;
        }
        if (name == "clamp") {
            double x = N(0);
            double lo = N(1);
            double hi = N(2);
            return std::min(std::max(x, lo), hi);
        }
        if (name == "lerp") {
            double a = N(0), b = N(1), t = N(2);
            return a + (b - a) * t;
        }
        if (name == "rad") return N(0) * PI / 180.0;
        if (name == "deg") return N(0) * 180.0 / PI;
        if (name == "rand") return std::uniform_real_distribution<double>(0.0, 1.0)(m_rng);
        if (name == "randint") {
            double a = N(0);
            double b = N(1);
            auto safe = [](double v) { return std::isfinite(v) && std::fabs(v) <= 1e15; };
            if (!safe(a) || !safe(b)) throw RecipeError("randint() needs numbers between -1e15 and 1e15");
            long long lo = static_cast<long long>(std::trunc(a));
            long long hi = static_cast<long long>(std::trunc(b));
            if (hi < lo) std::swap(lo, hi);
            return static_cast<double>(std::uniform_int_distribution<long long>(lo, hi)(m_rng));
        }
        if (name == "int") return std::trunc(N(0));
        if (name == "num") return N(0);
        if (name == "str") return toStr(args[0]);
        if (name == "len") return static_cast<double>(toStr(args[0]).size());
        if (name == "snap") {
            double g = N(1);
            if (g == 0) throw RecipeError("snap() grid size can't be 0");
            return std::floor(N(0) / g + 0.5) * g;
        }
        if (name == "ingroup" || name == "addgroup" || name == "removegroup") {
            auto gs = parseGroups(toStr(args[0]));
            double gn = N(1);
            if (!std::isfinite(gn) || std::fabs(gn) > 1e9) throw RecipeError("group ID out of range");
            long long g = static_cast<long long>(std::trunc(gn));
            if (name == "ingroup") return std::find(gs.begin(), gs.end(), g) != gs.end() ? 1.0 : 0.0;
            if (name == "addgroup") {
                if (g <= 0) throw RecipeError("group IDs must be positive");
                if (std::find(gs.begin(), gs.end(), g) == gs.end()) gs.push_back(g);
            }
            else {
                std::erase(gs, g);
            }
            std::string out;
            for (auto x : gs) {
                if (!out.empty()) out += '.';
                out += std::to_string(x);
            }
            return out;
        }
        throw RecipeError("unknown function " + name);
    }

    Obj* resolveObj(std::string const& name, char const* where) {
        auto it = m_vars.find(name);
        Obj* const* o = it == m_vars.end() ? nullptr : std::get_if<Obj*>(&it->second);
        if (!o) throw RecipeError(std::string(where) + ": '" + name + "' is not an object (use a for_each variable or an add/copy var)");
        if ((*o)->deleted) throw RecipeError(std::string(where) + ": '" + name + "' was already deleted");
        return *o;
    }

    std::vector<std::pair<std::string, std::string>> evalProps(Action const& a) {
        std::vector<std::pair<std::string, std::string>> out;
        for (auto const& [key, expr] : a.props) {
            auto v = ev(*expr);
            if (std::holds_alternative<Obj*>(v)) throw RecipeError("prop '" + key + "' can't be set to an object");
            out.emplace_back(key, toStr(v));
        }
        return out;
    }

    static void applyProps(Obj& o, std::vector<std::pair<std::string, std::string>> const& pairs) {
        for (auto const& [k, v] : pairs) {
            if (v.empty()) o.props.erase(k);
            else o.props.set(k, v);
        }
    }

    Obj* newObj(Props props) {
        if (m_liveNew >= m_limits.maxNew)
            throw RecipeError("tool tried to create more than " + std::to_string(m_limits.maxNew) + " objects");
        auto o = std::make_unique<Obj>();
        o->uid = m_nextRef--;
        o->props = std::move(props);
        o->isNew = true;
        Obj* raw = o.get();
        m_new.push_back(std::move(o));
        ++m_liveNew;
        return raw;
    }

    void runActions(std::vector<Action> const& actions) {
        for (auto const& a : actions) {
            tick();
            switch (a.kind) {
                case Action::Set: {
                    m_vars[a.var] = ev(*a.expr);
                    break;
                }
                case Action::Repeat: {
                    double raw = toNum(ev(*a.expr));
                    if (!std::isfinite(raw)) throw RecipeError("repeat count must be a finite number");
                    double nd = std::trunc(raw);
                    if (nd > static_cast<double>(m_limits.maxRepeat))
                        throw RecipeError("repeat count " + formatNumber(nd) + " is too large (max " + std::to_string(m_limits.maxRepeat) + ")");
                    long long n = static_cast<long long>(nd);
                    for (long long i = 0; i < n; ++i) {
                        m_vars[a.var] = static_cast<double>(i);
                        runActions(a.body);
                    }
                    break;
                }
                case Action::ForEach: {
                    std::vector<Obj*> snapshot;
                    for (auto const& o : m_selected) snapshot.push_back(o.get());
                    for (auto o : snapshot) {
                        if (o->deleted) continue;
                        m_vars[a.var] = o;
                        runActions(a.body);
                    }
                    break;
                }
                case Action::If: {
                    if (truthy(ev(*a.expr))) runActions(a.body);
                    else runActions(a.elseBody);
                    break;
                }
                case Action::Add: {
                    auto pairs = evalProps(a);
                    auto o = newObj({});
                    applyProps(*o, pairs);
                    if (!o->props.has("1")) throw RecipeError("add: object id evaluated to ''");
                    if (!a.var.empty()) m_vars[a.var] = o;
                    break;
                }
                case Action::Copy: {
                    auto src = resolveObj(a.of, "copy");
                    auto pairs = evalProps(a);
                    auto o = newObj(src->props);
                    applyProps(*o, pairs);
                    if (!a.var.empty()) m_vars[a.var] = o;
                    break;
                }
                case Action::Edit: {
                    auto o = resolveObj(a.of, "edit");
                    auto pairs = evalProps(a);
                    applyProps(*o, pairs);
                    for (auto const& k : a.unset) o->props.erase(k);
                    o->dirty = true;
                    break;
                }
                case Action::Delete: {
                    auto o = resolveObj(a.of, "delete");
                    o->deleted = true;
                    if (o->isNew) --m_liveNew;
                    break;
                }
            }
        }
    }
};

static std::map<std::string, Value> coerceParams(Recipe const& recipe, matjson::Value const& given) {
    std::map<std::string, Value> out;
    for (auto const& p : recipe.params) {
        matjson::Value v = given.isObject() && given.contains(p.id) ? given[p.id] : p.defaultValue;
        if (p.type == "text") {
            if (v.isString()) out[p.id] = v.asString().unwrapOr("");
            else if (v.isNumber()) out[p.id] = formatNumber(v.asDouble().unwrapOr(0));
            else if (v.isBool()) out[p.id] = std::string(v.asBool().unwrapOr(false) ? "1" : "0");
            else out[p.id] = std::string();
            continue;
        }
        if (p.type == "bool") {
            bool b = false;
            if (v.isString()) {
                std::string s = v.asString().unwrapOr("");
                auto t = trimView(s);
                std::string lower;
                for (char c : t) lower += static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
                b = lower == "1" || lower == "true" || lower == "yes" || lower == "on";
            }
            else if (v.isBool()) b = v.asBool().unwrapOr(false);
            else if (v.isNumber()) b = v.asDouble().unwrapOr(0) != 0;
            out[p.id] = b ? 1.0 : 0.0;
            continue;
        }
        double x;
        auto fallback = [&] { return p.defaultValue.isNumber() ? p.defaultValue.asDouble().unwrapOr(0) : 0.0; };
        if (v.isString()) {
            std::string s = v.asString().unwrapOr("");
            if (s.empty()) x = 0.0;
            else if (!parseNumber(s, x)) x = fallback();
        }
        else if (v.isNumber()) x = v.asDouble().unwrapOr(0);
        else if (v.isBool()) x = v.asBool().unwrapOr(false) ? 1.0 : 0.0;
        else x = fallback();
        if (!std::isfinite(x)) x = fallback();
        if (p.type == "int" || p.type == "group") x = std::trunc(x);
        if (p.hasMin) x = std::max(x, p.min);
        if (p.hasMax) x = std::min(x, p.max);
        out[p.id] = x;
    }
    return out;
}

matjson::Value scriptParams(Recipe const& recipe, matjson::Value const& given) {
    auto coerced = coerceParams(recipe, given);
    auto out = matjson::Value::object();
    for (auto const& p : recipe.params) {
        auto it = coerced.find(p.id);
        if (it == coerced.end()) continue;
        if (auto d = std::get_if<double>(&it->second)) {
            if (p.type == "bool") out[p.id] = *d != 0;
            else out[p.id] = *d;
        }
        else if (auto str = std::get_if<std::string>(&it->second)) {
            out[p.id] = *str;
        }
    }
    return out;
}

bool runRecipe(
    Recipe const& recipe, matjson::Value const& params, std::vector<SelectedObject> const& selection,
    std::map<std::string, double> const& view, Limits const& limits, uint64_t seed, RunResult& out, std::string& error
) {
    try {
        if (!recipe.compiled) throw RecipeError("tool isn't compiled");
        if (recipe.selection == "required" && selection.empty()) throw RecipeError("select some objects first");
        Runner runner(recipe, coerceParams(recipe, params), selection, view, limits, seed);
        runner.run();
        out = runner.result();
        return true;
    }
    catch (std::exception const& e) {
        error = e.what();
        return false;
    }
}

} // namespace cgd
