#include "ChatPopup.hpp"

#include "Session.hpp"
#include "TextUtil.hpp"
#include "ToolsUI.hpp"

#include <Geode/binding/ButtonSprite.hpp>
#include <Geode/binding/CCMenuItemSpriteExtra.hpp>
#include <Geode/utils/base64.hpp>
#include <Geode/utils/file.hpp>

#include <cctype>

using namespace geode::prelude;

namespace cgd {

static constexpr float POPUP_W = 440.f;
static constexpr float POPUP_H = 312.f;
static constexpr float LIST_X = 12.f;
static constexpr float LIST_Y = 86.f;
static constexpr float LIST_W = 416.f;
static constexpr float LIST_H = 188.f;
static constexpr float ROW_Y = 71.f;    // Effort / attachments / Go to / Undo
static constexpr float INPUT_Y = 33.f;
static constexpr float INPUT_H = 46.f;  // two lines; longer messages scroll instead of shrinking
static constexpr float INPUT_X = 76.f;  // left edge of the text box
static constexpr float INPUT_W = POPUP_W - INPUT_X - 96.f;
static constexpr size_t MAX_IMAGE_BYTES = 20 * 1024 * 1024;

std::string displayText(std::string const& in) {
    static constexpr std::pair<char const*, char const*> REPL[] = {
        {"\xE2\x80\x98", "'"}, {"\xE2\x80\x99", "'"}, {"\xE2\x80\x9C", "\""}, {"\xE2\x80\x9D", "\""},
        {"\xE2\x80\x94", " - "}, {"\xE2\x80\x93", "-"}, {"\xE2\x80\xA6", "..."}, {"\xE2\x80\xA2", "-"},
        {"\xC2\xA0", " "}, {"\xE2\x86\x92", "->"}, {"\xC3\x97", "x"}, {"\xE2\x9C\x93", "ok"},
        {"**", ""}, {"__", ""}, {"`", "'"},
    };
    std::string s = in;
    for (auto const& [from, to] : REPL) {
        std::string f = from;
        size_t pos = 0;
        while ((pos = s.find(f, pos)) != std::string::npos) {
            s.replace(pos, f.size(), to);
            pos += std::string_view(to).size();
        }
    }
    // Markdown headings -> plain lines
    std::string out;
    out.reserve(s.size());
    bool lineStart = true;
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (lineStart && c == '#') {
            while (i < s.size() && (s[i] == '#' || s[i] == ' ')) ++i;
            if (i >= s.size()) break;
            c = s[i];
        }
        // Drop remaining non-ASCII bytes the bitmap fonts can't draw.
        if (static_cast<unsigned char>(c) >= 0x80) {
            lineStart = false;
            continue;
        }
        if (c == '\r') continue;
        if (c == '\t') c = ' ';
        out += c;
        lineStart = c == '\n';
    }
    return out;
}

ChatPopup* ChatPopup::create() {
    auto ret = new ChatPopup();
    if (ret->initChat()) {
        ret->autorelease();
        return ret;
    }
    delete ret;
    return nullptr;
}

void ChatPopup::open() {
    if (auto p = ChatPopup::create()) p->show();
}

ChatPopup::~ChatPopup() {
    Session::get().clearListener(this);
}

static CCMenuItemSpriteExtra* smallButton(char const* text, char const* bg, float scale, geode::Function<void(CCMenuItemSpriteExtra*)> cb) {
    auto spr = ButtonSprite::create(text, "goldFont.fnt", bg, .8f);
    spr->setScale(scale);
    return CCMenuItemExt::createSpriteExtra(spr, std::move(cb));
}

