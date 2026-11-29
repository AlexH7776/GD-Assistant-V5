// Runs tests/recipe_vectors.json against the C++ recipe engine.
// Build (from repo root, with matjson + deps checked out under $DEPS):
//   see tests/cpp/build.sh
#include "../../mod/src/recipe/RecipeEngine.hpp"

#include <cstdio>
#include <fstream>
#include <iostream>
#include <sstream>

using namespace cgd;

static std::string dumpResult(RunResult const& r) {
    std::ostringstream o;
    o << "remove=[";
    for (auto u : r.remove) o << u << ",";
    o << "] replace=[";
    for (auto& [u, d] : r.replace) o << u << ":" << d << " | ";
    o << "] add=[";
    for (auto& [u, d] : r.add) o << u << ":" << d << " | ";
    o << "] select=[";
    for (auto u : r.select) o << u << ",";
    o << "]";
    return o.str();
}

static RunResult fromJson(matjson::Value const& e) {
    RunResult r;
    for (auto const& u : e["remove"]) r.remove.push_back((int)u.asInt().unwrap());
    for (auto const& x : e["replace"]) r.replace.emplace_back((int)x["uid"].asInt().unwrap(), x["data"].asString().unwrap());
    for (auto const& x : e["add"]) r.add.emplace_back((int)x["ref"].asInt().unwrap(), x["data"].asString().unwrap());
    for (auto const& u : e["select"]) r.select.push_back((int)u.asInt().unwrap());
    return r;
}

int main(int argc, char** argv) {
    std::string path = argc > 1 ? argv[1] : "tests/recipe_vectors.json";
    std::ifstream f(path);
    std::stringstream ss;
    ss << f.rdbuf();
    auto parsed = matjson::Value::parse(ss.str());
    if (!parsed) {
        std::cerr << "can't parse " << path << "\n";
        return 2;
    }
    auto root = parsed.unwrap();
    int fails = 0, passes = 0;

    for (auto const& c : root["cases"]) {
        auto name = c["name"].asString().unwrap();
        Recipe recipe;
        std::string err;
        if (!compileRecipe(c["recipe"], recipe, err)) {
            std::cout << "FAIL " << name << ": compile error: " << err << "\n";
            ++fails;
            continue;
        }
        std::vector<SelectedObject> sel;
        for (auto const& s : c["selection"]) {
            sel.push_back({(int)s["uid"].asInt().unwrap(), parseObjectString(s["data"].asString().unwrap())});
        }
        std::map<std::string, double> view;
        for (auto const& v : c["view"]) view[v.getKey().value()] = v.asDouble().unwrap();
        Limits lim;
        if (c.contains("limits")) {
            auto const& l = c["limits"];
            if (l.contains("max_new")) lim.maxNew = l["max_new"].asInt().unwrap();
        }
        RunResult res;
        bool ok = runRecipe(recipe, c["params"], sel, view, lim, 1, res, err);
        if (c.contains("expect_error")) {
            auto want = c["expect_error"].asString().unwrap();
            if (ok) {
                std::cout << "FAIL " << name << ": expected error '" << want << "' but got " << dumpResult(res) << "\n";
                ++fails;
            }
            else if (err.find(want) == std::string::npos) {
                std::cout << "FAIL " << name << ": error '" << err << "' doesn't contain '" << want << "'\n";
                ++fails;
            }
            else ++passes;
            continue;
        }
        if (!ok) {
            std::cout << "FAIL " << name << ": unexpected error: " << err << "\n";
            ++fails;
            continue;
        }
        auto want = dumpResult(fromJson(c["expect"]));
        auto got = dumpResult(res);
        if (want != got) {
            std::cout << "FAIL " << name << "\n  want: " << want << "\n  got:  " << got << "\n";
            ++fails;
        }
        else ++passes;
    }

    for (auto const& c : root["validation"]) {
        auto name = c["name"].asString().unwrap();
        Recipe recipe;
        std::string err;
        bool ok = compileRecipe(c["recipe"], recipe, err);
        if (c["expect_error"].isNull()) {
            if (!ok) { std::cout << "FAIL validation " << name << ": " << err << "\n"; ++fails; }
            else ++passes;
        }
        else {
            auto want = c["expect_error"].asString().unwrap();
            if (ok) { std::cout << "FAIL validation " << name << ": expected error '" << want << "'\n"; ++fails; }
            else if (err.find(want) == std::string::npos) {
                std::cout << "FAIL validation " << name << ": error '" << err << "' doesn't contain '" << want << "'\n";
                ++fails;
            }
            else ++passes;
        }
    }

    // Props round trip
    {
        auto p = parseObjectString(" 1,8,2,45.5,3,15,57,1.2.3; ");
        if (serializeObject(p) != "1,8,2,45.5,3,15,57,1.2.3") { std::cout << "FAIL props roundtrip\n"; ++fails; }
        else ++passes;
        p.set("2", "60");
        p.erase("57");
        p.set("6", "90");
        if (serializeObject(p) != "1,8,2,60,3,15,6,90") { std::cout << "FAIL props edit\n"; ++fails; }
        else ++passes;
        if (formatNumber(-0.00001) != "0" || formatNumber(0.1 + 0.2) != "0.3" || formatNumber(2.0 / 3.0) != "0.6667") {
            std::cout << "FAIL formatNumber: " << formatNumber(-0.00001) << " " << formatNumber(0.1 + 0.2) << " " << formatNumber(1e15) << "\n";
            ++fails;
        }
        else ++passes;
    }

    std::cout << passes << " passed, " << fails << " failed\n";
    return fails ? 1 : 0;
}
