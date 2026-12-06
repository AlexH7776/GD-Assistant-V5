#include "ScriptCore.hpp"

#include "../recipe/RecipeEngine.hpp"

// Lua is compiled as C++ (LuaBuild.cpp), so no extern "C" here.
#include "../../lua/lauxlib.h"
#include "../../lua/lua.h"
#include "../../lua/lualib.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <exception>
#include <limits>
#include <set>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

namespace cgd::script {

namespace {

// Friendly names for common keys (same meanings as the recipe language).
struct Field {
    char const* name;
    char const* key;
    char type;   // n = number, b = bool, s = string, g = groups
    bool read;   // filled in when reading objects ("rot" is an input-only alias)
};

constexpr Field FIELDS[] = {
    {"flip_x", "4", 'b', true}, {"flip_y", "5", 'b', true},
    {"rotation", "6", 'n', true}, {"rot", "6", 'n', false},
    {"red", "7", 'n', true}, {"green", "8", 'n', true}, {"blue", "9", 'n', true},
    {"duration", "10", 'n', true}, {"touch_triggered", "11", 'b', true},
    {"editor_layer", "20", 'n', true}, {"color1", "21", 'n', true}, {"color2", "22", 'n', true},
    {"target_color", "23", 'n', true}, {"z_layer", "24", 'n', true}, {"z_order", "25", 'n', true},
    {"move_x", "28", 'n', true}, {"move_y", "29", 'n', true}, {"easing", "30", 'n', true},
    {"text", "31", 's', true}, {"scale", "32", 'n', true}, {"opacity", "35", 'n', true},
    {"target_group", "51", 'n', true}, {"groups", "57", 'g', true}, {"editor_layer2", "61", 'n', true},
    {"spawn_triggered", "62", 'b', true}, {"multi_trigger", "87", 'b', true},
    {"scale_x", "128", 'n', true}, {"scale_y", "129", 'n', true},
};

// Keys that hold group IDs (object groups and common trigger targets).
constexpr char const* GROUP_KEYS[] = {"57", "51", "71"};

constexpr int MAX_GROUP = 9999;
constexpr size_t MAX_OUTPUT = 20000;

struct Entry {
    int uid = 0;
    std::string data;
    bool selected = false;
};

struct Ctx {
    Host* host = nullptr;
    Options const* opts = nullptr;
    size_t mem = 0;
    long long steps = 0;

    bool loaded = false;
    std::vector<Entry> base;
    std::unordered_map<int, size_t> baseIndex;
    std::set<int> removed;
    std::map<int, std::string> replaced;
    std::vector<std::pair<int, std::string>> adds; // data "" = removed again
    std::unordered_map<int, size_t> addIndex;
    long long addCount = 0;
    int nextRef = -1;

    std::optional<std::vector<int>> select;
    std::map<int, ColorInfo> colors;
    std::vector<std::string> notes;
    std::string output;
    bool outputTruncated = false;
    std::optional<matjson::Value> rerun;

    int real(int uid) const {
        auto it = opts->aliases.find(uid);
        return it != opts->aliases.end() ? it->second : uid;
    }

    void load() {
        if (loaded) return;
        loaded = true;
        auto objs = host->objects();
        base.reserve(objs.size());
        for (auto& o : objs) {
            baseIndex[o.uid] = base.size();
            base.push_back({o.uid, std::move(o.data), o.selected});
        }
    }

    // Current data of an object (staged changes included), or nullptr.
    std::string const* data(int uid, bool* selected = nullptr) {
        load();
        uid = real(uid);
        if (uid < 0) {
            auto it = addIndex.find(uid);
            if (it == addIndex.end() || adds[it->second].second.empty()) return nullptr;
            if (selected) *selected = false;
            return &adds[it->second].second;
        }
        auto it = baseIndex.find(uid);
        if (it == baseIndex.end() || removed.contains(uid)) return nullptr;
        if (selected) *selected = base[it->second].selected;
        auto rep = replaced.find(uid);
        return rep != replaced.end() ? &rep->second : &base[it->second].data;
    }

