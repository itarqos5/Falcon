// GameSession: buckets (BucketItem.use: an empty one scoops up a source of water or lava, a full one puts a source down; milk from a cow; a bucket
// of powder snow, and a bucket of a fish), what a bucket or a bottle does to a cauldron (AbstractCauldronBlock.useItemOn through
// CauldronInteraction) and what water and lava do to each other when they touch (LiquidBlock.shouldSpreadLiquid: lava next to water turns to
// obsidian if it is a source and to cobblestone if it flows; lava that runs down onto water makes stone).
#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/world/cauldron.hpp"
#include "falcon/world/components.hpp"
#include "falcon/world/dye.hpp"
#include "falcon/world/potions.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string_view>

namespace falcon {

using namespace session;

namespace {

int fl(double v) { return static_cast<int>(std::floor(v)); }

}  // namespace

// The sound a fluid makes when it fizzes (LiquidBlock.fizz): lava hitting water, water hitting the Nether's heat.
void GameSession::fizzAt(int x, int y, int z) {
    const std::array<double, 3> at = {x + 0.5, y + 0.5, z + 0.5};
    playWorldSound("block.lava.extinguish", SoundSource::Blocks, 0.5f, 2.6f + (randomFloat() - randomFloat()) * 0.8f, &at);
    levelEventParticles(1501, static_cast<int>(std::floor(at[0])), static_cast<int>(std::floor(at[1])), static_cast<int>(std::floor(at[2])), 0);
}

// What a change of a liquid block sets off: water in the Nether turns to steam at once; lava next to water becomes obsidian or cobblestone; water placed next to lava does the same to the lava.
void GameSession::fluidReact(int x, int y, int z) {
    if (remote_) return;
    const Level& level = renderer_.level();
    const Block here = level.block(x, y, z);
    const StateInfo& info = registry_->state(here);
    if (!info.has(kStateLiquid)) return;
    const bool lava = info.has(kStateLava), water = info.has(kStateWater);
    const auto obsidian = registry_->find("obsidian"), cobblestone = registry_->find("cobblestone");
    if (!obsidian || !cobblestone) return;
    if (water && dimension_ == 1) {  // (gameplay/water_evaporates)
        setBlock(x, y, z, Block::Air);
        fizzAt(x, y, z);
        return;
    }
    static constexpr int kSides[5][3] = {{0, 1, 0}, {1, 0, 0}, {-1, 0, 0}, {0, 0, 1}, {0, 0, -1}};  // (not from below)
    // (LiquidBlock.shouldSpreadLiquid asks FluidTags.WATER, which a waterlogged block or kelp has too: its fluid state is water)
    const auto isWater = [&](int px, int py, int pz) { return registry_->state(level.block(px, py, pz)).has(kStateWater); };
    if (lava) {
        for (const auto& d : kSides) {
            if (isWater(x + d[0], y + d[1], z + d[2])) {
                setBlock(x, y, z, info.fluidLevel == 0 ? *obsidian : *cobblestone);
                fizzAt(x, y, z);
                return;
            }
        }
        // LiquidBlock.shouldSpreadLiquid: lava on soul soil with blue ice above or beside it sets to basalt.
        const auto soil = registry_->find("soul_soil"), ice = registry_->find("blue_ice"), basalt = registry_->find("basalt");
        if (soil && ice && basalt && registry_->state(level.block(x, y - 1, z)).block == registry_->state(*soil).block) {
            for (const auto& d : kSides) {
                if (registry_->state(level.block(x + d[0], y + d[1], z + d[2])).block != registry_->state(*ice).block) continue;
                setBlock(x, y, z, *basalt);
                fizzAt(x, y, z);
                return;
            }
        }
    } else if (water) {
        for (const auto& d : kSides) {  // the lava round the water that has this water above it or beside it
            const int lx = x - d[0], ly = y - d[1], lz = z - d[2];
            const StateInfo& s = registry_->state(level.block(lx, ly, lz));
            if (s.has(kStateLava) && s.has(kStateLiquid)) {
                setBlock(lx, ly, lz, s.fluidLevel == 0 ? *obsidian : *cobblestone);
                fizzAt(lx, ly, lz);
            }
        }
    }
}

// A bucket in use: what the ray from the eyes meets. An empty bucket stops at a source of fluid (and at any block); a full one passes through fluid and stops at a block.
bool GameSession::useBucket(const std::array<double, 3>& eye, const std::array<double, 3>& look, bool offhand) {
    ItemStack& bucketStack = offhand ? inventory_.offhand() : inventory_.selectedItem();
    const std::string name = bucketStack.type().name;
    const bool empty = name == "bucket";
    const bool lavaBucket = name == "lava_bucket";
    // A cauldron takes a bucket before the fluid behind it does (AbstractCauldronBlock.useItemOn), and a bucket that holds a fish puts the fish
    // back into the water instead of pouring anything (MobBucketItem.use).
    if (useCauldron(eye, look, offhand)) {
        addStat("used/" + name);  // CauldronInteractions: the bucket used in the cauldron is Stats.ITEM_USED, as it is anywhere else
        return true;
    }
    if (name == "sulfur_cube_bucket") return placeSulfurCube(eye, look, offhand);
    if (!fishSpeciesOfBucket(name).empty()) return placeFish(eye, look, offhand);
    const Level& level = renderer_.level();
    // March along the look until something is hit: the cell and the one before it (which says which face).
    constexpr double kReach = 5.0;
    std::array<int, 3> hit{0, 0, 0}, before{fl(eye[0]), fl(eye[1]), fl(eye[2])};
    bool found = false;
    bool fluidHit = false;
    std::array<int, 3> previous = before;
    for (double t = 0.0; t <= kReach && !found; t += 0.02) {
        const std::array<int, 3> cell{fl(eye[0] + look[0] * t), fl(eye[1] + look[1] * t), fl(eye[2] + look[2] * t)};
        if (cell == previous) continue;
        const Block b = level.block(cell[0], cell[1], cell[2]);
        if (cell[1] < kMinY || cell[1] >= kMaxY) break;
        const StateInfo& info = registry_->state(b);
        if (registry_->isAir(b)) {
            previous = cell;
            continue;
        }
        if (info.has(kStateLiquid)) {
            if (empty && info.fluidLevel == 0 && (info.has(kStateWater) || info.has(kStateLava))) {  // a source: the bucket takes it
                hit = cell;
                before = previous;
                found = fluidHit = true;
                break;
            }
            previous = cell;  // (flowing fluid is no obstacle to the ray)
            continue;
        }
        hit = cell;
        before = previous;
        found = true;
    }
    if (!found) return false;
    const Block target = level.block(hit[0], hit[1], hit[2]);
    const StateInfo& targetInfo = registry_->state(target);
    const auto fullItem = [&](bool lava) { return itemRegistry().find(lava ? "lava_bucket" : "water_bucket"); };
    const auto giveBack = [&](Item item) {  // the bucket is used up and what it turned into comes into the hand (or, if more were held, into the inventory)
        if (creative()) return;
        ItemStack& held = bucketStack;
        if (held.count <= 1) {
            held = ItemStack(item, 1);
        } else {
            held.shrink(1);
            ItemStack made(item, 1);
            if (!inventory_.add(made)) dropFromPlayer(made);
        }
    };
    const std::array<double, 3> where = {hit[0] + 0.5, hit[1] + 0.5, hit[2] + 0.5};
    if (empty) {
        if (fluidHit) {  // BucketPickup.pickupBlock: the source is gone and the bucket is full
            const bool lava = targetInfo.has(kStateLava);
            const auto filled = fullItem(lava);
            if (!filled) return false;
            setBlock(hit[0], hit[1], hit[2], Block::Air);
            giveBack(*filled);
            addStat("used/" + name);  // BucketItem.use (a pickup): Stats.ITEM_USED for the empty bucket
            playWorldSound(lava ? "item.bucket.fill_lava" : "item.bucket.fill", SoundSource::Blocks, 1.0f, 1.0f, &where);
            swingArm(offhand);
            return true;
        }
        // PowderSnowBlock's own BucketPickup: an empty bucket scoops up the powder snow, and the block is gone.
        if (registry_->type(target).name == "powder_snow") {
            const auto filled = itemRegistry().find("powder_snow_bucket");
            if (!filled) return false;
            setBlock(hit[0], hit[1], hit[2], Block::Air);
            giveBack(*filled);
            addStat("used/" + name);  // BucketItem.use (a pickup of powder snow): Stats.ITEM_USED for the empty bucket
            playWorldSound("item.bucket.fill_powder_snow", SoundSource::Blocks, 1.0f, 1.0f, &where);
            swingArm(offhand);
            return true;
        }
        if (registry_->get(target, "waterlogged") == "true") {  // a waterlogged block gives up its water
            setBlock(hit[0], hit[1], hit[2], registry_->with(target, "waterlogged", "false"));
            if (const auto filled = fullItem(false)) giveBack(*filled);
            addStat("used/" + name);  // BucketItem.use (a waterlogged block given up): Stats.ITEM_USED for the empty bucket
            playWorldSound("item.bucket.fill", SoundSource::Blocks, 1.0f, 1.0f, &where);
            swingArm(offhand);
            return true;
        }
        // a grown cow, mooshroom or goat gives milk to an empty bucket (AbstractCow and Goat.mobInteract)
        if (mobSim_) {
            const int mob = mobSim_->pick(eye, look, 3.0);
            if (const Mob* cow = mob >= 0 ? mobSim_->find(mob) : nullptr; cow != nullptr && cow->growingAge >= 0 &&
                (std::string_view(cow->species->id) == "cow" || std::string_view(cow->species->id) == "mooshroom" || std::string_view(cow->species->id) == "goat")) {
                if (const auto milk = itemRegistry().find("milk_bucket")) {
                    giveBack(*milk);
                    playWorldSound("entity.cow.milk", SoundSource::Neutral, 1.0f, 1.0f, &where);
                    swingArm(offhand);
                    return true;
                }
            }
        }
        return false;
    }
    // A full bucket: a source goes where the clicked block says (inside it if it can hold the fluid or is washed away, else beside it, on the face that was hit).
    const bool replaceable = targetInfo.has(kStateReplaceable) && !targetInfo.has(kStateLiquid);
    const bool waterloggable = !lavaBucket && registry_->get(target, "waterlogged") == "false";
    std::array<int, 3> put = replaceable ? hit : before;
    if (waterloggable) put = hit;
    const Block atPut = level.block(put[0], put[1], put[2]);
    const StateInfo& putInfo = registry_->state(atPut);
    if (put[1] < kMinY || put[1] >= kMaxY) return false;
    if (!waterloggable && !registry_->isAir(atPut) && !putInfo.has(kStateReplaceable) && !putInfo.has(kStateLiquid)) return false;  // (a fluid is replaced by the other one: a source of water by lava, and the two set)
    if (putInfo.has(kStateLiquid) && putInfo.fluidLevel == 0 && ((lavaBucket && putInfo.has(kStateLava)) || (!lavaBucket && putInfo.has(kStateWater)))) return false;  // (it is full there already)
    const auto bucket = itemRegistry().find("bucket");
    if (!bucket) return false;
    const std::array<double, 3> at = {put[0] + 0.5, put[1] + 0.5, put[2] + 0.5};
    if (!lavaBucket && dimension_ == 1) {  // the heat of the Nether: the water boils away, and the bucket is empty
        giveBack(*bucket);
        addStat("used/" + name);  // BucketItem.emptyContents in the Nether: the water boils away, and it still counts as used
        playWorldSound("block.fire.extinguish", SoundSource::Blocks, 0.5f, 2.6f + (randomFloat() - randomFloat()) * 0.8f, &at);
        swingArm(offhand);
        return true;
    }
    if (replaceable && !registry_->isAir(atPut)) breakBlockAt(put[0], put[1], put[2], !creative());  // (a plant washed away drops what it gives)
    if (waterloggable) {
        Block soaked = registry_->with(atPut, "waterlogged", "true");
        // CampfireBlock and CandleBlock.placeLiquid: the water puts a lit one out.
        const std::string& soakedName = registry_->type(atPut).name;
        if ((soakedName.ends_with("campfire") || soakedName.ends_with("candle")) && registry_->get(atPut, "lit") == "true") {
            soaked = registry_->with(soaked, "lit", "false");
            playWorldSound("entity.generic.extinguish_fire", SoundSource::Blocks, 1.0f, 1.0f, &at);
        }
        setBlock(put[0], put[1], put[2], soaked);
    } else {
        const Block fluid = registry_->with(lavaBucket ? commonBlocks().lava : commonBlocks().water, "level", "0");
        setBlock(put[0], put[1], put[2], fluid);
    }
    giveBack(*bucket);
    addStat("used/" + name);  // BucketItem.use (a fluid placed): Stats.ITEM_USED for the full bucket
    playWorldSound(lavaBucket ? "item.bucket.empty_lava" : "item.bucket.empty", SoundSource::Blocks, 1.0f, 1.0f, &at);
    swingArm(offhand);
    return true;
}

// AbstractCauldronBlock.useItemOn: the first block the look meets within reach is the one clicked, and if it is a cauldron, what the hand holds
// goes through CauldronInteraction (a bucket of water, lava or powder snow fills it; an empty bucket takes one level of water, all of the lava or
// all of the powder snow; a glass bottle takes one level of water into a bottle). The state the cauldron is left in is the game's own.
bool GameSession::useCauldron(const std::array<double, 3>& eye, const std::array<double, 3>& look, bool offhand) {
    if (remote_) return false;  // (on a server the cauldron is the server's to change)
    ItemStack& held = offhand ? inventory_.offhand() : inventory_.selectedItem();
    if (held.isEmpty()) return false;
    const Level& level = renderer_.level();
    std::array<int, 3> hit = {-1, -1, -1};
    std::array<int, 3> previous = {fl(eye[0]), fl(eye[1]), fl(eye[2])};
    for (double t = 0.0; t <= kReach; t += 0.02) {
        const std::array<int, 3> cell{fl(eye[0] + look[0] * t), fl(eye[1] + look[1] * t), fl(eye[2] + look[2] * t)};
        if (cell == previous) continue;
        previous = cell;
        if (cell[1] < kMinY || cell[1] >= kMaxY) break;
        const Block b = level.block(cell[0], cell[1], cell[2]);
        if (registry_->isAir(b) || registry_->state(b).has(kStateLiquid)) continue;  // (the line goes on through the air and the fluid)
        hit = cell;  // (the first solid thing is what was clicked)
        break;
    }
    if (hit[0] < 0) return false;
    const Block target = level.block(hit[0], hit[1], hit[2]);
    if (!cauldron::isCauldron(*registry_, target)) return false;
    const cauldron::Contents before = cauldron::contentsOf(*registry_, target);
    // CauldronInteraction's DYED_ITEM and SHULKER_BOX: water washes a dye or a shulker box's colour out, a level of it at a time.
    if (before.fill == cauldron::Fill::Water && before.level > 0) {
        const std::string& name = held.type().name;
        const bool dyed = dye::dyedColor(held.components) >= 0;
        const bool box = name.ends_with("_shulker_box");
        if (dyed || box) {
            ItemStack clean = held.copyWithCount(1);
            if (box) {
                const auto plain = itemRegistry().find("shulker_box");
                if (!plain) return false;
                clean.item = *plain;
            } else {
                clean.components = withoutComponent(clean.components, "dyed_color");
                clean.tintColor = -1;
            }
            const cauldron::Contents after = before.level > 1 ? cauldron::Contents{cauldron::Fill::Water, before.level - 1} : cauldron::Contents{};
            const std::array<double, 3> at = {hit[0] + 0.5, hit[1] + 0.5, hit[2] + 0.5};
            setBlock(hit[0], hit[1], hit[2], cauldron::stateOf(*registry_, after));
            // (no sound: CauldronInteractions.dyedItemIteration and shulkerBoxInteraction play none)
            if (held.count <= 1) {
                held = clean;
            } else {
                held.shrink(1);
                if (!inventory_.add(clean)) dropFromPlayer(clean);
            }
            swingArm(offhand);
            return true;
        }
    }
    const cauldron::Interaction done = cauldron::interact(before, held.type().name);
    if (!done.handled) return false;
    // CauldronInteractions: a water, lava or powder snow bucket poured in is fill_cauldron; a bucket taken out and a bottle in or out are use_cauldron.
    const std::string& heldName = held.type().name;
    addStat(heldName.ends_with("_bucket") && heldName != "bucket" ? "custom/fill_cauldron" : "custom/use_cauldron");
    const std::array<double, 3> where = {hit[0] + 0.5, hit[1] + 0.5, hit[2] + 0.5};
    setBlock(hit[0], hit[1], hit[2], cauldron::stateOf(*registry_, done.contents));
    if (!done.sound.empty()) playWorldSound(done.sound, SoundSource::Blocks, 1.0f, 1.0f, &where);
    // The item the hand ends up with (a bottle of water is a potion whose contents say so, as BottleItem makes one). Creative keeps what it holds.
    ItemStack made;
    if (done.give == "potion") {
        if (const auto bottle = itemRegistry().find("potion")) {
            made = ItemStack(*bottle, 1);
            made.potion = makePotionContents("water");
            made.tintColor = made.potion.color;
        }
    } else if (!done.give.empty()) {
        if (const auto item = itemRegistry().find(done.give)) made = ItemStack(*item, 1);
    }
    if (!creative() && !made.isEmpty()) {
        if (held.count <= 1) {
            held = made;
        } else {
            held.shrink(1);
            if (!inventory_.add(made)) dropFromPlayer(made);
        }
    }
    swingArm(offhand);
    return true;
}

// MobBucketItem.use: the fish goes into the water the look meets (a source of water, as the bucket's own ray wants), the block of it is left
// alone, and the empty bucket is left in the hand. A fish that came out of a bucket is persistent: it does not despawn behind the player.
bool GameSession::placeFish(const std::array<double, 3>& eye, const std::array<double, 3>& look, bool offhand) {
    ItemStack& held = offhand ? inventory_.offhand() : inventory_.selectedItem();
    if (remote_ || held.isEmpty()) return false;
    const std::string species = fishSpeciesOfBucket(held.type().name);
    if (species.empty() || mobSim_ == nullptr) return false;
    const Level& level = renderer_.level();
    std::array<int, 3> found = {-1, -1, -1};
    std::array<int, 3> previous = {fl(eye[0]), fl(eye[1]), fl(eye[2])};
    for (double t = 0.0; t <= kReach; t += 0.02) {
        const std::array<int, 3> cell{fl(eye[0] + look[0] * t), fl(eye[1] + look[1] * t), fl(eye[2] + look[2] * t)};
        if (cell == previous) continue;
        if (cell[1] < kMinY || cell[1] >= kMaxY) break;
        const Block b = level.block(cell[0], cell[1], cell[2]);
        if (registry_->isAir(b)) {
            previous = cell;
            continue;
        }
        const StateInfo& info = registry_->state(b);
        if (!info.has(kStateLiquid)) break;  // (a solid block is where the look stops)
        if (info.has(kStateWater) && info.fluidLevel == 0) {  // (only a source takes a fish)
            found = cell;
            break;
        }
        previous = cell;
    }
    if (found[0] < 0) return false;
    Mob* mob = mobSim_->spawn(species, found[0] + 0.5, found[1] + 0.5, found[2] + 0.5, /*persistent=*/true);
    if (mob == nullptr) return false;
    if (const int variant = species == "axolotl" ? axolotlVariantOfBucket(held.components) : tropicalVariantOfBucket(held.components); variant >= 0) {
        mob->variant = variant;  // (a fish or an axolotl keeps its look out of the bucket)
    }
    mob->yaw = mob->yawo = player_.yaw + 180.0f;  // (it faces the player, as a mob put down does)
    const std::array<double, 3> where = {found[0] + 0.5, found[1] + 0.5, found[2] + 0.5};
    playWorldSound(mobBucketEmptyEvent(species), SoundSource::Neutral, 1.0f, 1.0f, &where);
    if (const auto bucket = itemRegistry().find("bucket"); bucket && !creative()) {
        if (held.count <= 1) {
            held = ItemStack(*bucket, 1);
        } else {
            held.shrink(1);
            ItemStack made(*bucket, 1);
            if (!inventory_.add(made)) dropFromPlayer(made);
        }
    }
    swingArm(offhand);
    return true;
}

// Bucketable.bucketPlayer, which AbstractFish.mobInteract answers with: a water bucket on a fish has the fish in it (the mob is taken out of the
// world, with no loot and no experience), and the bucket of that fish is left in the hand.
bool GameSession::bucketFish(int mobId, bool offhand) {
    if (remote_ || mobSim_ == nullptr || dead_) return false;
    Mob* mob = mobSim_->find(mobId);
    if (mob == nullptr || mob->species == nullptr || mob->dead()) return false;
    const std::string bucket = fishBucketItem(mob->species->id);
    if (bucket.empty()) return false;
    ItemStack& held = offhand ? inventory_.offhand() : inventory_.selectedItem();
    if (held.isEmpty() || held.type().name != "water_bucket") return false;
    const auto filled = itemRegistry().find(bucket);
    if (!filled) return false;
    // (read before the mob is taken out: a tropical fish keeps its pattern, an axolotl its variant; the others carry nothing)
    const std::string fishParts = bucket == "tropical_fish_bucket" ? tropicalBucketComponents(mob->variant)
                                  : bucket == "axolotl_bucket"     ? axolotlBucketComponents(mob->variant)
                                                                    : std::string();
    const std::array<double, 3> where = {mob->x, mob->y + static_cast<double>(mob->height) * 0.5, mob->z};
    mobSim_->remove([mobId](const Mob& m) { return m.id == mobId; });
    playWorldSound(mobBucketFillEvent(mob->species->id), SoundSource::Neutral, 1.0f, 1.0f, &where);
    advancementEvent("filled_bucket", {}, bucket);
    if (!creative()) {
        if (held.count <= 1) {
            held = ItemStack(*filled, 1);
            held.components = fishParts;
        } else {
            held.shrink(1);
            ItemStack made(*filled, 1);
            made.components = fishParts;
            if (!inventory_.add(made)) dropFromPlayer(made);
        }
    }
    swingArm(offhand);
    return true;
}

}  // namespace falcon