bool ChatPopup::initChat() {
    if (!Popup::init(POPUP_W, POPUP_H)) return false;
    this->setTitle("Claude");

    // status (top right)
    m_statusLabel = CCLabelBMFont::create("", "chatFont.fnt");
    m_statusLabel->setAnchorPoint({1.f, .5f});
    m_statusLabel->setScale(.55f);
    m_statusLabel->setPosition({POPUP_W - 14.f, POPUP_H - 20.f});
    m_mainLayer->addChild(m_statusLabel, 5);

    // top-left buttons (next to the close button)
    auto newBtn = smallButton("New", "GJ_button_04.png", .5f, [](auto) {
        geode::createQuickPopup("New chat", "Start a new conversation? Claude will forget this chat.", "Cancel", "New chat",
            [](auto, bool yes) { if (yes) Session::get().newChat(); });
    });
    newBtn->setPosition({62.f, POPUP_H - 20.f});
    m_buttonMenu->addChild(newBtn);

    auto toolsBtn = smallButton("Tools", "GJ_button_04.png", .5f, [](auto) { ToolsPopup::open(); });
    toolsBtn->setPosition({112.f, POPUP_H - 20.f});
    m_buttonMenu->addChild(toolsBtn);

    // messages
    auto bg = NineSlice::create("square02b_001.png");
    bg->setColor({0, 0, 0});
    bg->setOpacity(90);
    bg->setContentSize({LIST_W, LIST_H});
    bg->setAnchorPoint({0.f, 0.f});
    bg->setPosition({LIST_X, LIST_Y});
    m_mainLayer->addChild(bg);

    m_scroll = ScrollLayer::create(CCSize(LIST_W - 8.f, LIST_H - 8.f));
    // Geode's ScrollLayer is center-anchored; position it by its bottom-left corner instead.
    m_scroll->setAnchorPoint({0.f, 0.f});
    m_scroll->setPosition({LIST_X + 4.f, LIST_Y + 4.f});
    m_mainLayer->addChild(m_scroll);

    // action row: attachments (left), Go to + Undo Claude (right)
    m_effortBtn = smallButton("Effort: Default", "GJ_button_04.png", .45f, [this](auto) { this->onEffort(); });
    m_effortBtn->setPosition({LIST_X + 48.f, ROW_Y});
    m_buttonMenu->addChild(m_effortBtn);

    m_clearAttachBtn = smallButton("x", "GJ_button_06.png", .45f, [](auto) { Session::get().clearAttachments(); });
    m_clearAttachBtn->setPosition({LIST_X + 108.f, ROW_Y});
    m_buttonMenu->addChild(m_clearAttachBtn);

    m_attachLabel = CCLabelBMFont::create("", "chatFont.fnt");
    m_attachLabel->setAnchorPoint({0.f, .5f});
    m_attachLabel->setPosition({LIST_X + 122.f, ROW_Y});
    m_attachLabel->setColor({200, 230, 255});
    m_mainLayer->addChild(m_attachLabel, 5);

    m_undoBtn = smallButton("Undo Claude", "GJ_button_04.png", .5f, [this](auto) { this->onUndo(); });
    m_undoBtn->setPosition({POPUP_W - 62.f, ROW_Y});
    m_buttonMenu->addChild(m_undoBtn);

    m_gotoBtn = smallButton("Go to", "GJ_button_04.png", .5f, [](auto) { Session::get().goToWork(); });
    m_gotoBtn->setPosition({POPUP_W - 146.f, ROW_Y});
    m_buttonMenu->addChild(m_gotoBtn);

    // input row: Image, text box, Send/Stop
    m_attachBtn = smallButton("Image", "GJ_button_05.png", .55f, [this](auto) { this->onAttach(); });
    m_attachBtn->setPosition({LIST_X + 30.f, INPUT_Y});
    m_buttonMenu->addChild(m_attachBtn);

    // Two wrapped lines at a fixed, readable size; longer text scrolls inside
    // the box instead of shrinking. Enter sends (a multiline box would insert a
    // line break, so a typed line break is turned into "send").
    m_input = TextInput::createMultiline({INPUT_W, INPUT_H}, "Ask Claude to build or change something...", "chatFont.fnt");
    m_input->setCommonFilter(CommonFilter::Text);
    m_input->setMaxCharCount(4000);
    m_input->setWrap(true);
    m_input->setOverflowMode(TextInput::OverflowMode::Clip);
    m_input->setPosition({INPUT_X + INPUT_W / 2.f, INPUT_Y});
    m_input->setCallback([this](std::string const& value) { this->onInputChanged(value); });
    m_mainLayer->addChild(m_input);

    m_sendBtn = smallButton("Send", "GJ_button_01.png", .75f, [this](auto) { this->onSend(); });
    m_sendBtn->setPosition({POPUP_W - 52.f, INPUT_Y});
    m_buttonMenu->addChild(m_sendBtn);

    m_stopBtn = smallButton("Stop", "GJ_button_06.png", .75f, [](auto) { Session::get().cancel(); });
    m_stopBtn->setPosition({POPUP_W - 52.f, INPUT_Y});
    m_buttonMenu->addChild(m_stopBtn);

    Session::get().setListener(this, [this] { this->refresh(); });
    Session::get().checkStatus();
    if (Session::get().lines().empty()) {
        Session::get().addLine(ChatLine::Kind::Info,
            "Hi! Tell me what to build or change, e.g. \"decorate x 3000-4500 like the attached image\", "
            "\"add a row of 5 spikes after the selected block\" or \"make me a tool that turns my selection into a "
            "staircase\". I can look at the level myself, so you can keep building elsewhere while I work.");
    }
    this->refresh();

    Ref<ChatPopup> self = this;
    geode::queueInMainThread([self] {
        if (self->getParent() && !Session::get().busy()) self->m_input->focus();
    });
    return true;
}

