#include "TextUtil.hpp"

#include <vector>

using namespace geode::prelude;

namespace cgd {

namespace {

// Measures strings in a given font (unscaled width).
class Measurer {
public:
    explicit Measurer(char const* font) : m_label(CCLabelBMFont::create("", font)) {}

    float width(std::string const& s) {
        if (s.empty()) return 0.f;
        m_label->setString(s.c_str());
        return m_label->getContentSize().width;
    }

    float lineHeight() {
        m_label->setString("Ay");
        return m_label->getContentSize().height;
    }

private:
    Ref<CCLabelBMFont> m_label;
};

std::vector<std::string> splitParagraphs(std::string const& text) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : text) {
        if (c == '\n') {
            out.push_back(cur);
            cur.clear();
        }
        else {
            cur += c;
        }
    }
    out.push_back(cur);
    return out;
}

// Greedy word wrap; words longer than a line are broken by character.
void wrapParagraph(std::string const& para, float maxW, Measurer& m, std::vector<std::string>& lines) {
    std::vector<std::string> words;
    std::string w;
    for (char c : para) {
        if (c == ' ') {
            if (!w.empty()) words.push_back(w);
            w.clear();
        }
        else {
            w += c;
        }
    }
    if (!w.empty()) words.push_back(w);
    if (words.empty()) {
        lines.push_back("");
        return;
    }

    std::string current;
    for (auto const& word : words) {
        std::string candidate = current.empty() ? word : current + " " + word;
        if (m.width(candidate) <= maxW) {
            current = candidate;
            continue;
        }
        if (!current.empty()) lines.push_back(current);
        current = word;
        while (m.width(current) > maxW && current.size() > 1) {
            size_t fit = 1;
            while (fit < current.size() && m.width(current.substr(0, fit + 1)) <= maxW) ++fit;
            lines.push_back(current.substr(0, fit));
            current = current.substr(fit);
        }
    }
    lines.push_back(current);
}

} // namespace

CCNode* wrappedText(std::string const& text, char const* font, float scale, float width, ccColor3B color) {
    Measurer m(font);
    float maxW = width / scale; // in unscaled font units
    std::vector<std::string> lines;
    for (auto const& para : splitParagraphs(text)) wrapParagraph(para, maxW, m, lines);
    // Drop trailing blank lines and collapse runs of blank lines.
    while (!lines.empty() && lines.back().empty()) lines.pop_back();
    std::vector<std::string> tidy;
    for (auto& l : lines) {
        if (l.empty() && !tidy.empty() && tidy.back().empty()) continue;
        tidy.push_back(std::move(l));
    }

    float lineH = m.lineHeight() * scale;
    float blankH = lineH * .5f;
    float spacing = 1.f;
    float height = 0.f;
    for (size_t i = 0; i < tidy.size(); ++i) {
        height += tidy[i].empty() ? blankH : lineH;
        if (i + 1 < tidy.size()) height += spacing;
    }

    auto node = CCNode::create();
    node->setAnchorPoint({0.f, 1.f});
    node->setContentSize({width, height});
    float y = height;
    for (auto const& l : tidy) {
        if (l.empty()) {
            y -= blankH + spacing;
            continue;
        }
        auto label = CCLabelBMFont::create(l.c_str(), font);
        label->setScale(scale);
        label->setAnchorPoint({0.f, 1.f});
        label->setPosition({0.f, y});
        label->setColor(color);
        node->addChild(label);
        y -= lineH + spacing;
    }
    return node;
}

void fitLabel(CCLabelBMFont* label, std::string const& text, float maxScale, float maxWidth) {
    label->setString(text.c_str());
    float w = label->getContentSize().width;
    if (w <= 0.f) {
        label->setScale(maxScale);
        return;
    }
    float minScale = maxScale * .5f;
    float scale = std::min(maxScale, maxWidth / w);
    if (scale >= minScale) {
        label->setScale(scale);
        return;
    }
    // Still too long at the smallest size: cut it.
    label->setScale(minScale);
    std::string s = text;
    while (s.size() > 1) {
        s.pop_back();
        label->setString((s + "...").c_str());
        if (label->getContentSize().width * minScale <= maxWidth) return;
    }
}

CCLabelBMFont* fittedLabel(std::string const& text, char const* font, float maxScale, float maxWidth) {
    auto label = CCLabelBMFont::create("", font);
    fitLabel(label, text, maxScale, maxWidth);
    return label;
}

} // namespace cgd
