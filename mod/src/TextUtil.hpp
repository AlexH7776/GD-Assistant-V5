#pragma once

// Text helpers built only on plain cocos2d CCLabelBMFont, with our own word
// wrapping and fitting. (The built-in wrap/limit helpers didn't keep text
// inside its box in-game.)

#include <Geode/Geode.hpp>

#include <string>

namespace cgd {

// A block of word-wrapped text, at most `width` wide (in points).
// The returned node is anchored at its top-left corner; its content size is
// (width, total height).
cocos2d::CCNode* wrappedText(
    std::string const& text, char const* font, float scale, float width, cocos2d::ccColor3B color
);

// One line of text that never exceeds `maxWidth`: shrinks down to half of
// `maxScale`, then cuts the end off with "...".
cocos2d::CCLabelBMFont* fittedLabel(std::string const& text, char const* font, float maxScale, float maxWidth);

// Same, for an existing label (e.g. after setString).
void fitLabel(cocos2d::CCLabelBMFont* label, std::string const& text, float maxScale, float maxWidth);

} // namespace cgd
