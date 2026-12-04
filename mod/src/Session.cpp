#include "Session.hpp"

#include "ToolStore.hpp"

#include <Geode/Geode.hpp>
#include <Geode/binding/EditorUI.hpp>
#include <Geode/binding/GJGameLevel.hpp>
#include <Geode/binding/GameObject.hpp>
#include <Geode/binding/LevelEditorLayer.hpp>

#include <algorithm>
#include <cstdio>
#include <unordered_map>

using namespace geode::prelude;

namespace cgd {

static constexpr size_t MAX_UNDO = 10;

// Bumped every time an editor opens. Object uids only mean something inside
// one editor session, so anything recorded for an older one is dropped.
static int s_editorGeneration = 0;

Session& Session::get() {
    // Never destroyed: avoids tearing down pending web tasks during game exit.
    static Session* inst = new Session();
    return *inst;
}

std::string Session::url(std::string_view path) const {
    auto base = Mod::get()->getSettingValue<std::string>("helper-url");
    while (!base.empty() && (base.back() == '/' || base.back() == ' ')) base.pop_back();
    if (base.empty()) base = "http://127.0.0.1:47823";
    return base + std::string(path);
}

web::WebRequest Session::request() const {
    web::WebRequest req;
    req.header("X-Claude-GD", "1");
    req.header("Accept", "application/json");
    req.userAgent("GDBuildAssistant/2.0");
    return req;
}

void Session::setListener(void* owner, std::function<void()> cb) {
    m_listenerOwner = owner;
    m_listener = std::move(cb);
}

void Session::clearListener(void* owner) {
    if (m_listenerOwner == owner) {
        m_listenerOwner = nullptr;
        m_listener = nullptr;
    }
}

void Session::notify() {
    if (m_listener) {
        auto cb = m_listener; // the callback may clear the listener
        cb();
    }
}

void Session::addLine(ChatLine::Kind kind, std::string text) {
    m_lines.push_back({kind, std::move(text)});
    if (m_lines.size() > 300) {
        size_t drop = 100;
        m_lines.erase(m_lines.begin(), m_lines.begin() + drop);
        m_progressStart = m_progressStart > drop ? m_progressStart - drop : 0;
    }
}

static std::string connectionError(web::WebResponse const& res, std::string const& url) {
    if (res.code() >= 100) {
        auto json = res.json();
        if (json.isOk()) {
            auto err = json.unwrap()["error"].asString();
            if (err.isOk() && !err.unwrap().empty()) return err.unwrap();
        }
        return fmt::format("The helper answered with HTTP {}.", res.code());
    }
    return fmt::format(
        "Can't reach the Build Assistant helper at {}. Start BuildAssistantHelper.exe "
        "(or `python claude_gd_helper.py`) and keep its window open.", url
    );
}

// The helper must be at least 2.1 (effort setting, editor camera).
static bool helperTooOld(std::string const& version) {
    int major = 0, minor = 0;
    if (std::sscanf(version.c_str(), "%d.%d", &major, &minor) < 1) return false;
    return major < 2 || (major == 2 && minor < 1);
}

void Session::checkStatus() {
    auto req = this->request();
    req.timeout(asp::Duration::fromSecs(5));
    auto u = this->url("/status");
    m_statusTask.spawn(req.get(u), [this](web::WebResponse res) {
        if (!res.ok()) {
            m_connected = false;
            m_status = "Helper not running";
            this->notify();
            return;
        }
        auto json = res.json().unwrapOr(matjson::Value::object());
        m_connected = true;
        auto version = json["version"].asString().unwrapOr("");
        if (!json["claude_found"].asBool().unwrapOr(false)) {
            m_status = "Claude Code not found";
        }
        else if (!version.empty() && helperTooOld(version)) {
            m_status = "Update the helper (v2.1 needed)";
        }
        else {
            m_status = "Connected";
        }
        if (json["needs_catalog"].asBool().unwrapOr(false)) {
            this->sendCatalog();
        }
        this->noteUpdate(json["update"]);
        if (!m_helloSent) this->sayHello();
        this->notify();
    });
}

// Tells the helper where Geode's mods folder is, so it can install mod updates
// from the repo's latest release.
void Session::sayHello() {
    m_helloSent = true;
    auto body = matjson::Value::object();
    body["mods_dir"] = dirs::getModsDir().string();
    body["mod_version"] = Mod::get()->getVersion().toVString();
    auto req = this->request();
    req.bodyJSON(body);
    req.timeout(asp::Duration::fromSecs(10));
    m_helloTask.spawn(req.post(this->url("/hello")), [this](web::WebResponse res) {
        if (!res.ok()) {
            if (res.code() != 404) m_helloSent = false; // try again next time (404: older helper)
            return;
        }
        this->noteUpdate(res.json().unwrapOr(matjson::Value::object())["update"]);
    });
}

void Session::noteUpdate(matjson::Value const& update) {
    if (!update.isObject()) return;
    // a rollback (a bad update was undone, or the user restored an older version)
    if (auto const& rb = update["rolled_back"]; rb.isObject()) {
        auto at = rb["at"].asInt().unwrapOr(0);
        if (at != 0 && at != m_rollbackNoted) {
            m_rollbackNoted = at;
            auto reason = rb["reason"].asString().unwrapOr("");
            if (auto nl = reason.find('\n'); nl != std::string::npos) reason = reason.substr(0, nl);
            auto msg = rb["automatic"].asBool().unwrapOr(false)
                ? fmt::format("The update to {} didn't work ({}), so the helper put back {}. Restart Geometry Dash.",
                              rb["from"].asString().unwrapOr("?"), reason, rb["to"].asString().unwrapOr("?"))
                : fmt::format("Restored Build Assistant {}. Restart Geometry Dash to use it.", rb["to"].asString().unwrapOr("?"));
            this->addLine(ChatLine::Kind::Info, msg);
            Notification::create(msg, NotificationIcon::Warning, 8.f)->show();
        }
    }
    auto installed = update["mod_installed"].asString().unwrapOr("");
    if (installed.empty() || installed == m_updateNoted) return;
    if (installed == Mod::get()->getVersion().toVString()) return;
    m_updateNoted = installed;
    auto msg = fmt::format("Build Assistant {} was installed. Restart Geometry Dash to use it.", installed);
    this->addLine(ChatLine::Kind::Info, msg);
    Notification::create(msg, NotificationIcon::Info, 6.f)->show();
    this->notify();
}

void Session::sendCatalog() {
    auto req = this->request();
    req.bodyJSON(bridge::objectCatalog());
    req.timeout(asp::Duration::fromSecs(15));
    m_miscTask.spawn(req.post(this->url("/catalog")), [](web::WebResponse res) {
        if (!res.ok()) log::warn("Couldn't send the object catalog to the helper (HTTP {})", res.code());
    });
}

void Session::onEditorOpened(LevelEditorLayer* lel) {
    ++s_editorGeneration;
    // uids from the previous editor session are meaningless now
    m_undo.clear();
    m_workArea.reset();
    if (m_busy) this->cancel();

    std::string level = lel && lel->m_level ? std::string(lel->m_level->m_levelName) : std::string();
    bool talked = std::any_of(m_lines.begin(), m_lines.end(), [](ChatLine const& l) { return l.kind == ChatLine::Kind::User; });
    if (talked && !m_chatLevel.empty() && level != m_chatLevel) {
        this->addLine(ChatLine::Kind::Info,
            "This is a different level than the one this chat was about. Press New if you want Claude to start fresh.");
    }
    m_chatLevel = level;
    this->checkStatus();
}

bool Session::jobEditorOpen() const {
    auto lel = LevelEditorLayer::get();
    return lel && lel->m_editorUI && lel == m_ctx.editor && m_jobGeneration == s_editorGeneration;
}

void Session::addAttachment(Attachment a) {
    if (m_attachments.size() >= MAX_ATTACHMENTS) return;
    m_attachments.push_back(std::move(a));
    this->notify();
}

void Session::clearAttachments() {
    m_attachments.clear();
    this->notify();
}

void Session::send(std::string message) {
    while (!message.empty() && (message.back() == ' ' || message.back() == '\n')) message.pop_back();
    while (!message.empty() && (message.front() == ' ' || message.front() == '\n')) message.erase(message.begin());
    if ((message.empty() && m_attachments.empty()) || m_busy) return;

    auto lel = LevelEditorLayer::get();
    if (!lel || !lel->m_editorUI) {
        this->addLine(ChatLine::Kind::Error, "Open a level in the editor first.");
        this->notify();
        return;
    }

    auto attachments = std::move(m_attachments);
    m_attachments.clear();
    std::string shown = message;
    if (!attachments.empty()) {
        std::string names;
        for (auto const& a : attachments) {
            if (!names.empty()) names += ", ";
            names += a.name;
        }
        shown += (shown.empty() ? "" : "\n") + fmt::format("[attached: {}]", names);
    }
    this->addLine(ChatLine::Kind::User, shown);
    m_busy = true;
    m_progressStart = m_lines.size();
    {
        auto effort = Mod::get()->getSettingValue<std::string>("effort");
        this->addLine(ChatLine::Kind::Progress, effort == "Default" || effort.empty()
            ? std::string("Sending to Claude...")
            : fmt::format("Sending to Claude (effort: {})...", effort));
    }

    m_record = live::ChangeRecord{};
    m_ctx = live::Context{};
    m_ctx.editor = lel;
    m_ctx.editorLayer = lel->m_currentLayer;
    m_ctx.onRemap = [this](std::map<int, int> const& remap) { this->applyRemap(remap); };
    m_jobGeneration = s_editorGeneration;
    m_cancelSent = false;
    m_deferred.reset();
    m_deferNoted = false;
    m_jobLabel = message.empty() ? std::string("(image)") : message;
    if (m_jobLabel.size() > 40) m_jobLabel = m_jobLabel.substr(0, 37) + "...";

    auto body = matjson::Value::object();
    body["message"] = message;
    body["tools"] = ToolStore::get().toJson();
    body["model"] = Mod::get()->getSettingValue<std::string>("model");
    body["max_new"] = Mod::get()->getSettingValue<int64_t>("max-new-objects");
    {
        auto effort = Mod::get()->getSettingValue<std::string>("effort");
        static std::unordered_map<std::string, std::string> const EFFORT = {
            {"Low", "low"}, {"Medium", "medium"}, {"High", "high"}, {"Extra high", "xhigh"}, {"Max", "max"},
        };
        if (auto it = EFFORT.find(effort); it != EFFORT.end()) body["effort"] = it->second;
    }
    auto saved = attachments; // put back if the helper can't be reached
    if (!attachments.empty()) {
        std::vector<matjson::Value> list;
        for (auto& a : attachments) {
            auto o = matjson::Value::object();
            o["name"] = a.name;
            o["data"] = std::move(a.data);
            list.push_back(std::move(o));
        }
        body["attachments"] = matjson::Value(std::move(list));
    }

    auto req = this->request();
    req.bodyJSON(body);
    req.timeout(asp::Duration::fromSecs(90));
    auto u = this->url("/chat");
    m_chatTask.spawn(req.post(u), [this, u, saved = std::move(saved)](web::WebResponse res) mutable {
        if (!res.ok()) {
            if (res.code() < 100) {
                m_connected = false;
                m_status = "Helper not running";
            }
            if (m_attachments.empty() && !saved.empty() && res.code() != 400) m_attachments = std::move(saved);
            this->fail(connectionError(res, u));
            return;
        }
        m_connected = true;
        m_status = "Connected";
        auto json = res.json().unwrapOr(matjson::Value::object());
        m_jobId = json["job"].asString().unwrapOr("");
        m_since = 0;
        m_pollErrors = 0;
        if (m_jobId.empty()) {
            this->fail("The helper didn't start a job.");
            return;
        }
        this->poll();
    });
    this->notify();
}

void Session::poll() {
    auto req = this->request();
    req.timeout(asp::Duration::fromSecs(60));
    auto u = this->url(fmt::format("/job?id={}&since={}&wait=20", m_jobId, m_since));
    m_pollTask.spawn(req.get(u), [this, u](web::WebResponse res) {
        if (!res.ok()) {
            if (res.code() < 100 && ++m_pollErrors <= 3) {
                this->poll();
                return;
            }
            this->fail(connectionError(res, u));
            return;
        }
        m_pollErrors = 0;
        auto json = res.json().unwrapOr(matjson::Value::object());
        for (auto const& e : json["events"]) {
            auto kind = e["kind"].asString().unwrapOr("");
            auto text = e["text"].asString().unwrapOr("");
            if (text.empty()) continue;
            if (kind == "error") this->addLine(ChatLine::Kind::Error, text);
            else if (kind == "tool") this->addLine(ChatLine::Kind::Progress, "- " + text);
            else this->addLine(ChatLine::Kind::Progress, text);
        }
        m_since = static_cast<size_t>(json["next"].asInt().unwrapOr(static_cast<intmax_t>(m_since)));
        auto state = json["state"].asString().unwrapOr("error");
        if (state != "running") {
            this->finish(json);
            return;
        }
        if (!this->jobEditorOpen() && !m_cancelSent) {
            // the editor was closed while Claude was working
            m_cancelSent = true;
            this->cancel();
        }
        this->notify();
        auto const& commands = json["commands"];
        if (commands.isArray() && commands.size() > 0) {
            this->runCommands(commands);
        }
        else {
            this->poll();
        }
    });
}

static bool playtesting() {
    auto lel = LevelEditorLayer::get();
    return lel && lel->m_playbackMode != PlaybackMode::Not;
}

// While the user playtests, Claude's commands wait (up to ~40 s) so the level
// isn't changed under the running playtest; then they run as normal.
void Session::runCommands(matjson::Value const& commands) {
    if (this->jobEditorOpen() && playtesting()) {
        m_deferred = commands;
        m_deferStart = std::chrono::steady_clock::now();
        m_quietFrames = 0;
        if (!m_deferNoted) {
            m_deferNoted = true;
            this->addLine(ChatLine::Kind::Progress, "Claude is waiting for you to stop playtesting...");
            this->notify();
        }
        this->waitForPlaytest();
        return;
    }
    this->executeCommands(commands);
}

void Session::waitForPlaytest() {
    geode::queueInMainThread([this, jobId = m_jobId] {
        if (!m_busy || m_jobId != jobId || !m_deferred) return;
        bool playing = this->jobEditorOpen() && playtesting();
        bool tooLong = std::chrono::steady_clock::now() - m_deferStart > std::chrono::seconds(40);
        m_quietFrames = playing ? 0 : m_quietFrames + 1;
        // a few quiet frames so GD is done restoring the level after the playtest
        if (!tooLong && (playing || m_quietFrames < 3)) {
            this->waitForPlaytest();
            return;
        }
        auto cmds = std::move(*m_deferred);
        m_deferred.reset();
        m_deferNoted = false;
        this->executeCommands(cmds); // if still playtesting, these report it to Claude
    });
}

void Session::executeCommands(matjson::Value const& commands) {
    bool editorOpen = this->jobEditorOpen();
    live::Context ctx = m_ctx;
    if (!editorOpen) ctx.editor = nullptr; // makes every command fail with "editor closed"

    std::vector<matjson::Value> results;
    for (auto const& c : commands) {
        auto id = c["id"].asString().unwrapOr("");
        auto type = c["type"].asString().unwrapOr("");
        matjson::Value result;
        try {
            result = live::execute(type, c["args"], m_record, ctx);
        }
        catch (std::exception const& e) {
            result = matjson::Value::object();
            result["error"] = fmt::format("the game hit an error running {}: {}", type, e.what());
        }
        auto r = matjson::Value::object();
        r["id"] = id;
        r["result"] = std::move(result);
        results.push_back(std::move(r));
    }
    if (m_record.hasArea) m_workArea = m_record.area;

    auto body = matjson::Value::object();
    body["job"] = m_jobId;
    body["results"] = matjson::Value(std::move(results));
    auto req = this->request();
    req.bodyJSON(body);
    req.timeout(asp::Duration::fromSecs(60));
    m_cmdTask.spawn(req.post(this->url("/command")), [this](web::WebResponse res) {
        if (!res.ok()) log::warn("Couldn't send command results to the helper (HTTP {})", res.code());
        // keep listening either way; poll() reports a dead helper
        if (m_busy) this->poll();
    });
    if (!editorOpen && !m_cancelSent) {
        m_cancelSent = true;
        this->cancel();
    }
}

void Session::dropProgress() {
    std::vector<ChatLine> kept;
    kept.reserve(m_lines.size());
    for (size_t i = 0; i < m_lines.size(); ++i) {
        if (i >= m_progressStart && m_lines[i].kind == ChatLine::Kind::Progress) continue;
        kept.push_back(std::move(m_lines[i]));
    }
    m_lines = std::move(kept);
    m_progressStart = m_lines.size();
}

void Session::applyRemap(std::map<int, int> const& remap) {
    for (auto& e : m_undo) live::remapRecord(e.record, remap);
}

// Moves what Claude changed during this message onto the "Undo Claude" stack.
void Session::keepRecord() {
    if (m_record.empty()) return;
    if (m_jobGeneration != s_editorGeneration) {
        m_record = live::ChangeRecord{};
        return;
    }
    m_undo.push_back({std::move(m_record), m_jobLabel});
    m_record = live::ChangeRecord{};
    if (m_undo.size() > MAX_UNDO) m_undo.erase(m_undo.begin());
}

void Session::fail(std::string message) {
    m_busy = false;
    m_pollTask.cancel();
    m_cmdTask.cancel();
    this->dropProgress();
    bool changed = !m_record.empty();
    this->keepRecord();
    this->addLine(ChatLine::Kind::Error, std::move(message));
    if (changed) this->addLine(ChatLine::Kind::Info, "Claude's changes so far are still in the level (Undo Claude removes them).");
    this->notify();
}

static std::string countText(int n, char const* what) {
    return fmt::format("{} {}", n, what);
}

void Session::finish(matjson::Value const& job) {
    m_busy = false;
    // Drop the live progress lines; keep the conversation tidy.
    this->dropProgress();
    auto state = job["state"].asString().unwrapOr("error");
    auto const& result = job["result"];
    if (state == "done") {
        this->showResult(result);
    }
    else if (state == "cancelled") {
        this->addLine(ChatLine::Kind::Info, "Stopped.");
    }
    else {
        this->addLine(ChatLine::Kind::Error, result["error"].asString().unwrapOr("Something went wrong in the helper."));
    }

    // What changed in the level
    if (!m_record.empty()) {
        auto const& sum = result["summary"];
        std::vector<std::string> parts;
        if (sum.isObject()) {
            int added = static_cast<int>(sum["added"].asInt().unwrapOr(0));
            int modified = static_cast<int>(sum["modified"].asInt().unwrapOr(0));
            int deleted = static_cast<int>(sum["deleted"].asInt().unwrapOr(0));
            int colors = static_cast<int>(sum["colors"].asInt().unwrapOr(0));
            if (added) parts.push_back(countText(added, "added"));
            if (modified) parts.push_back(countText(modified, "changed"));
            if (deleted) parts.push_back(countText(deleted, "deleted"));
            if (colors) parts.push_back(countText(colors, colors == 1 ? "color channel" : "color channels"));
        }
        if (parts.empty()) {
            parts.push_back(countText(static_cast<int>(m_record.created.size()), "objects placed"));
            if (!m_record.removed.empty()) parts.push_back(countText(static_cast<int>(m_record.removed.size()), "of yours replaced or removed"));
            if (!m_record.colors.empty()) parts.push_back(countText(static_cast<int>(m_record.colors.size()), "colors"));
        }
        std::string list;
        for (auto const& p : parts) {
            if (!list.empty()) list += ", ";
            list += p;
        }
        this->addLine(ChatLine::Kind::Info, "Level: " + list + ". \"Undo Claude\" reverts this reply.");
    }
    this->keepRecord();

    if (auto const& wa = result["work_area"]; wa.isObject()) {
        float minX = static_cast<float>(wa["min_x"].asDouble().unwrapOr(0)), maxX = static_cast<float>(wa["max_x"].asDouble().unwrapOr(0));
        float minY = static_cast<float>(wa["min_y"].asDouble().unwrapOr(0)), maxY = static_cast<float>(wa["max_y"].asDouble().unwrapOr(0));
        m_workArea = CCRect(minX, minY, std::max(0.f, maxX - minX), std::max(0.f, maxY - minY));
    }

    if (!m_listener) {
        Notification::create(
            state == "done" ? "Claude is done (open the chat to read it)" : "Claude couldn't finish",
            state == "done" ? NotificationIcon::Success : NotificationIcon::Error
        )->show();
    }
    this->notify();
    // Claude may have published a mod update meanwhile: ask about installs/rollbacks
    this->checkStatus();
}

void Session::fetchVersions(geode::Function<void(matjson::Value)> cb) {
    auto req = this->request();
    req.timeout(asp::Duration::fromSecs(10));
    m_versionsTask.spawn(req.get(this->url("/versions")), [cb = std::move(cb)](web::WebResponse res) mutable {
        if (!res.ok()) {
            cb(matjson::makeObject({{"error", res.code() == 404 ? "Update the helper to see versions."
                                                                : "Can't reach the helper (is it running?)"}}));
            return;
        }
        cb(res.json().unwrapOr(matjson::Value::object()));
    });
}

void Session::restoreVersion(std::string const& file) {
    auto req = this->request();
    req.bodyJSON(matjson::makeObject({{"file", file}, {"reason", "restored by you"}}));
    req.timeout(asp::Duration::fromSecs(20));
    m_versionsTask.spawn(req.post(this->url("/rollback")), [this](web::WebResponse res) {
        auto json = res.json().unwrapOr(matjson::Value::object());
        if (!res.ok()) {
            Notification::create("Couldn't restore: " + json["error"].asString().unwrapOr("the helper didn't answer"),
                                 NotificationIcon::Error)->show();
            return;
        }
        this->checkStatus(); // shows "Restored ... Restart Geometry Dash"
    });
}

void Session::resumeUpdates() {
    auto req = this->request();
    req.bodyString("{}");
    req.timeout(asp::Duration::fromSecs(10));
    m_versionsTask.spawn(req.post(this->url("/resume")), [](web::WebResponse res) {
        Notification::create(res.ok() ? "Skipped builds may be installed again" : "Couldn't reach the helper",
                             res.ok() ? NotificationIcon::Success : NotificationIcon::Error)->show();
    });
}

void Session::showResult(matjson::Value const& result) {
    auto reply = result["reply"].asString().unwrapOr("");
    if (!reply.empty()) this->addLine(ChatLine::Kind::Claude, reply);

    // Tools
    bool toolsChanged = false;
    std::vector<std::string> newTools;
    for (auto const& t : result["tools"]["upsert"]) {
        auto err = ToolStore::get().upsert(t);
        if (err.empty()) {
            toolsChanged = true;
            newTools.push_back(t["label"].asString().unwrapOr(t["name"].asString().unwrapOr("?")));
        }
        else {
            this->addLine(ChatLine::Kind::Error, "Couldn't save a tool: " + err);
        }
    }
    for (auto const& id : result["tools"]["delete"]) {
        if (ToolStore::get().remove(id.asString().unwrapOr(""))) toolsChanged = true;
    }
    if (toolsChanged) refreshEditorToolButtons();
    if (!newTools.empty()) {
        std::string list;
        for (auto const& n : newTools) {
            if (!list.empty()) list += ", ";
            list += n;
        }
        this->addLine(ChatLine::Kind::Info, fmt::format("Tool{} saved: {}", newTools.size() == 1 ? "" : "s", list));
    }

    // Selection Claude asked for: only if the user isn't in the middle of something.
    auto const& select = result["select"];
    if (select.isArray() && select.size() > 0 && Mod::get()->getSettingValue<bool>("select-results") && this->jobEditorOpen()) {
        auto lel = LevelEditorLayer::get();
        auto ui = lel->m_editorUI;
        auto sel = ui->getSelectedObjects();
        bool userHasSelection = sel && sel->count() > 0;
        if (!userHasSelection && lel->m_playbackMode == PlaybackMode::Not && lel->m_objects) {
            std::unordered_set<int> want;
            for (auto const& u : select) want.insert(static_cast<int>(u.asInt().unwrapOr(-1)));
            auto arr = CCArray::create();
            for (auto obj : CCArrayExt<GameObject*>(lel->m_objects)) {
                if (want.contains(obj->m_uniqueID)) arr->addObject(obj);
            }
            if (arr->count() == 1) ui->selectObject(static_cast<GameObject*>(arr->objectAtIndex(0)), true);
            else if (arr->count() > 1) ui->selectObjects(arr, true);
            if (arr->count() > 0) ui->updateButtons();
        }
    }
}

void Session::undoLast() {
    if (!this->canUndo()) return;
    auto lel = LevelEditorLayer::get();
    if (!lel || !lel->m_editorUI) return;
    if (lel->m_playbackMode != PlaybackMode::Not) {
        this->addLine(ChatLine::Kind::Error, "Stop the playtest first, then undo.");
        this->notify();
        return;
    }
    auto entry = std::move(m_undo.back());
    m_undo.pop_back();
    std::map<int, int> remap;
    auto res = live::revert(entry.record, lel, &remap);
    this->applyRemap(remap);
    int removed = static_cast<int>(res["removed_new"].asInt().unwrapOr(0));
    int restored = static_cast<int>(res["restored"].asInt().unwrapOr(0));
    int colors = static_cast<int>(res["colors"].asInt().unwrapOr(0));
    std::string detail = fmt::format("removed {} of its objects, put back {} of yours", removed, restored);
    if (colors) detail += fmt::format(", reset {} color{}", colors, colors == 1 ? "" : "s");
    this->addLine(ChatLine::Kind::Info, fmt::format("Undid Claude's reply to \"{}\": {}.", entry.label, detail));
    if (m_undo.empty()) m_workArea.reset();
    else if (m_undo.back().record.hasArea) m_workArea = m_undo.back().record.area;
    this->notify();
}

void Session::goToWork() {
    if (!m_workArea) return;
    auto lel = LevelEditorLayer::get();
    if (!lel || !lel->m_editorUI) return;
    bridge::focusCamera(lel, {m_workArea->getMidX(), m_workArea->getMidY()});
}

void Session::cancel() {
    if (!m_busy) return;
    this->addLine(ChatLine::Kind::Progress, "Stopping...");
    if (m_deferred) {
        // we were holding commands for a playtest; drop them and go back to listening
        m_deferred.reset();
        m_deferNoted = false;
        this->poll();
    }
    auto req = this->request();
    req.bodyString("{}");
    req.timeout(asp::Duration::fromSecs(5));
    m_miscTask.spawn(req.post(this->url("/cancel")), [this](web::WebResponse res) {
        if (!res.ok() && m_busy) {
            // The helper is gone; stop waiting for it.
            this->fail("Stopped (the helper didn't respond).");
        }
    });
    this->notify();
}

void Session::newChat() {
    if (m_busy) {
        m_pollTask.cancel();
        m_chatTask.cancel();
        m_cmdTask.cancel();
        m_busy = false;
        this->keepRecord();
    }
    m_lines.clear();
    m_progressStart = 0;
    auto req = this->request();
    req.bodyString("{}");
    req.timeout(asp::Duration::fromSecs(5));
    m_miscTask.spawn(req.post(this->url("/reset")), [this](web::WebResponse res) {
        if (!res.ok()) {
            m_connected = false;
            m_status = "Helper not running";
            this->notify();
        }
    });
    this->addLine(ChatLine::Kind::Info,
        "New conversation. Claude won't remember earlier messages or images (Undo Claude still works).");
    this->notify();
}

} // namespace cgd