    // Calls fn(uid, data, selected) for every current object.
    template <class F>
    void each(F&& fn) {
        load();
        for (auto const& e : base) {
            if (removed.contains(e.uid)) continue;
            auto rep = replaced.find(e.uid);
            if (!fn(e.uid, rep != replaced.end() ? rep->second : e.data, e.selected)) return;
        }
        for (auto const& [ref, d] : adds) {
            if (d.empty()) continue;
            if (!fn(ref, d, false)) return;
        }
    }
};

Ctx* ctxOf(lua_State* L) {
    return *static_cast<Ctx**>(lua_getextraspace(L));
}

void* allocate(void* ud, void* ptr, size_t osize, size_t nsize) {
    auto c = static_cast<Ctx*>(ud);
    size_t old = ptr ? osize : 0;
    if (nsize == 0) {
        c->mem -= old;
        std::free(ptr);
        return nullptr;
    }
    if (c->mem - old + nsize > c->opts->maxMemory) return nullptr; // Lua reports "not enough memory"
    void* p = std::realloc(ptr, nsize);
    if (p) c->mem = c->mem - old + nsize;
    return p;
}

constexpr int HOOK_EVERY = 10000;

void stepHook(lua_State* L, lua_Debug*) {
    auto c = ctxOf(L);
    c->steps += HOOK_EVERY;
    if (c->steps > c->opts->maxInstructions) {
        luaL_error(L, "the script ran too long (stopped after %d million steps; is there an endless loop?)",
                   static_cast<int>(c->opts->maxInstructions / 1000000));
    }
}

// Wraps a Lua C function so C++ exceptions become Lua errors.
template <int (*F)(lua_State*)>
int safe(lua_State* L) {
    std::string err;
    try {
        return F(L);
    }
    catch (std::exception const& e) {
        err = e.what();
    }
    return luaL_error(L, "%s", err.c_str());
}

// ---------------------------------------------------------------------------
// JSON <-> Lua
// ---------------------------------------------------------------------------
void pushJson(lua_State* L, matjson::Value const& v, int depth = 0) {
    if (depth > 30) {
        lua_pushnil(L);
        return;
    }
    if (v.isBool()) lua_pushboolean(L, v.asBool().unwrapOr(false));
    else if (v.isNumber()) {
        double d = v.asDouble().unwrapOr(0);
        if (std::floor(d) == d && std::fabs(d) < 9e15) lua_pushinteger(L, static_cast<lua_Integer>(d));
        else lua_pushnumber(L, d);
    }
    else if (v.isString()) {
        auto s = v.asString().unwrapOr("");
        lua_pushlstring(L, s.data(), s.size());
    }
    else if (v.isArray()) {
        lua_createtable(L, static_cast<int>(v.size()), 0);
        lua_Integer i = 1;
        for (auto const& item : v) {
            pushJson(L, item, depth + 1);
            lua_rawseti(L, -2, i++);
        }
    }
    else if (v.isObject()) {
        lua_createtable(L, 0, static_cast<int>(v.size()));
        for (auto const& [k, item] : v) {
            pushJson(L, item, depth + 1);
            lua_setfield(L, -2, k.c_str());
        }
    }
    else lua_pushnil(L);
}

matjson::Value toJson(lua_State* L, int idx, int depth = 0) {
    idx = lua_absindex(L, idx);
    switch (lua_type(L, idx)) {
        case LUA_TBOOLEAN: return matjson::Value(lua_toboolean(L, idx) != 0);
        case LUA_TNUMBER:
            if (lua_isinteger(L, idx)) return matjson::Value(static_cast<double>(lua_tointeger(L, idx)));
            return matjson::Value(lua_tonumber(L, idx));
        case LUA_TSTRING: {
            size_t len;
            auto s = lua_tolstring(L, idx, &len);
            return matjson::Value(std::string(s, len));
        }
        case LUA_TTABLE: {
            if (depth > 20) return matjson::Value();
            lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, idx));
            // array if it has keys 1..n and nothing else
            size_t count = 0;
            lua_pushnil(L);
            while (lua_next(L, idx)) {
                ++count;
                lua_pop(L, 1);
            }
            if (n > 0 && static_cast<size_t>(n) == count) {
                std::vector<matjson::Value> arr;
                for (lua_Integer i = 1; i <= n; ++i) {
                    lua_rawgeti(L, idx, i);
                    arr.push_back(toJson(L, -1, depth + 1));
                    lua_pop(L, 1);
                }
                return matjson::Value(std::move(arr));
            }
            auto obj = matjson::Value::object();
            lua_pushnil(L);
            while (lua_next(L, idx)) {
                std::string key;
                if (lua_type(L, -2) == LUA_TSTRING) key = lua_tostring(L, -2);
                else if (lua_type(L, -2) == LUA_TNUMBER) {
                    lua_pushvalue(L, -2);
                    key = lua_tostring(L, -1);
                    lua_pop(L, 1);
                }
                if (!key.empty()) obj[key] = toJson(L, -1, depth + 1);
                lua_pop(L, 1);
            }
            return obj;
        }
        default: return matjson::Value();
    }
}

