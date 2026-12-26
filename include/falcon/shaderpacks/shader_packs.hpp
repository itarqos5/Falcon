#pragma once

#include "falcon/assets/image.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace falcon {

// One shader pack in <game folder>/shaderpacks: a .zip, or a folder (Iris and OptiFine both accept
// either). `native` packs carry shaders/falcon.frag, a full-screen pass this renderer compiles and
// runs; `iris` packs are an Iris/OptiFine pack (shaders/shaders.properties or shaders/final.fsh),
// which this renderer can now run.
struct ShaderPackInfo {
    std::string id;  // the file name (with .zip) or the folder name
    std::filesystem::path path;
    std::string name;
    std::string description;
    std::string author;
    std::string version;
    // Where the pack's shaders/ folder is inside it, as a prefix: "" for a pack whose zip or
    // folder holds shaders/ directly, "ComplementaryReimagined/" for one packed inside a folder.
    std::string root;
    bool isZip = false;
    bool iris = false;
    bool native = false;
};

// The shader packs of a folder (made when it is missing). Reading a pack never fails the game: a
// broken zip, a missing file or a picture that will not decode is simply not there.
class ShaderPacks {
public:
    explicit ShaderPacks(std::filesystem::path directory);

    // Reads the folder again (a pack dropped in while the screen was open is found).
    void refresh();
    [[nodiscard]] const std::vector<ShaderPackInfo>& packs() const { return packs_; }
    [[nodiscard]] const ShaderPackInfo* find(const std::string& id) const;
    [[nodiscard]] const std::filesystem::path& directory() const { return directory_; }
    // Where a pack's definition in a folder is created (the Open Pack Folder button and the mods').
    [[nodiscard]] std::filesystem::path pathOf(const ShaderPackInfo& pack) const { return pack.path; }

    // Copies a .zip or a folder of a pack into the folder and reads the list again. Returns the new
    // pack's id, or an empty string with `error` saying why not.
    std::string install(const std::filesystem::path& source, std::string& error);
    // Deletes the pack (the zip, or the whole folder). False with `error` when it is in use or cannot be removed.
    bool remove(const std::string& id, std::string& error);

    // The GLSL of the pack's full-screen pass (shaders/falcon.frag), when it has one.
    [[nodiscard]] std::optional<std::string> shaderSource(const ShaderPackInfo& pack) const;
    [[nodiscard]] std::optional<Image> icon(const ShaderPackInfo& pack) const;
    [[nodiscard]] std::optional<Image> banner(const ShaderPackInfo& pack) const;

    // One file of a pack, given its path inside the pack's shaders/ folder (nullopt when it has none).
    [[nodiscard]] std::optional<std::string> readShaderFile(const ShaderPackInfo& pack, const std::string& path) const;
    // Every file of the pack, as readShaderFile takes them ("shaders/lib/settings.glsl").
    [[nodiscard]] std::vector<std::string> shaderFiles(const ShaderPackInfo& pack) const;
    [[nodiscard]] std::optional<Image> readShaderImage(const ShaderPackInfo& pack, const std::string& path) const;

private:
    [[nodiscard]] std::optional<std::string> readText(const ShaderPackInfo& pack, const std::string& entry) const;
    [[nodiscard]] std::optional<std::vector<unsigned char>> readBytes(const ShaderPackInfo& pack, const std::string& entry) const;
    [[nodiscard]] bool has(const ShaderPackInfo& pack, const std::string& entry) const;
    void readInfo(ShaderPackInfo& pack) const;

    std::filesystem::path directory_;
    std::vector<ShaderPackInfo> packs_;
};

}  // namespace falcon
