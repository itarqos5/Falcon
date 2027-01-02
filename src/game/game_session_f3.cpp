#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"
#include "falcon/world/difficulty.hpp"

#include "falcon/assets/image.hpp"
#include "falcon/platform/clipboard.hpp"
#include "falcon/platform/memory.hpp"
#include "falcon/render/camera.hpp"
#include "falcon/util/log.hpp"
#include "falcon/util/text_util.hpp"
#include "falcon/version.hpp"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <map>

// The debug screen (F3) as 26.3 builds it: DebugScreenEntries' entries, DebugScreenOverlay's two columns, its charts, and the
// F3 chords that are not about the world (game_session_debug.cpp has those).

namespace falcon {

namespace {

constexpr std::uint32_t kPanel = 0x90505050u, kPanelText = 0xFFE0E0E0u;
constexpr int kLine = 9;

// What DebugScreenDisplayer collects from the entries.
struct Columns {
    std::vector<std::string> left, right, lines;
    std::vector<std::pair<std::string, std::vector<std::string>>> groups;  // in the order first added to
    void priority(std::string line) { (left.size() > right.size() ? right : left).push_back(std::move(line)); }
    void group(const char* name, std::string line) {
        for (auto& [id, held] : groups) {
            if (id == name) {
                held.push_back(std::move(line));
                return;
            }
        }
        groups.push_back({name, {std::move(line)}});
    }
    // DebugScreenOverlay.extractRenderState: the single lines and then the groups, each half to the left and half to the right.
    void arrange() {
        const auto gap = [](std::vector<std::string>& column) {
            if (!column.empty()) column.emplace_back();
        };
        gap(left);
        gap(right);
        if (!lines.empty()) {
            const std::size_t half = (lines.size() + 1) / 2;
            left.insert(left.end(), lines.begin(), lines.begin() + static_cast<std::ptrdiff_t>(half));
            right.insert(right.end(), lines.begin() + static_cast<std::ptrdiff_t>(half), lines.end());
            left.emplace_back();
            if (half < lines.size()) right.emplace_back();
        }
        const std::size_t half = (groups.size() + 1) / 2;
        for (std::size_t i = 0; i < groups.size(); ++i) {
            std::vector<std::string>& column = i < half ? left : right;
            column.insert(column.end(), groups[i].second.begin(), groups[i].second.end());
            column.emplace_back();
        }
    }
};

int refreshRate() {
    GLFWmonitor* monitor = glfwGetPrimaryMonitor();
    const GLFWvidmode* mode = monitor != nullptr ? glfwGetVideoMode(monitor) : nullptr;
    return mode != nullptr ? mode->refreshRate : 0;
}

const char* compiler() {
    static const std::string name =
#if defined(__GNUC__)
        format("C++20 (GCC %d.%d.%d), %d bit", __GNUC__, __GNUC_MINOR__, __GNUC_PATCHLEVEL__, static_cast<int>(sizeof(void*) * 8));
#else
        format("C++20, %d bit", static_cast<int>(sizeof(void*) * 8));
#endif
    return name.c_str();
}

}  // namespace

bool GameSession::debugEntryShown(const char* id) const {
    const DebugStatus status = debugEntries_.status(id);
    return status == DebugStatus::Always || (status == DebugStatus::InOverlay && showDebug_);
}

// DebugScreenEntryList.toggleStatus: off when it is showing, otherwise on for good.
bool GameSession::toggleDebugEntry(const char* id) {
    const bool on = !debugEntryShown(id);
    debugEntries_.set(id, on ? DebugStatus::Always : DebugStatus::Never);
    debugEntries_.save();
    return on;
}

// The graphics lines are read once (the OpenGL strings and the card's own memory never change); the window's size is not one of them.
void GameSession::refreshSystemLines() {
    if (systemMemory_.total == 0) systemMemory_ = systemMemory();
    if (!gpuLines_.empty()) return;
    const auto glString = [](gl::GLenum name) {
        const char* text = reinterpret_cast<const char*>(gl::GetString(name));
        return std::string(text != nullptr ? text : "");
    };
    gpuVendor_ = glString(gl::VENDOR);
    const std::string renderer = glString(gl::RENDERER), version = glString(gl::VERSION);
    gpuLines_.push_back(renderer);
    if (const auto adapter = findGpuAdapter(renderer); adapter && adapter->dedicatedBytes > 0) gpuLines_.push_back("Video memory: " + formatByteSize(adapter->dedicatedBytes));
    gpuLines_.push_back(version.rfind("Vulkan", 0) == 0 ? version : "OpenGL " + version);
}

void GameSession::debugColumns(std::vector<std::string>& left, std::vector<std::string>& right) {
    Columns out;
    const auto& options = services_.options;
    const RenderStats s = renderer_.stats();
    const bool reduced = options.reducedDebugInfo || gameRuleOn("reduced_debug_info");
    const int bx = static_cast<int>(std::floor(player_.x));
    const int by = static_cast<int>(std::floor(player_.y));
    const int bz = static_cast<int>(std::floor(player_.z));
    static constexpr const char* kDimensions[3] = {"minecraft:overworld", "minecraft:the_nether", "minecraft:the_end"};
    const auto describeBlock = [&](const char* title, int x, int y, int z, const char* group) {
        const std::string state = registry_->describe(renderer_.level().block(x, y, z));  // "oak_log[axis=y]"
        const std::size_t open = state.find('[');
        out.group(group, format("§n%s: %d, %d, %d", title, x, y, z));
        out.group(group, "minecraft:" + state.substr(0, open));
        for (std::size_t at = open == std::string::npos ? state.size() : open + 1; at < state.size();) {
            std::size_t end = state.find_first_of(",]", at);
            if (end == std::string::npos) end = state.size();
            std::string property = state.substr(at, end - at);
            if (const std::size_t eq = property.find('='); eq != std::string::npos) property.replace(eq, 1, ": ");
            out.group(group, property);
            at = end + 1;
        }
    };
    // DebugEntryLookingAt.BlockTagInfo: every tag that holds the targeted block, in an entry of its own (looking_at_block_tags), so that
    // the options can turn the tags off while the block stays.
    const auto blockTagLines = [&](int x, int y, int z) {
        if (!blockTags_) return;
        if (debugTagNames_.empty()) debugTagNames_ = blockTags_->tagNames();
        const auto index = static_cast<std::size_t>(registry_->state(renderer_.level().block(x, y, z)).block);
        for (const std::string& tag : debugTagNames_) {
            if (blockTags_->contains(tag, index)) out.group("looking_at_block_tags", "#minecraft:" + tag);
        }
    };

    for (const std::string& id : DebugEntries::ids()) {  // (the game's order: by name)
        if (!debugEntryShown(id.c_str())) continue;
        if (id == "biome") {
            if (const std::string_view biome = biomeNameHere(bx, by, bz); !biome.empty() && !reduced) out.lines.push_back("Biome: minecraft:" + std::string(biome));
        } else if (id == "chunk_render_stats") {
            out.lines.push_back(format("C: %d/%d (s) D: %d", s.sectionsDrawn, s.sectionsLoaded, renderDistance()));
        } else if (id == "day_count") {
            out.lines.push_back(format("Day #%lld", static_cast<long long>(dayTime_ / daycycle::kTicksPerDay)));
        } else if (id == "entity_render_stats") {
            if (mobSim_) out.lines.push_back(format("E: %zu, SD: %d", mobSim_->mobs().size(), renderDistance()));
        } else if (id == "falcon_stats") {
            // The last 240 frames (the chart's samples): how long they took, and the slowest of them.
            std::vector<float> frames;
            for (const float ms : frameSamples_) {
                if (ms > 0.0f) frames.push_back(ms);
            }
            if (!frames.empty()) {
                std::sort(frames.begin(), frames.end());
                double sum = 0.0;
                for (const float ms : frames) sum += static_cast<double>(ms);
                const double average = sum / static_cast<double>(frames.size()), slowest = static_cast<double>(frames[frames.size() - 1 - frames.size() / 100]);
                out.lines.push_back(format("Frame: %.2f ms (min %.2f, max %.2f)", average, static_cast<double>(frames.front()), static_cast<double>(frames.back())));
                out.lines.push_back(format("1%% low: %.0f fps (%.2f ms)", 1000.0 / slowest, slowest));
            }
            out.lines.push_back(format("CPU %.2f ms  GPU %.2f ms  tick %.2f ms", cpuMillis_, renderer_.gpuMillis(), static_cast<double>(serverTickMs_)));
            out.lines.push_back(format("Chunks: %d loaded, %d in flight", s.chunksLoaded, s.jobsInFlight));
            out.lines.push_back(format("Draw calls: %d (%d commands)", s.drawCalls, s.drawCommands));
            out.lines.push_back(format("Quads: %zu / %zu", s.quadsDrawn, s.quadsTotal));
            out.lines.push_back(format("Jobs waiting: %d  uploads: %d", s.jobsWaiting, s.uploadsThisFrame));
            out.lines.push_back(format("Water: %zu waiting (tick %lld)", fluids_.pending(), fluids_.gameTime()));
            out.lines.push_back(format("Meshes %.1f MB, textures %.2f MB, block data %.1f MB", megabytes(s.meshBytes), megabytes(s.textureBytes), megabytes(s.levelBytes)));
            out.lines.push_back(format("Chunk cache: %zu chunks, %.1f MB", s.cachedChunks, megabytes(s.cacheBytes)));
        } else if (id == "fps") {
            const std::string limit = options.framerateLimit >= 260 ? std::string("inf") : std::to_string(options.framerateLimit);
            out.priority(format("%.0f fps T: %s%s @%dHz", fps_, limit.c_str(), options.enableVsync ? " (fifo)" : " (immediate)", refreshRate()));
        } else if (id == "game_version") {
            out.priority("Minecraft 26.4 (" FALCON_VERSION_STRING "/Falcon)");
        } else if (id == "gpu_utilization") {
            const double share = frameMillis_ > 0.0 ? 100.0 * renderer_.gpuMillis() / frameMillis_ : 0.0;
            out.lines.push_back(share > 100.0 ? std::string("GPU: §c100%") : format("GPU: %d%%", static_cast<int>(share)));
        } else if (id == "light_levels") {
            int sky = 0, block = 0;
            renderer_.lightAt(bx, static_cast<int>(std::floor(player_.eye()[1])), bz, sky, block);
            out.group("light", format("Client Light: %d (%d sky, %d block)", std::max(sky, block), sky, block));
        } else if (id == "local_difficulty") {
            // DifficultyInstance at the player's block (ServerLevel.getCurrentDifficultyAt): the world's difficulty, the overworld clock, the time the
            // chunk has been lived in near a player, and the moon.
            const DifficultyInstance local = falcon::difficultyAt(difficulty_, dayTime_, dimension_, &inhabited_[static_cast<std::size_t>(dimension_)], bx, bz);
            out.lines.push_back(format("Local Difficulty: %.2f // %.2f", static_cast<double>(local.effectiveDifficulty()), static_cast<double>(local.specialMultiplier())));
        } else if (id == "looking_at_block_state") {
            if (target_ && !reduced) describeBlock("Targeted Block", target_->x, target_->y, target_->z, "looking_at_block");
        } else if (id == "looking_at_block_tags") {
            if (target_ && !reduced) blockTagLines(target_->x, target_->y, target_->z);
        } else if (id == "looking_at_fluid_state") {
            if (ready_ && !reduced) {
                const auto eye = player_.eye();
                const std::array<double, 3> look = Look{player_.yaw, player_.pitch}.forward();
                for (double d = 0.0; d < 20.0; d += 0.1) {
                    const int x = static_cast<int>(std::floor(eye[0] + look[0] * d)), y = static_cast<int>(std::floor(eye[1] + look[1] * d)),
                              z = static_cast<int>(std::floor(eye[2] + look[2] * d));
                    const std::string state = registry_->describe(renderer_.level().block(x, y, z));
                    if (state.rfind("water", 0) == 0 || state.rfind("lava", 0) == 0) {
                        describeBlock("Targeted Fluid", x, y, z, "looking_at_fluid");
                        break;
                    }
                }
            }
        } else if (id == "looking_at_entity") {
            if (const Mob* mob = lookedAtMob(); mob != nullptr && !reduced) {
                out.group("looking_at_entity", "§nTargeted Entity");
                out.group("looking_at_entity", std::string("minecraft:") + mob->species->id);
            }
        } else if (id == "memory") {
            const double used = static_cast<double>(processWorkingSetBytes()), total = static_cast<double>(systemMemory_.total);
            out.group("memory", format("Mem: %2d%% %03d/%03dMiB", total > 0.0 ? static_cast<int>(100.0 * used / total) : 0, static_cast<int>(used / 1048576.0),
                                       static_cast<int>(total / 1048576.0)));
            const SystemMemory now = systemMemory();
            out.group("memory", format("System: %d MiB used, %d MiB free", static_cast<int>((now.total - now.available) / 1048576u), static_cast<int>(now.available / 1048576u)));
        } else if (id == "particle_render_stats") {
            out.lines.push_back(format("P: %zu", particles_.count()));
        } else if (id == "player_position") {
            if (reduced) continue;
            float yaw = std::fmod(player_.yaw, 360.0f);
            if (yaw < -180.0f) yaw += 360.0f;
            if (yaw >= 180.0f) yaw -= 360.0f;
            float turned = std::fmod(player_.yaw, 360.0f);
            if (turned < 0.0f) turned += 360.0f;
            static constexpr const char* kFacing[4] = {"south", "west", "north", "east"};
            static constexpr const char* kTowards[4] = {"Towards positive Z", "Towards negative X", "Towards negative Z", "Towards positive X"};
            const int way = static_cast<int>((turned + 45.0f) / 90.0f) % 4;
            const int cx = chunkOf(bx), cz = chunkOf(bz);
            out.group("position", format("XYZ: %.3f / %.5f / %.3f", player_.x, player_.y, player_.z));
            out.group("position", format("Block: %d %d %d", bx, by, bz));
            out.group("position", format("Chunk: %d %d %d [%d %d in r.%d.%d.mca]", cx, by >> 4, cz, cx & 31, cz & 31, cx >> 5, cz >> 5));
            out.group("position", format("Facing: %s (%s) (%.1f / %.1f)", kFacing[way], kTowards[way], static_cast<double>(yaw), static_cast<double>(player_.pitch)));
            out.group("position", format("%s FC: 0", kDimensions[std::clamp(dimension_, 0, 2)]));
        } else if (id == "player_section_position") {
            out.group("position", format("Section-relative: %02d %02d %02d", bx & 15, by & 15, bz & 15));
        } else if (id == "player_speed") {
            const double dx = player_.x - player_.xo, dy = player_.y - player_.yo, dz = player_.z - player_.zo;
            out.group("position", format("Speed: %.3f blocks/tick", std::sqrt(dx * dx + dy * dy + dz * dz)));
        } else if (id == "post_effects") {  // DebugEntryPostEffects: the effects run over the picture, by id, only when there are any
            if (!postEffectIds_.empty()) {
                std::string line = "Post: ";
                for (std::size_t i = 0; i < postEffectIds_.size(); ++i) line += (i == 0 ? "" : ",") + postEffectIds_[i];
                out.lines.push_back(line);
            }
        } else if (id == "simple_performance_impactors") {
            const char* clouds = options.cloudStatus == CloudStatus::Off ? "" : options.cloudStatus == CloudStatus::Fast ? "fast-clouds " : "fancy-clouds ";
            out.lines.push_back(format("%s%sB: %d", options.improvedTransparency ? "improved-transparency " : "", clouds, options.biomeBlendRadius));
            const char* filter = options.textureFiltering == TextureFiltering::None ? "None" : options.textureFiltering == TextureFiltering::Rgss ? "RGSS" : "Anisotropic";
            out.lines.push_back(format("Filtering: %s", filter));
            out.lines.push_back(format("Terrain Rendering: %s", renderer_.multiDraw() ? "multidrawindirect" : "naive"));
        } else if (id == "system_specs") {
            const SystemInfo& pc = systemInfo();
            out.group("system", compiler());
            if (!pc.cpu.empty()) out.group("system", format("CPU: %dx %s", pc.logicalProcessors, pc.cpu.c_str()));
            out.group("system", format("Display: %dx%d (%s)", framebufferWidth_, framebufferHeight_, gpuVendor_.c_str()));
            for (const std::string& line : gpuLines_) out.group("system", line);
            out.group("system", pc.os);
        } else if (id == "tps") {
            if (remote_) {
                out.lines.push_back(format("\"%s\" server", info_.name.c_str()));
            } else {
                out.lines.push_back(format("Integrated server @ %.1f/50.0 ms, 0 tx, 0 rx", serverTickMs_));
            }
        }
    }
    if (options.lodOverlay && options.lodsEnabled && showDebug_) {  // (Falcon's own Video Settings switch)
        const LodStats lod = renderer_.lodStats();
        if (lod.tilesLoaded + lod.tilesBuilding > 0) {
            const double real = lod.totalColumnsDrawn > 0 ? 100.0 * static_cast<double>(lod.realColumnsDrawn) / static_cast<double>(lod.totalColumnsDrawn) : 0.0;
            out.lines.push_back(format("LODs: %d tiles drawn of %d (%d building), %d levels, %.1f MB", lod.tilesDrawn, lod.tilesLoaded, lod.tilesBuilding, lod.levels, lod.megabytes));
            out.lines.push_back(format("LOD source: %d real (%d full, %d partial), %d pred, %.1f%% real columns, cell %d", lod.realTilesDrawn, lod.fullRealTilesDrawn,
                                       lod.partialRealTilesDrawn, lod.predictedTilesDrawn, real, lod.detailCellMin));
        }
    }
    out.arrange();
    if (showDebug_) {  // which charts there are, and where the entries are edited
        const auto chart = [](int number, const char* name, bool on) { return format("[F3+%d] %s %s", number, name, on ? "visible" : "hidden"); };
        out.left.push_back("Debug charts: " + chart(1, "Profiler", profilerChart_) + "; " + chart(2, "fps + tps", fpsChart_) + ";");
        out.left.push_back(chart(3, remote_ ? "Bandwidth + Ping" : "Ping", networkChart_) + "; " + chart(4, "Lightmap", lightmapView_));
        out.left.push_back("To edit: press [F3+F6]");
    }
    left = std::move(out.left);
    right = std::move(out.right);
}

const Mob* GameSession::lookedAtMob() const {
    if (!mobSim_ || !ready_) return nullptr;
    const int id = mobSim_->pick(player_.eye(), Look{player_.yaw, player_.pitch}.forward(), 20.0);
    for (const Mob& mob : mobSim_->mobs()) {
        if (mob.id == id) return &mob;
    }
    return nullptr;
}

// DebugScreenOverlay.extractLines: each line on its own strip, nine units apart.
void GameSession::drawDebugScreen(GuiGraphics& g, int guiWidth, int guiHeight) {
    if (showDebug_ || debugEntries_.anyAlwaysOn()) {
        refreshSystemLines();
        std::vector<std::string> left, right;
        debugColumns(left, right);
        for (const bool onLeft : {true, false}) {
            const std::vector<std::string>& column = onLeft ? left : right;
            for (std::size_t i = 0; i < column.size(); ++i) {
                if (column[i].empty()) continue;
                const int width = g.textWidth(column[i]);
                const int x = onLeft ? 2 : guiWidth - 2 - width;
                const int y = 2 + kLine * static_cast<int>(i);
                g.fill(x - 1, y - 1, x + width + 1, y + kLine - 1, kPanel);
                g.text(column[i], static_cast<float>(x), static_cast<float>(y), kPanelText, false);
            }
        }
    }
    drawDebugCharts(g, guiWidth, guiHeight);
}

void GameSession::drawDebugCharts(GuiGraphics& g, int guiWidth, int guiHeight) {
    const int width = std::min(static_cast<int>(frameSamples_.size()), guiWidth / 2);
    // FpsDebugChart / TpsDebugChart: a bar a sample, the newest at the right, over a strip sixty units tall.
    const auto bars = [&](const std::array<float, 240>& samples, int x, float msAtTop, const char* topLabel) {
        const int bottom = guiHeight;
        g.fill(x, bottom - 60, x + width, bottom, kPanel);
        for (int i = 0; i < width; ++i) {
            const float ms = samples[(sampleAt_ + samples.size() - static_cast<std::size_t>(width - i)) % samples.size()];
            const float share = std::min(ms / msAtTop, 1.0f);
            const int height = static_cast<int>(share * 60.0f);
            const std::uint32_t red = static_cast<std::uint32_t>(std::min(255.0f, share * 2.0f * 255.0f));
            const std::uint32_t green = static_cast<std::uint32_t>(std::min(255.0f, (1.0f - share) * 2.0f * 255.0f));
            if (height > 0) g.fill(x + i, bottom - height, x + i + 1, bottom, 0xFF000000u | (red << 16) | (green << 8));
        }
        g.fill(x, bottom - 60, x + width, bottom - 59, 0xFFFFFFFFu);
        g.text(topLabel, static_cast<float>(x + 2), static_cast<float>(bottom - 58), kPanelText, false);
    };
    if (fpsChart_) {
        bars(frameSamples_, 0, 1000.0f / 30.0f, "30 FPS");
        bars(tickSamples_, guiWidth - width, 50.0f, "20 TPS");
    } else if (networkChart_) {
        bars(std::array<float, 240>{}, guiWidth - width, 500.0f, "Ping (ms)");
    }
    if (lightmapView_) {  // the light map as it is now: sky light across, block light down
        const auto& texels = renderer_.lightmapTexels();
        const int x0 = guiWidth - 64, y0 = guiHeight - 64 - (fpsChart_ || networkChart_ ? 60 : 0);
        for (int i = 0; i < 256; ++i) {
            const auto& c = texels[static_cast<std::size_t>(i)];
            const auto byte = [](float v) { return static_cast<std::uint32_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f); };
            g.fill(x0 + (i % 16) * 4, y0 + (i / 16) * 4, x0 + (i % 16) * 4 + 4, y0 + (i / 16) * 4 + 4, 0xFF000000u | (byte(c[0]) << 16) | (byte(c[1]) << 8) | byte(c[2]));
        }
    }
    if (profilerChart_) {  // ProfilerPieChart, of what Falcon times: the world's ticks, the rest of the CPU's frame, and the waiting
        const double tick = std::min<double>(serverTickMs_, frameMillis_), render = std::clamp(cpuMillis_ - tick, 0.0, frameMillis_), total = std::max(frameMillis_, 0.001);
        const std::array<double, 3> shares = {tick / total, render / total, std::max(0.0, 1.0 - (tick + render) / total)};
        static constexpr std::array<std::uint32_t, 3> kColors = {0xFF55FF55u, 0xFF5599FFu, 0xFF888888u};
        static constexpr const char* kNames[3] = {"tick", "render", "wait"};
        constexpr int kRadius = 40;
        const int cx = guiWidth - kRadius - 8, cy = guiHeight - kRadius - 40 - (fpsChart_ || networkChart_ ? 60 : 0);
        for (int y = -kRadius; y <= kRadius; ++y) {
            const int reach = static_cast<int>(std::sqrt(static_cast<double>(kRadius * kRadius - y * y)));
            for (int x = -reach; x <= reach; ++x) {
                const double turn = (std::atan2(static_cast<double>(y), static_cast<double>(x)) + 3.14159265358979) / 6.28318530717959;
                const std::size_t slice = turn <= shares[0] ? 0 : turn <= shares[0] + shares[1] ? 1 : 2;
                g.fill(cx + x, cy + y, cx + x + 1, cy + y + 1, kColors[slice]);
            }
        }
        for (std::size_t i = 0; i < 3; ++i) {
            g.text(format("%s %.1f%%", kNames[i], shares[i] * 100.0), static_cast<float>(cx - kRadius), static_cast<float>(cy + kRadius + 4 + kLine * static_cast<int>(i)), kColors[i]);
        }
    }
}

