#pragma once

// A mod's own resources: the folder <mods>/<modid>/ that sits next to its module <mods>/<modid>.wasm, holding a pack.mcmeta and an assets/ folder - a resource pack, shipped
// with the mod. Without this a mod could only change a picture by being dropped into <game dir>/resourcepacks as a pack the player then has to find and select; here it comes and
// goes with the mod itself.
//
// The rules, and why:
//  - a mod's pack is found on its own (the mods folders, the same ones the .wasm files are read from), never because the player put it in resourcepacks;
//  - it is above the player's own packs (a mod brings the pictures its own blocks and items need, and the player's packs are a look, not a dependency) and under a server's
//    (the server the player is on is the last word on what a world looks like), and the player cannot move or switch it off in Resource Packs: it belongs to the mod;
//  - two mods cannot override each other: each pack only serves assets/minecraft/... and assets/<its own modid>/..., and packs the player cannot reorder cannot be stacked
//    over one another for an advantage;
//  - it is capped (file count and bytes) and refused, with a line in the log, when the folder is malformed, linked elsewhere, too big, or not really this mod's.
//
// A pack can change what this build reads: textures, block and item models and blockstates, sounds.json, language files, font providers and particle definitions and their
// sprites. It cannot change anything the client loads before the packs (the block and item registries, recipes, the data tables of the game, shaders - those are the Shader
// page's) and it cannot add a new kind of anything: a file only matters where the client already looks for it.

#include "falcon/assets/resource_source.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace falcon {

// What a mod's resource folder is allowed to hold. A pack is read into memory when a file of it is asked for, and a world runs on the same thread as the game, so a folder
// that is enormous (or one that is a mistake: somebody's screenshot collection) is refused rather than allowed to stall or fill the memory of the client.
struct ModPackLimits {
    std::size_t maxFiles = 4096;                      // files under the folder, pack.mcmeta included
    std::uint64_t maxBytes = 64ull * 1024ull * 1024ull;  // their sizes added up
    std::uint64_t maxMcmetaBytes = 256ull * 1024ull;  // (a pack.mcmeta that is bigger is not read at all)
    int maxDepth = 8;                                 // folders deep (assets/<namespace>/<folder>/<folder>/<file> is 5)
};

// What a mod's resource folder holds, and whether this build can take it. `ok` false means it is not made a pack at all.
struct ModPackCheck {
    bool ok = false;
    std::string error;        // why it is refused (empty when it is fine)
    std::string description;  // the pack.mcmeta description, as the Resource Packs screen would show it
    std::size_t files = 0;
    std::uint64_t bytes = 0;
    // The namespaces under assets/ that are not the game's and not the mod's own: they are not served (see restrictPack), so a mod can never override another mod's files.
    std::vector<std::string> foreignNamespaces;
};

// Reads and checks a mod's resource folder. `modId` is the id the mod's own manifest gives (which must be the folder's name). Never throws and never reads more than the limits
// allow: a malformed or hostile folder gives `ok` false and a reason, not a crash. `assets` is required for the folder to count as a pack at all (a mod may ship nothing).
[[nodiscard]] ModPackCheck checkModPackFolder(const std::filesystem::path& folder, const std::string& modId,
                                              const ModPackLimits& limits = {});

// The id the pack repository lists a mod's pack by ("mod/<modid>", as a pack of the player's is "file/<name>" and a server's "server/<hash>.zip").
[[nodiscard]] std::string modPackId(const std::string& modId);
// Whether an id names a mod's pack (as opposed to the player's own, the game's or a server's).
[[nodiscard]] bool isModPackId(const std::string& id);

// The same pack with only these namespaces served: a file of any other namespace is not found in it. A mod's pack is restricted to "minecraft" (the game's own files, which a
// pack is for) and its own mod id, so two mods can never change each other's pictures even if one ships assets/<another mod>/... .
[[nodiscard]] std::shared_ptr<const ResourceSource> restrictPack(std::shared_ptr<const ResourceSource> pack,
                                                                std::vector<std::string> namespaces);

// One mod's resource folder, as the pack repository lists it.
struct ModPack {
    std::string modId;
    std::string title;   // the mod's own name from its manifest (the id when it gave none)
    std::string description;  // the pack.mcmeta description (the mod's name when it gave none)
    std::filesystem::path folder;
    std::size_t files = 0;
    std::uint64_t bytes = 0;

    bool operator==(const ModPack&) const = default;  // (a scan compares the list it found with the one it had, to know whether anything moved)
};

// A mod folder that has a pack.mcmeta but was not taken, and why: the same sentence the log got. It is kept so that a folder which is silently not there can be told apart
// from one that is not a pack at all (a caller - and a test - asks instead of reading the log), and so that the Mods screen can say it one day.
struct ModPackRefusal {
    std::string modId;   // the folder's name
    std::string reason;  // why it is not a pack this build can use
};

// The resource folders of the mods that are switched on: read from the mods folders, kept for the pack repository (PackRepository::syncModPacks) and the Resource Packs screen.
// It is filled at start-up and read again when the player switches a mod on or off, which is what makes a mod's pack come and go while the game runs - the pack repository and
// the resource reloader see the revision move and build the stack again, as they do for the packs a server sends.
class ModPackStore {
public:
    static ModPackStore& instance();

    // `folders`: where the mods are looked for, in the order they are taken (the game's <game dir>/mods first, then Falcon's own; a mod id in both is taken from the first).
    // `configDir`: where each mod's on/off flag is kept (<configDir>/<modid>.json, the file the WebAssembly host writes), so a pack is found only for a mod that is on.
    void setFolders(std::vector<std::filesystem::path> folders, std::filesystem::path configDir);
    [[nodiscard]] std::vector<std::filesystem::path> folders() const;

    // Looks at every mods folder again. A folder that is not a mod's pack is skipped in silence (a mod may have a folder of its own that holds no resources); one that looks
    // like a pack but is not usable is logged and left out. Cheap enough to run whenever the Mods screen changes something.
    void scan();
    void clear();

    // The packs, by mod id.
    [[nodiscard]] std::vector<ModPack> packs() const;
    [[nodiscard]] std::optional<ModPack> find(const std::string& modId) const;
    // The folders that have a pack.mcmeta and were not taken by the last scan, with the reason each was refused. A mod that is switched off is not one of them: that is the
    // player's choice, not something wrong with the folder.
    [[nodiscard]] std::vector<ModPackRefusal> refusals() const;
    // The ids of those packs, as the repository lists them ("mod/<modid>").
    [[nodiscard]] std::vector<std::string> ids() const;
    // The mods' own namespaces: their assets/<modid>/lang/<code>.json files are merged into the language like a mod's translations are (Language::setModNamespaces).
    [[nodiscard]] std::vector<std::string> namespaces() const;

    // Opens a "mod/<modid>" pack's files, with only the game's namespace and the mod's own served. Null for an id that is not a pack it has.
    [[nodiscard]] std::shared_ptr<const ResourceSource> openSource(const std::string& id) const;

    // Counts the changes (a pack that came or went, or a mod switched on or off), so the resource reloader can tell that the stack it has is not the one that should be on.
    [[nodiscard]] std::uint64_t revision() const;

private:
    mutable std::mutex mutex_;
    std::vector<std::filesystem::path> folders_;
    std::filesystem::path configDir_;
    std::vector<ModPack> packs_;
    std::vector<ModPackRefusal> refusals_;
    ModPackLimits limits_;
    std::uint64_t revision_ = 0;
};

}  // namespace falcon