void ChatPopup::onInputChanged(std::string const& value) {
    std::string before = std::move(m_lastInput);
    m_lastInput = value;
    if (value.find('\n') == std::string::npos) return;
    // A single typed line break is Enter: send. Pasted line breaks become spaces.
    bool enter = value.size() == before.size() + 1;
    // Change the text after the input has finished handling the key.
    Loader::get()->queueInMainThread([self = Ref(this), enter] {
        if (!self->getParent()) return;
        std::string text = self->m_input->getString();
        if (enter) {
            if (auto nl = text.find('\n'); nl != std::string::npos) text.erase(nl, 1);
        }
        for (auto& c : text) {
            if (c == '\n' || c == '\r') c = ' ';
        }
        self->m_lastInput = text;
        self->m_input->setString(text);
        if (enter) self->onSend();
    });
}

void ChatPopup::onSend() {
    auto& s = Session::get();
    if (s.busy()) return;
    auto text = m_input->getString();
    if (text.find_first_not_of(" \n") == std::string::npos && s.attachments().empty()) return;
    m_input->setString("");
    m_lastInput.clear();
    s.send(text);
}

static std::string lowerExt(std::string_view name) {
    auto dot = name.rfind('.');
    if (dot == std::string_view::npos) return "";
    std::string ext(name.substr(dot + 1));
    for (auto& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext;
}

void ChatPopup::onAttach() {
    auto& s = Session::get();
    if (s.busy()) return;
    if (s.attachments().size() >= Session::MAX_ATTACHMENTS) {
        Notification::create(fmt::format("You can attach up to {} images per message", Session::MAX_ATTACHMENTS),
                             NotificationIcon::Warning)->show();
        return;
    }
    file::FilePickOptions opts;
    opts.filters.push_back({"Images", {"*.png", "*.jpg", "*.jpeg", "*.webp", "*.gif"}});
    m_pickTask.spawn(file::pick(file::PickMode::OpenFile, std::move(opts)), [](file::PickResult res) {
        if (res.isErr()) {
            Notification::create("Couldn't open the file picker: " + res.unwrapErr(), NotificationIcon::Error)->show();
            return;
        }
        auto picked = std::move(res).unwrap();
        if (!picked) return; // cancelled
        auto path = std::move(*picked);
        auto fname = path.filename();
        std::string name = fname ? std::string(fname->view()) : std::string("image");
        auto ext = lowerExt(name);
        if (ext != "png" && ext != "jpg" && ext != "jpeg" && ext != "webp" && ext != "gif") {
            Notification::create("Pick a PNG, JPG, WEBP or GIF image", NotificationIcon::Error)->show();
            return;
        }
        auto bytes = utils::file::readBinary(path);
        if (!bytes) {
            Notification::create("Couldn't read that image", NotificationIcon::Error)->show();
            return;
        }
        auto const& data = bytes.unwrap();
        if (data.empty() || data.size() > MAX_IMAGE_BYTES) {
            Notification::create("That image is too big (max 20 MB)", NotificationIcon::Error)->show();
            return;
        }
        Attachment a;
        a.name = name;
        a.data = utils::base64::encode(std::span<std::uint8_t const>(data.data(), data.size()), utils::base64::Base64Variant::Normal);
        Session::get().addAttachment(std::move(a));
    });
}

// ---------------------------------------------------------------------------
// Effort picker. Changes the mod's "Effort" setting, so the choice sticks for
// the next messages until it's changed again (here or in the mod settings).

namespace {
struct EffortLevel {
    char const* name;
    char const* blurb;
};
constexpr EffortLevel EFFORTS[] = {
    {"Default", "Claude Code's normal amount of effort."},
    {"Low", "Quick: does what you asked with little checking."},
    {"Medium", "Looks before and after and fixes obvious problems."},
    {"High", "Careful: checks its work and fixes what's off."},
    {"Extra high", "Plans, builds in passes and checks each one."},
    {"Max", "Keeps polishing until it can't improve it. Slowest, uses the most of your plan."},
};
constexpr float EFFORT_W = 330.f;
constexpr float EFFORT_H = 236.f;

class EffortPopup : public geode::Popup {
    geode::Function<void()> m_onPick;

    bool initEffort(geode::Function<void()> onPick) {
        if (!Popup::init(EFFORT_W, EFFORT_H)) return false;
        m_onPick = std::move(onPick);
        this->setTitle("Effort");
        auto current = Mod::get()->getSettingValue<std::string>("effort");
        float y = EFFORT_H - 52.f;
        for (auto const& level : EFFORTS) {
            bool on = current == level.name;
            std::string name = level.name;
            auto btn = smallButton(level.name, on ? "GJ_button_01.png" : "GJ_button_04.png", .5f, [this, name](auto) {
                Mod::get()->setSettingValue<std::string>("effort", name);
                if (m_onPick) m_onPick();
                this->onClose(nullptr);
            });
            btn->setPosition({62.f, y});
            m_buttonMenu->addChild(btn);
            auto blurb = wrappedText(level.blurb, "chatFont.fnt", .45f, EFFORT_W - 130.f, on ? ccColor3B{150, 255, 150} : ccColor3B{235, 235, 235});
            blurb->setPosition({114.f, y + blurb->getContentHeight() / 2.f});
            m_mainLayer->addChild(blurb);
            y -= 30.f;
        }
        return true;
    }

public:
    static EffortPopup* create(geode::Function<void()> onPick) {
        auto p = new EffortPopup();
        if (p->initEffort(std::move(onPick))) {
            p->autorelease();
            return p;
        }
        delete p;
        return nullptr;
    }
};
} // namespace

void ChatPopup::onEffort() {
    if (auto p = EffortPopup::create([self = Ref(this)] { if (self->getParent()) self->refresh(); })) p->show();
}

void ChatPopup::onUndo() {
    auto& s = Session::get();
    if (!s.canUndo()) {
        if (s.busy()) Notification::create("Wait for Claude to finish (or press Stop) first", NotificationIcon::Info)->show();
        else Notification::create("Nothing of Claude's to undo", NotificationIcon::Info)->show();
        return;
    }
    geode::createQuickPopup(
        "Undo Claude",
        "Undo Claude's <cy>last reply</c>? This removes the objects it placed, puts back what it changed and resets "
        "its color changes. Your own edits stay.",
        "Cancel", "Undo",
        [](auto, bool yes) { if (yes) Session::get().undoLast(); }
    );
}

void ChatPopup::refresh() {
    auto& s = Session::get();
    bool busy = s.busy();
    m_sendBtn->setVisible(!busy);
    m_sendBtn->setEnabled(!busy);
    m_stopBtn->setVisible(busy);
    m_stopBtn->setEnabled(busy);
    m_input->setEnabled(!busy);

    auto dim = [](CCMenuItemSpriteExtra* btn, bool on) {
        if (auto spr = typeinfo_cast<CCRGBAProtocol*>(btn->getNormalImage())) {
            spr->setColor(on ? ccColor3B{255, 255, 255} : ccColor3B{120, 120, 120});
            spr->setOpacity(on ? 255 : 170);
        }
    };
    {
        auto effort = Mod::get()->getSettingValue<std::string>("effort");
        if (effort.empty()) effort = "Default";
        if (auto spr = typeinfo_cast<ButtonSprite*>(m_effortBtn->getNormalImage())) {
            spr->setString(("Effort: " + effort).c_str());
            m_effortBtn->setContentSize(spr->getScaledContentSize());
            spr->setPosition(m_effortBtn->getContentSize() / 2.f);
        }
        // keep the button's left edge in place; the attachment info follows it
        float w = m_effortBtn->getContentWidth();
        m_effortBtn->setPosition({LIST_X + 2.f + w / 2.f, ROW_Y});
        m_clearAttachBtn->setPosition({LIST_X + w + 16.f, ROW_Y});
        m_attachLabel->setPosition({LIST_X + w + 30.f, ROW_Y});
        m_attachMaxW = std::max(40.f, POPUP_W - 190.f - (LIST_X + w + 30.f));
    }
    dim(m_undoBtn, s.canUndo());
    dim(m_gotoBtn, s.hasWorkArea());
    dim(m_attachBtn, !busy && s.attachments().size() < Session::MAX_ATTACHMENTS);

    auto const& atts = s.attachments();
    m_clearAttachBtn->setVisible(!atts.empty());
    m_clearAttachBtn->setEnabled(!atts.empty());
    if (atts.empty()) {
        m_attachLabel->setString("");
    }
    else {
        std::string names;
        for (auto const& a : atts) {
            if (!names.empty()) names += ", ";
            names += a.name;
        }
        fitLabel(m_attachLabel, displayText(fmt::format("Image{}: {}", atts.size() == 1 ? "" : "s", names)), .5f, m_attachMaxW);
    }

    fitLabel(m_statusLabel, busy ? std::string("Claude is working...") : s.status(), .55f, 150.f);
    if (busy) m_statusLabel->setColor({255, 220, 120});
    else if (s.connected() && s.status() == "Connected") m_statusLabel->setColor({120, 255, 120});
    else m_statusLabel->setColor({255, 120, 120});

    // rebuild the message list
    auto content = m_scroll->m_contentLayer;
    content->removeAllChildren();
    auto const& lines = s.lines();
    size_t first = lines.size() > 120 ? lines.size() - 120 : 0;
    float width = LIST_W - 16.f;
    float gap = 5.f;
    std::vector<std::pair<CCNode*, float>> nodes;
    float total = gap;
    for (size_t i = first; i < lines.size(); ++i) {
        auto const& line = lines[i];
        std::string text;
        ccColor3B color{255, 255, 255};
        float scale = .55f;
        switch (line.kind) {
            case ChatLine::Kind::User: text = "You: " + line.text; color = {255, 225, 140}; break;
            case ChatLine::Kind::Claude: text = line.text; color = {255, 255, 255}; break;
            case ChatLine::Kind::Progress: text = line.text; color = {160, 170, 190}; scale = .45f; break;
            case ChatLine::Kind::Info: text = line.text; color = {150, 210, 255}; scale = .48f; break;
            case ChatLine::Kind::Error: text = line.text; color = {255, 130, 120}; scale = .5f; break;
        }
        auto label = wrappedText(displayText(text), "chatFont.fnt", scale, width, color);
        float h = label->getContentSize().height;
        nodes.emplace_back(label, h);
        total += h + gap;
    }
    float viewH = m_scroll->getContentSize().height;
    float contentH = std::max(total, viewH);
    content->setContentSize({m_scroll->getContentSize().width, contentH});
    float y = contentH - gap;
    for (auto& [label, h] : nodes) {
        label->setPosition({4.f, y});
        content->addChild(label);
        y -= h + gap;
    }
    m_scroll->scrollToFromTop(1e9f);
}

} // namespace cgd