// ---------------------------------------------------------------------------
// Objects <-> Lua tables
// ---------------------------------------------------------------------------
double num(Props const& p, char const* key, double def) {
    auto v = p.get(key);
    double out;
    return v && parseNumber(*v, out) ? out : def;
}

std::vector<int> groupsOf(std::string_view s) {
    std::vector<int> out;
    size_t start = 0;
    while (start < s.size()) {
        size_t end = s.find('.', start);
        if (end == std::string_view::npos) end = s.size();
        double g;
        if (parseNumber(s.substr(start, end - start), g) && g >= 1 && g <= MAX_GROUP) out.push_back(static_cast<int>(g));
        start = end + 1;
    }
    return out;
}

void pushNumber(lua_State* L, double d) {
    if (std::floor(d) == d && std::fabs(d) < 9e15) lua_pushinteger(L, static_cast<lua_Integer>(d));
    else lua_pushnumber(L, d);
}

void pushObject(lua_State* L, int uid, std::string const& data, bool selected) {
    auto props = parseObjectString(data);
    lua_createtable(L, 0, 12);
    lua_pushinteger(L, uid);
    lua_setfield(L, -2, "uid");
    pushNumber(L, num(props, "1", 0));
    lua_setfield(L, -2, "id");
    pushNumber(L, num(props, "2", 0));
    lua_setfield(L, -2, "x");
    pushNumber(L, num(props, "3", 0));
    lua_setfield(L, -2, "y");
    lua_pushboolean(L, selected);
    lua_setfield(L, -2, "selected");
    for (auto const& f : FIELDS) {
        if (!f.read) continue;
        auto v = props.get(f.key);
        if (!v) continue;
        switch (f.type) {
            case 'n': {
                double d;
                if (!parseNumber(*v, d)) continue;
                pushNumber(L, d);
                break;
            }
            case 'b': {
                double d;
                lua_pushboolean(L, parseNumber(*v, d) && d != 0);
                break;
            }
            case 'g': {
                auto gs = groupsOf(*v);
                lua_createtable(L, static_cast<int>(gs.size()), 0);
                for (size_t i = 0; i < gs.size(); ++i) {
                    lua_pushinteger(L, gs[i]);
                    lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
                }
                break;
            }
            default: lua_pushlstring(L, v->data(), v->size());
        }
        lua_setfield(L, -2, f.name);
    }
    lua_createtable(L, 0, static_cast<int>(props.items.size()));
    for (auto const& [k, v] : props.items) {
        lua_pushlstring(L, v.data(), v.size());
        lua_setfield(L, -2, k.c_str());
    }
    lua_setfield(L, -2, "props");
}

std::string valueText(lua_State* L, int idx, char const* what) {
    switch (lua_type(L, idx)) {
        case LUA_TNUMBER: return formatNumber(lua_tonumber(L, idx));
        case LUA_TBOOLEAN: return lua_toboolean(L, idx) ? "1" : "0";
        case LUA_TSTRING: return lua_tostring(L, idx);
        default: throw std::runtime_error(std::string(what) + " must be a number, true/false or text");
    }
}

