// Tests the Lua script engine (mod/src/script/ScriptCore.cpp) with a fake level.
#include "../../mod/src/script/ScriptCore.hpp"
#include "../../mod/src/recipe/RecipeEngine.hpp"

#include <cstdio>
#include <cstdlib>
#include <string>

using namespace cgd;
using namespace cgd::script;

static int failures = 0;

#define CHECK(cond)                                                                 \
    do {                                                                            \
        if (!(cond)) {                                                              \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);             \
            ++failures;                                                             \
        }                                                                           \
    } while (0)

struct FakeHost : Host {
    std::vector<HostObject> objs;
    int objectCalls = 0;
    std::vector<HostObject> objects() override {
        ++objectCalls;
        return objs;
    }
    std::map<std::string, double> view() override {
        return {{"min_x", 0}, {"max_x", 600}, {"min_y", 0}, {"max_y", 300}, {"ground_y", 90}};
    }
    std::optional<ColorInfo> color(int id) override {
        if (id == 1) return ColorInfo{10, 20, 30, 1.0, false};
        return std::nullopt;
    }
};

static FakeHost level() {
    FakeHost h;
    h.objs = {
        {1, "1,1,2,15,3,105,57,1.2", true},
        {2, "1,8,2,45,3,105", false},
        {3, "1,1,2,75,3,105,57,4,6,90", true},
        {4, "1,901,2,300,3,300,51,3", false}, // move trigger targeting group 3
    };
    return h;
}

static Result go(std::string const& src, FakeHost& h, Options opts = {}) {
    return run(src, "script", h, opts);
}