// What the debug screen keeps by the frame: the chart samples, F3 + L's profile, and F3 + C held down.
void GameSession::tickDebug(double seconds) {
    frameSamples_[sampleAt_] = static_cast<float>(seconds * 1000.0);
    tickSamples_[sampleAt_] = static_cast<float>(serverTickMs_);
    sampleAt_ = (sampleAt_ + 1) % frameSamples_.size();
    showHitboxes_ = debugEntryShown("entity_hitboxes");
    showChunkBorders_ = debugEntryShown("chunk_borders");
    if (profiling_) {
        profile_.push_back({static_cast<float>(seconds * 1000.0), static_cast<float>(cpuMillis_), static_cast<float>(serverTickMs_), static_cast<float>(renderer_.gpuMillis())});
        profilingLeft_ -= seconds;
        if (profilingLeft_ <= 0.0) stopProfiling();
    }
    if (crashHeld_ >= 0.0) {  // KeyboardHandler: F3 + C held for ten seconds crashes the game on purpose
        const int before = static_cast<int>(crashHeld_);
        crashHeld_ += seconds;
        const int now = static_cast<int>(crashHeld_);
        if (now != before && now >= 10) {
            falcon::log::line("Manually triggered debug crash\n");
            std::abort();
        }
        if (now != before) debugMessage(before == 0 ? services_.language.get("debug.crash.message") : formatLanguageString(services_.language.get("debug.crash.warning"), {std::to_string(10 - now)}));
    }
}