// Builds a save string from an object table at `idx`.
std::string objectData(lua_State* L, int idx) {
    idx = lua_absindex(L, idx);
    if (!lua_istable(L, idx)) throw std::runtime_error("expected an object (a table with at least id, x and y)");
    Props props;
    lua_getfield(L, idx, "props");
    if (lua_istable(L, -1)) {
        int t = lua_gettop(L);
        lua_pushnil(L);
        while (lua_next(L, t)) {
            std::string key;
            if (lua_type(L, -2) == LUA_TSTRING) key = lua_tostring(L, -2);
            else if (lua_type(L, -2) == LUA_TNUMBER) key = formatNumber(lua_tonumber(L, -2));
            if (!isNumeric(key)) throw std::runtime_error("props keys must be numbers (GD property keys), got '" + key + "'");
            props.set(key, valueText(L, -1, ("props[" + key + "]").c_str()));
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);

    auto setNumber = [&](char const* name, char const* key, bool required) {
        lua_getfield(L, idx, name);
        if (lua_isnumber(L, -1)) props.set(key, formatNumber(lua_tonumber(L, -1)));
        else if (!lua_isnil(L, -1)) throw std::runtime_error(std::string(name) + " must be a number");
        else if (required && !props.has(key)) props.set(key, "0");
        lua_pop(L, 1);
    };
    setNumber("id", "1", false);
    double id = num(props, "1", 0);
    if (id < 1 || std::floor(id) != id) throw std::runtime_error("an object needs a positive whole id (object ID)");
    setNumber("x", "2", true);
    setNumber("y", "3", true);

    for (auto const& f : FIELDS) {
        lua_getfield(L, idx, f.name);
        if (lua_isnil(L, -1)) {
            lua_pop(L, 1);
            continue;
        }
        switch (f.type) {
            case 'n':
                if (!lua_isnumber(L, -1)) throw std::runtime_error(std::string(f.name) + " must be a number");
                props.set(f.key, formatNumber(lua_tonumber(L, -1)));
                break;
            case 'b':
                if (lua_isboolean(L, -1)) props.set(f.key, lua_toboolean(L, -1) ? "1" : "0");
                else if (lua_isnumber(L, -1)) props.set(f.key, lua_tonumber(L, -1) != 0 ? "1" : "0");
                else throw std::runtime_error(std::string(f.name) + " must be true or false");
                break;
            case 'g': {
                std::string joined;
                if (lua_istable(L, -1)) {
                    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, -1));
                    std::set<int> seen;
                    for (lua_Integer i = 1; i <= n; ++i) {
                        lua_rawgeti(L, -1, i);
                        if (!lua_isnumber(L, -1)) throw std::runtime_error("groups must be a list of group numbers");
                        double g = lua_tonumber(L, -1);
                        lua_pop(L, 1);
                        if (g < 1 || g > MAX_GROUP || std::floor(g) != g)
                            throw std::runtime_error("group numbers must be whole numbers from 1 to 9999");
                        if (!seen.insert(static_cast<int>(g)).second) continue;
                        if (!joined.empty()) joined += '.';
                        joined += std::to_string(static_cast<int>(g));
                    }
                }
                else if (lua_type(L, -1) == LUA_TSTRING) {
                    for (int g : groupsOf(lua_tostring(L, -1))) {
                        if (!joined.empty()) joined += '.';
                        joined += std::to_string(g);
                    }
                }
                else throw std::runtime_error("groups must be a list of group numbers");
                if (joined.empty()) props.erase(f.key);
                else props.set(f.key, joined);
                break;
            }
            default:
                if (lua_type(L, -1) != LUA_TSTRING) throw std::runtime_error(std::string(f.name) + " must be text");
                props.set(f.key, lua_tostring(L, -1));
        }
        lua_pop(L, 1);
    }
    return serializeObject(props);
}

int uidArg(lua_State* L, int idx) {
    lua_Integer uid = 0;
    int isnum = 0;
    if (lua_istable(L, idx)) {
        lua_getfield(L, idx, "uid");
        uid = lua_tointegerx(L, -1, &isnum);
        lua_pop(L, 1);
        if (!isnum) throw std::runtime_error("that object has no uid (only objects from gd.objects/gd.get/gd.add have one)");
    }
    else {
        uid = lua_tointegerx(L, idx, &isnum);
        if (!isnum) throw std::runtime_error("expected an object or its uid");
    }
    return ctxOf(L)->real(static_cast<int>(uid));
}

// ---------------------------------------------------------------------------
// gd library
// ---------------------------------------------------------------------------
struct Filter {
    bool hasRegion = false;
    double minX = -1e300, maxX = 1e300, minY = -1e300, maxY = 1e300;
    std::unordered_set<int> ids;
    int group = 0;
    bool selectedOnly = false;
    long long limit = std::numeric_limits<long long>::max();
};

