#include "falcon/game/selector.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>

namespace falcon {

namespace {

std::string trimmed(std::string s) {
    while (!s.empty() && s.front() == ' ') s.erase(0, 1);
    while (!s.empty() && s.back() == ' ') s.pop_back();
    return s;
}

std::string unquoted(const std::string& s) {
    if (s.size() < 2 || (s.front() != '"' && s.front() != '\'') || s.back() != s.front()) return s;
    std::string out;
    for (std::size_t i = 1; i + 1 < s.size(); ++i) {
        if (s[i] == '\\' && i + 2 < s.size()) ++i;
        out += s[i];
    }
    return out;
}

// Cuts at the commas that are not inside [], {} or quotes.
std::vector<std::string> splitTop(const std::string& text) {
    std::vector<std::string> out;
    std::size_t start = 0;
    int depth = 0;
    char quote = 0;
    for (std::size_t i = 0; i <= text.size(); ++i) {
        if (i < text.size()) {
            const char c = text[i];
            if (quote != 0) {
                if (c == '\\') ++i;
                else if (c == quote) quote = 0;
                continue;
            }
            if (c == '"' || c == '\'') quote = c;
            if (c == '[' || c == '{') ++depth;
            if (c == ']' || c == '}') --depth;
            if (c != ',' || depth != 0) continue;
        }
        const std::string part = trimmed(text.substr(start, i - start));
        if (!part.empty()) out.push_back(part);
        start = i + 1;
    }
    return out;
}

// "3", "1..5", "..5", "1..": MinMaxBounds, both ends included. A missing end is left as it was.
void bounds(const std::string& text, double& lo, double& hi) {
    const std::size_t dots = text.find("..");
    if (dots == std::string::npos) {
        lo = hi = std::atof(text.c_str());
        return;
    }
    if (dots > 0) lo = std::atof(text.substr(0, dots).c_str());
    if (dots + 2 < text.size()) hi = std::atof(text.substr(dots + 2).c_str());
}

bool inBounds(const std::string& text, double value) {
    double lo = -std::numeric_limits<double>::infinity(), hi = std::numeric_limits<double>::infinity();
    bounds(text, lo, hi);
    return value >= lo && value <= hi;
}

double wrapDegrees(double a) {
    a = std::fmod(a, 360.0);
    if (a >= 180.0) a -= 360.0;
    if (a < -180.0) a += 360.0;
    return a;
}

// A rotation range is wrapped, and one whose minimum is past its maximum goes round the back (EntitySelectorParser.createRotationPredicate).
bool inRotation(const std::string& text, float value) {
    double lo = 0.0, hi = 359.0;
    bounds(text, lo, hi);
    lo = wrapDegrees(lo);
    hi = wrapDegrees(hi);
    const double v = wrapDegrees(value);
    return lo > hi ? v >= lo || v <= hi : v >= lo && v <= hi;
}

}  // namespace

const std::string* Selector::option(const std::string& key) const {
    for (const auto& o : options) {
        if (o.first == key) return &o.second;
    }
    return nullptr;
}

Selector parseSelector(const std::string& text) {
    Selector sel;
    if (text.empty() || text[0] != '@') {
        sel.name = text;
        return sel;
    }
    sel.kind = text.size() > 1 ? text[1] : 's';
    if (text.size() < 4 || text[2] != '[' || text.back() != ']') return sel;
    const auto fail = [&](const char* key, const std::string& argument) {
        if (sel.errorKey.empty()) {
            sel.errorKey = key;
            sel.errorArg = argument;
        }
    };
    static const char* const kKnown[] = {"type",     "name",       "distance",   "x",     "y",    "z",     "dx",   "dy",   "dz",
                                         "x_rotation", "y_rotation", "limit",      "sort",  "tag",  "team",  "level", "gamemode", "scores", "nbt",   "advancements",
                                         "predicate"};
    for (const std::string& pair : splitTop(text.substr(3, text.size() - 4))) {
        const std::size_t eq = pair.find('=');
        if (eq == std::string::npos) {
            fail("argument.entity.options.valueless", pair);
            continue;
        }
        const std::string key = trimmed(pair.substr(0, eq));
        const std::string value = trimmed(pair.substr(eq + 1));
        if (std::find(std::begin(kKnown), std::end(kKnown), key) == std::end(kKnown)) fail("argument.entity.options.unknown", key);
        if (key == "distance" && !value.empty() && value[0] == '-') fail("argument.entity.options.distance.negative", value);
        if (key == "level" && !value.empty() && value[0] == '-') fail("argument.entity.options.level.negative", value);
        if (key == "limit" && std::atoi(value.c_str()) < 1) fail("argument.entity.options.limit.toosmall", value);
        if ((key == "limit" || key == "sort") && sel.kind == 's') fail("argument.entity.options.inapplicable", key);
        if (key == "sort" && value != "nearest" && value != "furthest" && value != "random" && value != "arbitrary") fail("argument.entity.options.sort.irreversible", value);
        if (key == "gamemode") {
            const std::string mode = !value.empty() && value[0] == '!' ? value.substr(1) : value;
            if (mode != "survival" && mode != "creative" && mode != "adventure" && mode != "spectator") fail("argument.entity.options.mode.invalid", mode);
        }
        sel.options.emplace_back(key, value);
    }
    return sel;
}

SelectorPoint selectorOrigin(const Selector& selector, SelectorPoint from) {
    if (const std::string* x = selector.option("x")) from.x = std::atof(x->c_str());
    if (const std::string* y = selector.option("y")) from.y = std::atof(y->c_str());
    if (const std::string* z = selector.option("z")) from.z = std::atof(z->c_str());
    return from;
}

bool selectorMatches(const Selector& selector, const SelectorSubject& s, SelectorPoint origin,
                     const std::function<bool(const std::string&, const std::string&)>& inTypeTag) {
    for (const auto& [key, raw] : selector.options) {
        std::string value = raw;
        const bool negate = !value.empty() && value[0] == '!';
        if (negate) value.erase(0, 1);
        if (key == "type") {
            bool is = false;
            if (!value.empty() && value[0] == '#') {
                is = inTypeTag && inTypeTag(value.substr(1), s.type);
            } else {
                is = (value.rfind("minecraft:", 0) == 0 ? value.substr(10) : value) == s.type;
            }
            if (is == negate) return false;
        } else if (key == "name") {
            if ((unquoted(value) == s.name) == negate) return false;
        } else if (key == "tag") {
            // tag= is "no tags at all", tag=! is "some tag".
            const bool has = value.empty() ? s.tags == nullptr || s.tags->empty() : s.tags != nullptr && s.tags->count(value) != 0;
            if (has == negate) return false;
        } else if (key == "team") {
            const bool is = value.empty() ? s.team.empty() : s.team == value;
            if (is == negate) return false;
        } else if (key == "gamemode") {
            if (!s.player || (s.gameMode == value) == negate) return false;
        } else if (key == "level") {
            if (!s.player || !inBounds(raw, s.level)) return false;
        } else if (key == "distance") {
            const double d = std::sqrt((s.x - origin.x) * (s.x - origin.x) + (s.y - origin.y) * (s.y - origin.y) + (s.z - origin.z) * (s.z - origin.z));
            if (!inBounds(raw, d)) return false;
        } else if (key == "x_rotation") {
            if (!inRotation(raw, s.pitch)) return false;
        } else if (key == "y_rotation") {
            if (!inRotation(raw, s.yaw)) return false;
        } else if (key == "advancements") {
            // {story/mine_stone=true,minecraft:story/upgrade_tools={stone_pickaxe=false}}: each must be as said.
            if (!s.player || !s.done || value.size() < 2 || value.front() != '{' || value.back() != '}') return false;
            for (const std::string& pair : splitTop(value.substr(1, value.size() - 2))) {
                const std::size_t eq = pair.find('=');
                if (eq == std::string::npos) return false;
                std::string id = trimmed(pair.substr(0, eq));
                if (id.rfind("minecraft:", 0) == 0) id.erase(0, 10);
                const std::string wanted = trimmed(pair.substr(eq + 1));
                if (wanted.size() >= 2 && wanted.front() == '{') {
                    for (const std::string& criterion : splitTop(wanted.substr(1, wanted.size() - 2))) {
                        const std::size_t at = criterion.find('=');
                        if (at == std::string::npos) return false;
                        if (s.done(id + "#" + trimmed(criterion.substr(0, at))) != (trimmed(criterion.substr(at + 1)) == "true")) return false;
                    }
                } else if (s.done(id) != (wanted == "true")) {
                    return false;
                }
            }
        } else if (key == "scores") {
            if (value.size() < 2 || value.front() != '{' || value.back() != '}') return false;
            for (const std::string& pair : splitTop(value.substr(1, value.size() - 2))) {
                const std::size_t eq = pair.find('=');
                if (eq == std::string::npos) return false;
                const std::optional<int> score = s.score ? s.score(trimmed(pair.substr(0, eq))) : std::nullopt;
                if (!score || !inBounds(trimmed(pair.substr(eq + 1)), *score)) return false;
            }
        }
    }
    // dx/dy/dz: a box from the origin, one block wider than asked for (EntitySelectorParser.createAabb), that the entity's own box must reach into.
    const std::string* dx = selector.option("dx");
    const std::string* dy = selector.option("dy");
    const std::string* dz = selector.option("dz");
    if (dx != nullptr || dy != nullptr || dz != nullptr) {
        const auto overlaps = [](double from, const std::string* delta, double lo, double hi) {
            const double d = delta != nullptr ? std::atof(delta->c_str()) : 0.0;
            return lo < from + std::max(d, 0.0) + 1.0 && hi > from + std::min(d, 0.0);
        };
        const double half = s.width / 2.0;
        if (!overlaps(origin.x, dx, s.x - half, s.x + half) || !overlaps(origin.y, dy, s.y, s.y + s.height) || !overlaps(origin.z, dz, s.z - half, s.z + half)) return false;
    }
    return true;
}

}  // namespace falcon
