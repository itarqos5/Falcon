#pragma once

#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace falcon {

// DebugScreenEntryStatus: whether an F3 entry is off, shown with the debug screen, or shown even without it.
enum class DebugStatus { Never, InOverlay, Always };

// DebugScreenEntries / DebugScreenEntryList: the F3 entries Falcon can fill, which of them are on, and debug-profile.json.
class DebugEntries {
public:
    DebugEntries() { applyProfile(false); }
    // Every entry's name, in the game's order (Identifier's natural order).
    [[nodiscard]] static const std::vector<std::string>& ids();
    [[nodiscard]] DebugStatus status(const std::string& id) const;
    void set(const std::string& id, DebugStatus status);
    void applyProfile(bool performance);  // the game's Default and Performance profiles
    void load(const std::filesystem::path& file);
    void save() const;  // to the file it was loaded from
    [[nodiscard]] bool anyAlwaysOn() const;

private:
    std::map<std::string, DebugStatus> statuses_;
    std::filesystem::path file_;
};

}  // namespace falcon