Filter readFilter(lua_State* L, int idx) {
    Filter f;
    if (lua_isnoneornil(L, idx)) return f;
    if (!lua_istable(L, idx)) throw std::runtime_error("gd.objects takes a table like {region = {...}, ids = {...}, group = 3}");
    lua_getfield(L, idx, "region");
    if (lua_istable(L, -1)) {
        f.hasRegion = true;
        auto get = [&](char const* k, double& out) {
            lua_getfield(L, -1, k);
            if (lua_isnumber(L, -1)) out = lua_tonumber(L, -1);
            lua_pop(L, 1);
        };
        get("min_x", f.minX);
        get("max_x", f.maxX);
        get("min_y", f.minY);
        get("max_y", f.maxY);
    }
    lua_pop(L, 1);
    lua_getfield(L, idx, "ids");
    if (lua_istable(L, -1)) {
        lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, -1));
        for (lua_Integer i = 1; i <= n; ++i) {
            lua_rawgeti(L, -1, i);
            f.ids.insert(static_cast<int>(lua_tointeger(L, -1)));
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);
    lua_getfield(L, idx, "id");
    if (lua_isnumber(L, -1)) f.ids.insert(static_cast<int>(lua_tointeger(L, -1)));
    lua_pop(L, 1);
    lua_getfield(L, idx, "group");
    if (lua_isnumber(L, -1)) f.group = static_cast<int>(lua_tointeger(L, -1));
    lua_pop(L, 1);
    lua_getfield(L, idx, "selected");
    f.selectedOnly = lua_toboolean(L, -1);
    lua_pop(L, 1);
    lua_getfield(L, idx, "limit");
    if (lua_isnumber(L, -1)) f.limit = std::max<long long>(0, lua_tointeger(L, -1));
    lua_pop(L, 1);
    return f;
}

bool matches(Filter const& f, std::string const& data, bool selected) {
    if (f.selectedOnly && !selected) return false;
    if (!f.hasRegion && f.ids.empty() && f.group == 0) return true;
    auto props = parseObjectString(data);
    if (f.hasRegion) {
        double x = num(props, "2", 0), y = num(props, "3", 0);
        if (x < f.minX || x > f.maxX || y < f.minY || y > f.maxY) return false;
    }
    if (!f.ids.empty() && !f.ids.contains(static_cast<int>(num(props, "1", 0)))) return false;
    if (f.group != 0) {
        auto g = props.get("57");
        if (!g) return false;
        auto gs = groupsOf(*g);
        if (std::find(gs.begin(), gs.end(), f.group) == gs.end()) return false;
    }
    return true;
}

int l_objects(lua_State* L) {
    auto c = ctxOf(L);
    auto f = readFilter(L, 1);
    lua_newtable(L);
    lua_Integer n = 0;
    c->each([&](int uid, std::string const& data, bool selected) {
        if (n >= f.limit) return false;
        if (!matches(f, data, selected)) return true;
        pushObject(L, uid, data, selected);
        lua_rawseti(L, -2, ++n);
        return true;
    });
    return 1;
}

int l_selected(lua_State* L) {
    lua_settop(L, 0);
    lua_newtable(L);
    lua_pushboolean(L, 1);
    lua_setfield(L, -2, "selected");
    return l_objects(L);
}

int l_get(lua_State* L) {
    auto c = ctxOf(L);
    int uid = c->real(static_cast<int>(luaL_checkinteger(L, 1)));
    bool selected = false;
    auto d = c->data(uid, &selected);
    if (!d) {
        lua_pushnil(L);
        return 1;
    }
    pushObject(L, uid, *d, selected);
    return 1;
}

int l_add(lua_State* L) {
    auto c = ctxOf(L);
    auto data = objectData(L, 1);
    if (++c->addCount > c->opts->maxNew) {
        throw std::runtime_error("the script tried to add more than " + std::to_string(c->opts->maxNew) +
                                 " objects (the 'Max new objects' setting)");
    }
    c->load();
    int ref = c->nextRef--;
    c->addIndex[ref] = c->adds.size();
    c->adds.emplace_back(ref, std::move(data));
    lua_pushinteger(L, ref);
    return 1;
}

int l_update(lua_State* L) {
    auto c = ctxOf(L);
    int uid = uidArg(L, 1);
    auto data = objectData(L, 1);
    if (!c->data(uid)) throw std::runtime_error("there's no object with uid " + std::to_string(uid) + " (deleted?)");
    if (uid < 0) c->adds[c->addIndex[uid]].second = std::move(data);
    else c->replaced[uid] = std::move(data);
    return 0;
}