void GameSession::stopProfiling() {
    profiling_ = false;
    const std::filesystem::path dir = services_.gameDir / "debug" / "profiling";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const std::filesystem::path file = dir / format("profile-%lld.csv", static_cast<long long>(std::time(nullptr)));
    std::ofstream out(file, std::ios::binary);
    out << "frame_ms,cpu_ms,tick_ms,gpu_ms\n";
    for (const auto& row : profile_) out << row[0] << ',' << row[1] << ',' << row[2] << ',' << row[3] << '\n';
    profile_.clear();
    debugMessage(formatLanguageString(services_.language.get("debug.profiling.stop"), {utf8FromPath(file)}));
}

// The chords that copy, dump, reload or open something. True when the key was one.
bool GameSession::debugTool(int key) {
    const auto& lang = services_.language;
    if (keyIs("key.debug.copyRecreateCommand", key)) {  // KeyboardHandler.copyRecreateCommand
        if (const Mob* mob = lookedAtMob()) {
            setClipboardText(format("/summon minecraft:%s %.2f %.2f %.2f", mob->species->id, mob->x, mob->y, mob->z));
            debugMessage(lang.get("debug.inspect.client.entity"));
        } else if (target_) {
            setClipboardText(format("/setblock %d %d %d minecraft:", target_->x, target_->y, target_->z) +
                             registry_->describe(renderer_.level().block(target_->x, target_->y, target_->z)));
            debugMessage(lang.get("debug.inspect.client.block"));
        }
    } else if (keyIs("key.debug.dumpVersion", key)) {
        debugMessage(lang.get("debug.version.header"));
        addChatMessage("name = Falcon " FALCON_VERSION_STRING);
        addChatMessage("game = 26.4");
        addChatMessage(std::string("build = ") + compiler());
    } else if (keyIs("key.debug.focusPause", key)) {
        services_.options.pauseOnLostFocus = !services_.options.pauseOnLostFocus;
        debugMessage(lang.get(services_.options.pauseOnLostFocus ? "debug.pause_focus.on" : "debug.pause_focus.off"));
    } else if (keyIs("key.debug.improvedTransparency", key)) {
        services_.options.improvedTransparency = !services_.options.improvedTransparency;
        debugMessage(lang.get(services_.options.improvedTransparency ? "debug.improvedTransparency.on" : "debug.improvedTransparency.off"));
    } else if (keyIs("key.debug.dumpDynamicTextures", key)) {
        const std::filesystem::path dir = services_.gameDir / "screenshots" / "debug";
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        const auto& texels = renderer_.lightmapTexels();
        std::array<unsigned char, 256 * 4> pixels{};
        for (std::size_t i = 0; i < 256; ++i) {
            for (std::size_t c = 0; c < 3; ++c) pixels[i * 4 + c] = static_cast<unsigned char>(std::clamp(texels[i][c], 0.0f, 1.0f) * 255.0f);
            pixels[i * 4 + 3] = 255;
        }
        if (writePng(dir / "lightmap.png", 16, 16, pixels.data())) debugMessage(formatLanguageString(lang.get("debug.dump_dynamic_textures"), {utf8FromPath(dir)}));
    } else if (keyIs("key.debug.reloadResourcePacks", key)) {
        if (services_.packsChanged) services_.packsChanged();
        debugMessage(lang.get("debug.reload_resourcepacks.message"));
    } else if (keyIs("key.debug.profiling", key)) {
        if (profiling_) {
            stopProfiling();
        } else {
            profiling_ = true;
            profilingLeft_ = 10.0;
            debugMessage(formatLanguageString(lang.get("debug.profiling.start"), {"10"}));
        }
    } else if (keyIs("key.debug.debugOptions", key)) {
        debugOptionsRequested_ = true;
    } else if (keyIs("key.debug.profilingChart", key)) {
        profilerChart_ = !profilerChart_;
    } else if (keyIs("key.debug.fpsCharts", key)) {
        fpsChart_ = !fpsChart_;
        if (fpsChart_) networkChart_ = false;
    } else if (keyIs("key.debug.networkCharts", key)) {
        networkChart_ = !networkChart_;
        if (networkChart_) fpsChart_ = false;
    } else if (keyIs("key.debug.lightmapTexture", key)) {
        lightmapView_ = !lightmapView_;
    } else {
        return false;
    }
    return true;
}

}  // namespace falcon