int main() {
    // reading
    {
        auto h = level();
        auto r = go(R"(
            local sel = gd.selected()
            assert(#sel == 2, "selected")
            assert(sel[1].id == 1 and sel[1].x == 15 and sel[1].y == 105)
            assert(sel[1].groups[1] == 1 and sel[1].groups[2] == 2)
            assert(sel[2].rotation == 90)
            assert(#gd.objects{region = {min_x = 40, max_x = 80}} == 2)
            assert(#gd.objects{ids = {8}} == 1)
            assert(#gd.objects{group = 2} == 1)
            assert(#gd.objects{limit = 3} == 3)
            assert(gd.get(2).props["1"] == "8")
            assert(gd.get(99) == nil)
            assert(gd.view().ground_y == 90)
            assert(gd.color(1).g == 20 and gd.color(5) == nil)
            print("hello", 42)
            return {n = #gd.objects()}
        )", h);
        CHECK(r.ok);
        if (!r.ok) std::printf("  %s\n", r.error.c_str());
        CHECK(r.output == "hello\t42\n");
        CHECK(r.returned["n"].asInt().unwrapOr(0) == 4);
        CHECK(!r.changesLevel());
        CHECK(h.objectCalls == 1); // the level is read once per run
    }
    // staging: add / update / remove, and reads see staged changes
    {
        auto h = level();
        auto r = go(R"(
            local a = gd.get(1)
            a.x = a.x + 30
            a.groups = {7}
            gd.update(a)
            local copy = gd.get(2)
            copy.y = 135
            local ref = gd.add(copy)
            assert(ref < 0)
            assert(gd.get(ref).y == 135)
            gd.remove(3)
            assert(gd.get(3) == nil)
            assert(#gd.objects() == 4)          -- 4 - 1 removed + 1 added
            assert(#gd.objects{group = 7} == 1)
            local tmp = gd.add{id = 1, x = 0, y = 0}
            gd.remove(tmp)
            gd.select{ref, a}
            gd.set_color(5, {r = 255, g = 0, b = 0, blending = true})
            gd.notify("done")
        )", h);
        CHECK(r.ok);
        if (!r.ok) std::printf("  %s\n", r.error.c_str());
        CHECK(r.remove == std::vector<int>{3});
        CHECK(r.replace.size() == 1 && r.replace[0].first == 1);
        if (!r.replace.empty()) {
            auto p = parseObjectString(r.replace[0].second);
            CHECK(*p.get("2") == "45" && *p.get("57") == "7");
        }
        CHECK(r.add.size() == 1);
        if (!r.add.empty()) {
            auto p = parseObjectString(r.add[0].second);
            CHECK(*p.get("1") == "8" && *p.get("3") == "135");
        }
        CHECK(r.select && r.select->size() == 2);
        CHECK(r.colors.size() == 1 && r.colors[0].first == 5 && r.colors[0].second.r == 255 && r.colors[0].second.blending);
        CHECK(r.notifications.size() == 1 && r.notifications[0] == "done");
    }
    // groups: used / free (object groups + trigger targets), adjacent pairs, staged groups count
    {
        auto h = level();
        auto r = go(R"(
            local used = gd.used_groups()
            assert(used[1] and used[2] and used[3] and used[4] and not used[5])
            assert(gd.free_group() == 5)
            assert(gd.free_group(2) == 5)
            gd.add{id = 1, x = 0, y = 0, groups = {6}}
            assert(gd.free_group() == 5)
            assert(gd.free_group(2) == 7)
            assert(gd.free_group(1, 6) == 7)
            return gd.free_group(3)
        )", h);
        CHECK(r.ok);
        if (!r.ok) std::printf("  %s\n", r.error.c_str());
        CHECK(r.returned.asInt().unwrapOr(0) == 7);
    }
    // entry functions (tool scripts + param buttons) and params
    {
        auto h = level();
        Options o;
        o.entry = "next_free";
        o.params = matjson::makeObject({{"group", 1}, {"time", 2.5}});
        auto r = go(R"(
            function run(p) gd.add{id = 1, x = p.time, y = 0} end
            function next_free(p)
                local g = gd.free_group(2)
                return {group = g, center = g + 1, was = p.group}
            end
        )", h, o);
        CHECK(r.ok);
        CHECK(r.returned["group"].asInt().unwrapOr(0) == 5);
        CHECK(r.returned["center"].asInt().unwrapOr(0) == 6);
        CHECK(r.returned["was"].asInt().unwrapOr(0) == 1);
        CHECK(!r.changesLevel());

        o.entry = "run";
        auto r2 = go("function run(p) gd.add{id = 1, x = p.time, y = gd.params.group} end", h, o);
        CHECK(r2.ok && r2.add.size() == 1);
        if (!r2.add.empty()) CHECK(*parseObjectString(r2.add[0].second).get("2") == "2.5");

        o.entry = "missing";
        auto r3 = go("function run() end", h, o);
        CHECK(!r3.ok && r3.error.find("missing") != std::string::npos);
    }
    // errors: nothing applied, useful messages
    {
        auto h = level();
        auto r = go("gd.add{id = 1, x = 0, y = 0}\nerror('boom')", h);
        CHECK(!r.ok && r.error.find("boom") != std::string::npos && r.error.find("script:2") != std::string::npos);
        CHECK(r.add.empty());

        auto r2 = go("gd.add{x = 1, y = 2}", h);
        CHECK(!r2.ok && r2.error.find("id") != std::string::npos);
        CHECK(r2.error.find("script:1") != std::string::npos);

        auto r3 = go("gd.update{uid = 999, id = 1, x = 0, y = 0}", h);
        CHECK(!r3.ok && r3.error.find("999") != std::string::npos);

        auto r4 = go("local x = ", h);
        CHECK(!r4.ok && !r4.error.empty());
        CHECK(!checkSyntax("local x = ", "s").empty() && checkSyntax("local x = 1", "s").empty());

        auto r5 = go("gd.add{id = 1, x = 0/0, y = 0}", h);
        CHECK(!r5.ok);
        auto r6 = go("gd.add{id = 1, x = 0, y = 0, groups = {10000}}", h);
        CHECK(!r6.ok && r6.error.find("9999") != std::string::npos);
    }
    // limits: endless loops, memory, too many objects
    {
        auto h = level();
        Options o;
        o.maxInstructions = 5'000'000;
        auto r = go("while true do end", h, o);
        CHECK(!r.ok && r.error.find("too long") != std::string::npos);

        Options m;
        m.maxMemory = 8u << 20;
        auto r2 = go("local t = {} for i = 1, 1e8 do t[i] = string.rep('x', 100) .. i end", h, m);
        CHECK(!r2.ok && r2.error.find("memory") != std::string::npos);

        Options n;
        n.maxNew = 10;
        auto r3 = go("for i = 1, 11 do gd.add{id = 1, x = i, y = 0} end", h, n);
        CHECK(!r3.ok && r3.error.find("10") != std::string::npos);
    }
    // sandbox: no files, no OS, no loading code
    {
        auto h = level();
        auto r = go("return {io = io == nil, os = os == nil, load = load == nil, dofile = dofile == nil, "
                    "require = require == nil, dump = string.dump == nil, debug = debug == nil, pkg = package == nil}", h);
        CHECK(r.ok);
        for (auto key : {"io", "os", "load", "dofile", "require", "dump", "debug", "pkg"}) {
            CHECK(r.returned[key].asBool().unwrapOr(false));
        }
    }
    // writing keeps unknown props, friendly fields win, rot beats rotation
    {
        auto h = level();
        auto r = go(R"(
            local o = gd.get(3)
            o.rot = 45
            o.props["999"] = "abc"
            o.flip_x = true
            o.groups = {}
            gd.update(o)
        )", h);
        CHECK(r.ok);
        if (r.ok && r.replace.size() == 1) {
            auto p = parseObjectString(r.replace[0].second);
            CHECK(*p.get("6") == "45");
            CHECK(*p.get("999") == "abc");
            CHECK(*p.get("4") == "1");
            CHECK(!p.has("57"));
        }
    }

    // aliases: Claude's old ids for replaced objects map to the current uid
    {
        auto h = level();
        Options o;
        o.aliases[100] = 2;
        auto r = go("local o = gd.get(100); assert(o and o.uid == 2 and o.id == 8); o.x = 1; gd.update(o); gd.remove(100)", h, o);
        CHECK(r.ok);
        if (!r.ok) std::printf("  %s\n", r.error.c_str());
        CHECK(r.remove == std::vector<int>{2} && r.replace.empty());
    }

    // the example in helper/system_prompt.md works
    {
        auto h = level();
        auto r = go(R"(
local g = gd.free_group()
for _, o in ipairs(gd.selected()) do
  o.y = o.y + 30
  o.groups = o.groups or {}
  table.insert(o.groups, g)
  gd.update(o)
end
return g)", h);
        CHECK(r.ok);
        if (!r.ok) std::printf("  %s\n", r.error.c_str());
        CHECK(r.returned.asInt().unwrapOr(0) == 5);
        CHECK(r.replace.size() == 2);
        for (auto const& [uid, data] : r.replace) {
            auto p = parseObjectString(data);
            CHECK(*p.get("3") == "135");
            CHECK(p.get("57")->find("5") != std::string::npos);
        }
    }

    if (failures) {
        std::printf("%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("SCRIPT TESTS PASSED\n");
    return 0;
}