int l_remove(lua_State* L) {
    auto c = ctxOf(L);
    int uid = uidArg(L, 1);
    if (!c->data(uid)) return 0;
    if (uid < 0) {
        c->adds[c->addIndex[uid]].second.clear();
        --c->addCount;
    }
    else {
        c->removed.insert(uid);
        c->replaced.erase(uid);
    }
    return 0;
}

std::set<int> usedGroups(Ctx* c) {
    std::set<int> used;
    c->each([&](int, std::string const& data, bool) {
        auto props = parseObjectString(data);
        for (auto key : GROUP_KEYS) {
            if (auto v = props.get(key)) {
                for (int g : groupsOf(*v)) used.insert(g);
            }
        }
        return true;
    });
    return used;
}

int l_used_groups(lua_State* L) {
    auto used = usedGroups(ctxOf(L));
    lua_createtable(L, 0, static_cast<int>(used.size()));
    for (int g : used) {
        lua_pushboolean(L, 1);
        lua_rawseti(L, -2, g);
    }
    return 1;
}

int l_free_group(lua_State* L) {
    int count = static_cast<int>(luaL_optinteger(L, 1, 1));
    int start = static_cast<int>(luaL_optinteger(L, 2, 1));
    if (count < 1 || count > 100) throw std::runtime_error("gd.free_group: count must be 1-100");
    start = std::max(1, start);
    auto used = usedGroups(ctxOf(L));
    for (int g = start; g + count - 1 <= MAX_GROUP; ++g) {
        bool ok = true;
        for (int k = 0; k < count; ++k) {
            if (used.contains(g + k)) {
                ok = false;
                g += k; // skip past the used one
                break;
            }
        }
        if (ok) {
            lua_pushinteger(L, g);
            return 1;
        }
    }
    throw std::runtime_error("no free groups left in 1-9999");
}

int l_view(lua_State* L) {
    auto v = ctxOf(L)->host->view();
    lua_createtable(L, 0, static_cast<int>(v.size()));
    for (auto const& [k, d] : v) {
        pushNumber(L, d);
        lua_setfield(L, -2, k.c_str());
    }
    return 1;
}

int l_select(lua_State* L) {
    auto c = ctxOf(L);
    luaL_checktype(L, 1, LUA_TTABLE);
    std::vector<int> uids;
    lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, 1));
    for (lua_Integer i = 1; i <= n; ++i) {
        lua_rawgeti(L, 1, i);
        uids.push_back(uidArg(L, -1));
        lua_pop(L, 1);
    }
    c->select = std::move(uids);
    return 0;
}

void pushColor(lua_State* L, ColorInfo const& ci) {
    lua_createtable(L, 0, 5);
    lua_pushinteger(L, ci.r);
    lua_setfield(L, -2, "r");
    lua_pushinteger(L, ci.g);
    lua_setfield(L, -2, "g");
    lua_pushinteger(L, ci.b);
    lua_setfield(L, -2, "b");
    lua_pushnumber(L, ci.opacity);
    lua_setfield(L, -2, "opacity");
    lua_pushboolean(L, ci.blending);
    lua_setfield(L, -2, "blending");
}

bool validChannel(int id) {
    return (id >= 1 && id <= 999) || (id >= 1000 && id <= 1014);
}

int l_color(lua_State* L) {
    auto c = ctxOf(L);
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    if (auto it = c->colors.find(id); it != c->colors.end()) {
        pushColor(L, it->second);
        return 1;
    }
    auto ci = c->host->color(id);
    if (!ci) {
        lua_pushnil(L);
        return 1;
    }
    pushColor(L, *ci);
    return 1;
}

int l_set_color(lua_State* L) {
    auto c = ctxOf(L);
    int id = static_cast<int>(luaL_checkinteger(L, 1));
    if (!validChannel(id)) throw std::runtime_error("color channel must be 1-999 or 1000-1014");
    luaL_checktype(L, 2, LUA_TTABLE);
    ColorInfo ci;
    if (auto it = c->colors.find(id); it != c->colors.end()) ci = it->second;
    else if (auto cur = c->host->color(id)) ci = *cur;
    auto comp = [&](char const* k, int& out) {
        lua_getfield(L, 2, k);
        if (lua_isnumber(L, -1)) out = std::clamp(static_cast<int>(std::lround(lua_tonumber(L, -1))), 0, 255);
        lua_pop(L, 1);
    };
    comp("r", ci.r);
    comp("g", ci.g);
    comp("b", ci.b);
    lua_getfield(L, 2, "opacity");
    if (lua_isnumber(L, -1)) ci.opacity = std::clamp(static_cast<double>(lua_tonumber(L, -1)), 0.0, 1.0);
    lua_pop(L, 1);
    lua_getfield(L, 2, "blending");
    if (!lua_isnil(L, -1)) ci.blending = lua_toboolean(L, -1);
    lua_pop(L, 1);
    c->colors[id] = ci;
    return 0;
}

