#pragma once

// Talks to the helper app, runs the commands Claude sends while it works, and
// keeps the chat history + "Undo Claude" history for the game session.

#include "LevelBridge.hpp"
#include "LiveOps.hpp"

#include <Geode/utils/async.hpp>
#include <Geode/utils/web.hpp>

#include <chrono>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace cgd {

struct ChatLine {
    enum class Kind { User, Claude, Progress, Info, Error };
    Kind kind;
    std::string text;
};

// A reference image attached to the next message.
struct Attachment {
    std::string name;
    std::string data; // base64
};

class Session {
public:
    static Session& get();

    std::vector<ChatLine> const& lines() const { return m_lines; }
    bool busy() const { return m_busy; }
    bool connected() const { return m_connected; }
    std::string const& status() const { return m_status; }

    // Sends a message (with any images attached via addAttachment).
    void send(std::string message);

    // Reference images waiting to go with the next message.
    std::vector<Attachment> const& attachments() const { return m_attachments; }
    void addAttachment(Attachment a);
    void clearAttachments();
    static constexpr size_t MAX_ATTACHMENTS = 4;
    void cancel();
    void newChat();
    void checkStatus();

    // "Undo Claude": reverts Claude's most recent reply (not part of GD's undo).
    bool canUndo() const { return !m_busy && !m_undo.empty(); }
    size_t undoCount() const { return m_undo.size(); }
    void undoLast();

    // "Go to": moves the camera to where Claude last worked.
    bool hasWorkArea() const { return m_workArea.has_value(); }
    void goToWork();

    // Mod backups kept by the helper (Tools > Versions).
    void fetchVersions(geode::Function<void(matjson::Value)> cb);
    void restoreVersion(std::string const& file);
    void resumeUpdates();

    // Called by the editor hooks.
    void onEditorOpened(LevelEditorLayer* lel);

    // The chat popup registers itself to be told when something changes.
    void setListener(void* owner, std::function<void()> cb);
    void clearListener(void* owner);

    void addLine(ChatLine::Kind kind, std::string text);

private:
    Session() = default;

    struct UndoEntry {
        live::ChangeRecord record;
        std::string label;
    };

    std::string url(std::string_view path) const;
    geode::utils::web::WebRequest request() const;
    void poll();
    void runCommands(matjson::Value const& commands);
    void executeCommands(matjson::Value const& commands);
    void waitForPlaytest();
    void finish(matjson::Value const& job);
    void fail(std::string message);
    void showResult(matjson::Value const& result);
    void keepRecord();
    void applyRemap(std::map<int, int> const& remap);
    bool jobEditorOpen() const;
    void notify();
    void sendCatalog();
    void sayHello();
    void noteUpdate(matjson::Value const& update);
    void dropProgress();

    std::vector<ChatLine> m_lines;
    std::vector<Attachment> m_attachments;
    size_t m_progressStart = 0;
    bool m_busy = false;
    bool m_connected = false;
    std::string m_status = "Checking helper...";
    std::string m_jobId;
    std::string m_jobLabel;
    std::string m_chatLevel; // name of the level the chat was last used in
    size_t m_since = 0;
    int m_pollErrors = 0;

    // the message being worked on
    live::ChangeRecord m_record;
    live::Context m_ctx;
    int m_jobGeneration = -1;
    bool m_cancelSent = false;

    // commands held back while the user playtests
    std::optional<matjson::Value> m_deferred;
    std::chrono::steady_clock::time_point m_deferStart;
    int m_quietFrames = 0;
    bool m_deferNoted = false;

    std::vector<UndoEntry> m_undo;
    std::optional<cocos2d::CCRect> m_workArea;

    void* m_listenerOwner = nullptr;
    std::function<void()> m_listener;

    geode::async::TaskHolder<geode::utils::web::WebResponse> m_statusTask;
    geode::async::TaskHolder<geode::utils::web::WebResponse> m_chatTask;
    geode::async::TaskHolder<geode::utils::web::WebResponse> m_pollTask;
    geode::async::TaskHolder<geode::utils::web::WebResponse> m_cmdTask;
    geode::async::TaskHolder<geode::utils::web::WebResponse> m_miscTask;
    geode::async::TaskHolder<geode::utils::web::WebResponse> m_helloTask;
    geode::async::TaskHolder<geode::utils::web::WebResponse> m_versionsTask;
    bool m_helloSent = false;
    intmax_t m_rollbackNoted = 0;
    std::string m_updateNoted;
};

// Re-creates the tool buttons in the open editor (defined in main.cpp).
void refreshEditorToolButtons();

} // namespace cgd