int l_rerun_when_ready(lua_State* L) {
    auto c = ctxOf(L);
    c->rerun = lua_istable(L, 1) ? toJson(L, 1) : matjson::Value::object();
    return 0;
}

int l_fonts(lua_State* L) {
    pushJson(L, ctxOf(L)->host->fonts());
    return 1;
}

int l_text_shapes(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    auto request = toJson(L, 1);
    auto result = ctxOf(L)->host->textShapes(request);
    pushJson(L, result);
    return 1;
}

int l_notify(lua_State* L) {
    auto c = ctxOf(L);
    size_t len;
    auto s = luaL_tolstring(L, 1, &len);
    if (c->notes.size() < 5) c->notes.emplace_back(s, std::min<size_t>(len, 300));
    return 0;
}

int l_print(lua_State* L) {
    auto c = ctxOf(L);
    int n = lua_gettop(L);
    std::string line;
    for (int i = 1; i <= n; ++i) {
        size_t len;
        auto s = luaL_tolstring(L, i, &len);
        if (i > 1) line += '\t';
        line.append(s, len);
        lua_pop(L, 1);
    }
    line += '\n';
    if (c->output.size() + line.size() > MAX_OUTPUT) {
        c->outputTruncated = true;
        return 0;
    }
    c->output += line;
    return 0;
}

int messageHandler(lua_State* L) {
    auto msg = lua_tostring(L, 1);
    if (!msg) msg = luaL_tolstring(L, 1, nullptr);
    luaL_traceback(L, L, msg, 1);
    return 1;
}

void openSandbox(lua_State* L) {
    luaL_requiref(L, LUA_GNAME, luaopen_base, 1);
    luaL_requiref(L, LUA_TABLIBNAME, luaopen_table, 1);
    luaL_requiref(L, LUA_STRLIBNAME, luaopen_string, 1);
    luaL_requiref(L, LUA_MATHLIBNAME, luaopen_math, 1);
    luaL_requiref(L, LUA_UTF8LIBNAME, luaopen_utf8, 1);
    lua_pop(L, 5);
    for (auto name : {"dofile", "loadfile", "load", "collectgarbage"}) {
        lua_pushnil(L);
        lua_setglobal(L, name);
    }
    lua_getglobal(L, "string");
    lua_pushnil(L);
    lua_setfield(L, -2, "dump");
    lua_pop(L, 1);
    lua_pushcfunction(L, safe<l_print>);
    lua_setglobal(L, "print");

    static luaL_Reg const GD[] = {
        {"objects", safe<l_objects>}, {"selected", safe<l_selected>}, {"get", safe<l_get>},
        {"add", safe<l_add>}, {"update", safe<l_update>}, {"remove", safe<l_remove>},
        {"used_groups", safe<l_used_groups>}, {"free_group", safe<l_free_group>},
        {"view", safe<l_view>}, {"select", safe<l_select>},
        {"color", safe<l_color>}, {"set_color", safe<l_set_color>}, {"notify", safe<l_notify>},
        {"fonts", safe<l_fonts>}, {"text_shapes", safe<l_text_shapes>}, {"rerun_when_ready", safe<l_rerun_when_ready>},
        {nullptr, nullptr},
    };
    luaL_newlib(L, GD);
    lua_pushinteger(L, 30);
    lua_setfield(L, -2, "grid");
    lua_setglobal(L, "gd");
}

std::string trimTraceback(std::string msg) {
    // keep the message and the script's own frames, not Lua's internals
    std::string out;
    size_t start = 0;
    int lines = 0;
    while (start < msg.size() && lines < 12) {
        size_t end = msg.find('\n', start);
        if (end == std::string::npos) end = msg.size();
        auto line = msg.substr(start, end - start);
        bool internal = line.find("[C]") != std::string::npos || line.find("(...tail calls...)") != std::string::npos;
        if (!internal) {
            if (!out.empty()) out += '\n';
            out += line;
            ++lines;
        }
        start = end + 1;
    }
    if (out.size() > 2000) out = out.substr(0, 2000) + "...";
    return out;
}

} // namespace

std::string checkSyntax(std::string const& source, std::string const& chunkName) {
    Options opts;
    Ctx ctx;
    ctx.opts = &opts;
    lua_State* L = lua_newstate(allocate, &ctx);
    if (!L) return "couldn't start Lua";
    std::string err;
    std::string name = "=" + chunkName;
    if (luaL_loadbufferx(L, source.data(), source.size(), name.c_str(), "t") != LUA_OK) {
        auto m = lua_tostring(L, -1);
        err = m ? m : "syntax error";
    }
    lua_close(L);
    return err;
}

Result run(std::string const& source, std::string const& chunkName, Host& host, Options const& options) {
    Result result;
    Ctx ctx;
    ctx.host = &host;
    ctx.opts = &options;
    lua_State* L = lua_newstate(allocate, &ctx);
    if (!L) {
        result.error = "couldn't start Lua";
        return result;
    }
    *static_cast<Ctx**>(lua_getextraspace(L)) = &ctx;
    lua_sethook(L, stepHook, LUA_MASKCOUNT, HOOK_EVERY);

    std::string err;
    try {
        openSandbox(L);
        pushJson(L, options.params);
        if (!lua_istable(L, -1)) {
            lua_pop(L, 1);
            lua_newtable(L);
        }
        lua_getglobal(L, "gd");
        lua_pushvalue(L, -2);
        lua_setfield(L, -2, "params");
        // (an empty object counts as none: matjson's default value is {})
        if (!options.rerunData.isNull() && !(options.rerunData.isObject() && options.rerunData.size() == 0)) {
            pushJson(L, options.rerunData);
            lua_setfield(L, -2, "rerun_data");
        }
        lua_pop(L, 2);

        lua_pushcfunction(L, messageHandler);
        int handler = lua_gettop(L);
        std::string name = "=" + chunkName;
        if (luaL_loadbufferx(L, source.data(), source.size(), name.c_str(), "t") != LUA_OK) {
            auto m = lua_tostring(L, -1);
            err = m ? m : "syntax error";
        }
        else if (options.entry.empty()) {
            if (lua_pcall(L, 0, 1, handler) != LUA_OK) {
                auto m = lua_tostring(L, -1);
                err = trimTraceback(m ? m : "error");
            }
            else {
                result.returned = toJson(L, -1);
            }
        }
        else if (lua_pcall(L, 0, 0, handler) != LUA_OK) {
            auto m = lua_tostring(L, -1);
            err = trimTraceback(m ? m : "error");
        }
        else {
            lua_getglobal(L, options.entry.c_str());
            if (!lua_isfunction(L, -1)) {
                err = "the script doesn't define a function named " + options.entry;
            }
            else {
                lua_getglobal(L, "gd");
                lua_getfield(L, -1, "params");
                lua_remove(L, -2);
                if (lua_pcall(L, 1, 1, handler) != LUA_OK) {
                    auto m = lua_tostring(L, -1);
                    err = trimTraceback(m ? m : "error");
                }
                else {
                    result.returned = toJson(L, -1);
                }
            }
        }
    }
    catch (std::exception const& e) {
        err = e.what();
    }
    lua_close(L);

    result.output = std::move(ctx.output);
    if (ctx.outputTruncated) result.output += "(output cut off)\n";
    result.notifications = std::move(ctx.notes);
    if (!err.empty()) {
        result.error = std::move(err);
        return result; // nothing is applied when a script fails
    }
    result.remove.assign(ctx.removed.begin(), ctx.removed.end());
    for (auto& [uid, data] : ctx.replaced) result.replace.emplace_back(uid, std::move(data));
    for (auto& [ref, data] : ctx.adds) {
        if (!data.empty()) result.add.emplace_back(ref, std::move(data));
    }
    result.select = std::move(ctx.select);
    for (auto const& [id, ci] : ctx.colors) result.colors.emplace_back(id, ci);
    result.rerun = std::move(ctx.rerun);
    result.ok = true;
    return result;
}

} // namespace cgd::script
