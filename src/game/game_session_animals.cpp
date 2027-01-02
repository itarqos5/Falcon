// GameSession: the animals. Animal.mobInteract and what it becomes in the game's own classes — the food that makes one fall in love or grows a baby up,
// the shears and the dye of a Sheep, the bone, cod or seeds that tame a wolf, a cat or a parrot (TamableAnimal), the hand that sits one down. The rest
// of the animals (the love, the partner, the baby, the follow) lives in world/mob.cpp; milking a cow is the bucket's own (game_session_buckets.cpp).
#include "falcon/game/game_session.hpp"
#include "falcon/text/styled_text.hpp"

#include "falcon/util/log.hpp"
#include "falcon/world/copper_golem.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>
#include <string_view>

namespace falcon {

// LeadItem.useOn and LeashFenceKnotEntity.interact: a click on a fence ties up what the player leads within seven blocks of it, and a
// click on a knot takes them back into the hand.
bool GameSession::useFenceKnot(int x, int y, int z) {
    if (remote_ || !mobSim_) return false;
    const std::array<int, 3> post = {x, y, z};
    int tied = 0, taken = 0;
    for (Mob& m : mobSim_->mobs()) {
        if (!m.leashed || m.tied || m.dead()) continue;
        if (std::abs(m.x - (x + 0.5)) > 7.0 || std::abs(m.y - y) > 7.0 || std::abs(m.z - (z + 0.5)) > 7.0) continue;
        m.tied = true;
        m.post = post;
        ++tied;
    }
    if (tied == 0) {
        for (Mob& m : mobSim_->mobs()) {
            if (!m.tied || m.post != post) continue;
            m.tied = false;
            ++taken;
        }
    }
    if (tied == 0 && taken == 0) return false;
    const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
    playWorldSound(tied > 0 ? "item.lead.tied" : "item.lead.untied", SoundSource::Blocks, 1.0f, 1.0f, &where);
    return true;
}

// The knot a ray meets first: a box three eighths of a block across, centred where the knots are drawn (the fence's middle, 0.375 up). Only a
// knot that has a creature tied to it is there, as in renderLeads.
bool GameSession::leashKnotUnderCrosshair(const std::array<double, 3>& eye, const std::array<double, 3>& look, double maxDistance, double* distance,
                                          std::array<int, 3>* post) const {
    if (remote_ || !mobSim_) return false;
    bool found = false;
    double best = maxDistance + 1.0e-6;
    std::vector<std::array<int, 3>> posts;
    for (const Mob& m : mobSim_->mobs()) {
        if (!m.leashed || !m.tied || m.dead() || std::find(posts.begin(), posts.end(), m.post) != posts.end()) continue;
        posts.push_back(m.post);
    }
    for (const std::array<int, 3>& knot : posts) {
        const double cx = knot[0] + 0.5, cy = knot[1] + 0.375, cz = knot[2] + 0.5, h = 0.1875;
        const double lo[3] = {cx - h, cy - h, cz - h}, hi[3] = {cx + h, cy + h, cz + h};
        double tMin = 0.0, tMax = best;
        bool hit = true;
        for (int a = 0; a < 3 && hit; ++a) {
            const double o = eye[static_cast<std::size_t>(a)], d = look[static_cast<std::size_t>(a)];
            if (std::abs(d) < 1.0e-12) {
                hit = o >= lo[a] && o <= hi[a];
                continue;
            }
            double t1 = (lo[a] - o) / d, t2 = (hi[a] - o) / d;
            if (t1 > t2) std::swap(t1, t2);
            tMin = std::max(tMin, t1);
            tMax = std::min(tMax, t2);
            hit = tMin <= tMax;
        }
        if (hit && tMin >= 0.0 && tMin <= best) {
            best = tMin;
            found = true;
            if (post != nullptr) *post = knot;
        }
    }
    if (found && distance != nullptr) *distance = best;
    return found;
}

// A blow on a knot: the creatures tied to it are let go, a lead comes out for each one (unless the player is creative), and the knot breaks
// with its sound.
void GameSession::hitLeashKnot(const std::array<int, 3>& post) {
    if (remote_ || !mobSim_) return;
    bool any = false;
    for (Mob& m : mobSim_->mobs()) {
        if (!m.leashed || !m.tied || m.post != post) continue;
        m.leashed = m.tied = false;
        any = true;
        if (const auto lead = itemRegistry().find("lead"); lead && !creative()) {
            itemEntities_.spawn(ItemStack(*lead, 1), m.x, m.y + 0.5, m.z, 0.0, 0.2, 0.0, 10, randomFloat() * 6.2831855f);
        }
    }
    if (!any) return;
    const std::array<double, 3> where = {post[0] + 0.5, post[1] + 0.375, post[2] + 0.5};
    playWorldSound("entity.leash_knot.break", SoundSource::Neutral, 1.0f, 1.0f, &where);
}

// The ropes of the mobs on a lead, to the player's hand or their fence.
void GameSession::renderLeads(const std::array<double, 3>& camPos) {
    if (remote_ || !mobs_ || !mobSim_) return;
    const std::array<double, 3> eye = player_.eyePosition(partialTick_);
    const double turn = static_cast<double>(player_.yaw) * 3.14159265358979 / 180.0;
    // (the right hand: below the eyes and a little to the side of the look)
    const std::array<double, 3> hand = {eye[0] - std::cos(turn) * 0.35, eye[1] - 0.6, eye[2] - std::sin(turn) * 0.35};
    for (const Mob& m : mobSim_->mobs()) {
        if (!m.leashed || m.dead()) continue;
        const double x = m.xo + (m.x - m.xo) * partialTick_, y = m.yo + (m.y - m.yo) * partialTick_, z = m.zo + (m.z - m.zo) * partialTick_;
        int sky = 15, block = 0;
        renderer_.lightAtWithCarried(static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y + 0.5)), static_cast<int>(std::floor(z)), sky, block);
        mobs_->renderLead(renderer_.viewProjection(), camPos, {x, y + static_cast<double>(m.height) * 0.7, z}, m.leadHolder(hand),
                          entityLightColor(sky, block, static_cast<float>(services_.options.gamma)));
    }
    // LeashFenceKnotEntity: one knot on every fence a lead is tied to, at the fence's middle (0.375 up), drawn within 32 blocks (its
    // shouldRenderAtSqrDistance of 1024).
    std::vector<std::array<int, 3>> posts;
    for (const Mob& m : mobSim_->mobs()) {
        if (!m.leashed || !m.tied || m.dead() || std::find(posts.begin(), posts.end(), m.post) != posts.end()) continue;
        posts.push_back(m.post);
    }
    for (const std::array<int, 3>& post : posts) {
        const std::array<double, 3> at = {post[0] + 0.5, post[1] + 0.375, post[2] + 0.5};
        const double dx = at[0] - camPos[0], dy = at[1] - camPos[1], dz = at[2] - camPos[2];
        if (dx * dx + dy * dy + dz * dz > 1024.0) continue;
        int sky = 15, block = 0;
        renderer_.lightAtWithCarried(post[0], post[1], post[2], sky, block);
        mobs_->renderLeashKnot(renderer_.viewProjection(), camPos, at, entityLightColor(sky, block, static_cast<float>(services_.options.gamma)), renderer_.fogColor(),
                               renderer_.fogRange(static_cast<float>(renderDistance()) * 16.0f), renderer_.envFog());
    }
}

// The click of the held item on an animal: what Mob.interact does before the block behind it is looked at. False when the animal has nothing to say to
// this item, so that the click carries on to the block — which is how a bucket still milks a cow, and a block is still put down beside a sheep.
bool GameSession::interactAnimal(int mobId, bool offhand) {
    Mob* mob = mobSim_ ? mobSim_->find(mobId) : nullptr;
    if (mob == nullptr || mob->species == nullptr || mob->dead()) return false;
    ItemStack& held = offhand ? inventory_.offhand() : inventory_.selectedItem();
    // Leashable.interact: a click takes the lead off again, and a lead in the hand goes on a creature that takes one.
    const std::array<double, 3> neck = {mob->x, mob->y + 0.5, mob->z};
    if (mob->leashed) {
        mob->leashed = mob->tied = false;
        if (const auto lead = itemRegistry().find("lead"); lead && !creative()) itemEntities_.spawn(ItemStack(*lead, 1), neck[0], neck[1], neck[2], 0.0, 0.2, 0.0, 10, randomFloat() * 6.2831855f);
        playWorldSound("item.lead.untied", SoundSource::Neutral, 1.0f, 1.0f, &neck);
        return true;
    }
    if (!held.isEmpty() && held.type().name == "lead" && mobTakesLead(*mob->species)) {
        mob->leashed = true;
        // (Player.interactOn: a lead on a frog tells PlayerInteractedWithEntity the frog's climate variant, for leash_all_frog_variants)
        std::set<std::string> facts;
        if (std::string_view(mob->species->id) == "frog") facts.insert(std::string("minecraft:frog/variant=minecraft:") + (mob->variant == 1 ? "warm" : mob->variant == 2 ? "cold" : "temperate"));
        advancementEvent("player_interacted_with_entity", std::string(mob->species->id), "lead", "", "", "", "", -1, -1.0, facts);
        useUpOne(held);
        playWorldSound("item.lead.tied", SoundSource::Neutral, 1.0f, 1.0f, &neck);
        return true;
    }
    // NameTagItem.interactLivingEntity: a tag named at an anvil names any mob, which then never despawns. An unnamed tag does nothing.
    if (!held.isEmpty() && held.type().name == "name_tag" && !held.customName.empty()) {
        mob->customName = plainText(held.customName);
        mob->persistent = true;
        if (!creative()) held.shrink(1);
        if (held.isEmpty()) held = ItemStack();
        return true;
    }
    // Mob.checkAndHandleImportantInteractions: a spawn egg of this animal, held at it, makes a baby of its kind beside it, and the egg is used up
    // (SpawnEggItem.spawnOffspringFromSpawnEgg, offspring.setBaby(true)). Only the animals that breed have a baby this way here: a creeper's
    // egg does nothing.
    if (!held.isEmpty() && animalFoods_ != nullptr && animalFoods_->breeds(mob->species->id) && held.type().spawnEntityOrDerived() == mob->species->id) {
        const std::string species = mob->species->id;
        const double bx = mob->x, by = mob->y, bz = mob->z;
        if (Mob* baby = mobSim_->spawn(species, bx, by, bz)) mobSim_->setAge(baby->id, kAnimalBabyAge);
        useUpOne(held);
        return true;
    }
    // The same egg on a mob whose setBaby makes it a baby without breeding: a Zombie and its kinds (husk, drowned, zombie villager, zombified
    // piglin), a Piglin and a Zoglin. Their offspring is type.create() with setBaby(true): no finalizeSpawn, so no equipment, and a monster's baby
    // never grows up (the monsters' ages do not count up here).
    if (!held.isEmpty() && held.type().spawnEntityOrDerived() == mob->species->id) {
        const std::string_view kind = mob->species->id;
        if (kind == "zombie" || kind == "husk" || kind == "drowned" || kind == "zombie_villager" || kind == "zombified_piglin" || kind == "piglin" || kind == "zoglin") {
            const std::string species(kind);
            const double bx = mob->x, by = mob->y, bz = mob->z;
            if (Mob* baby = mobSim_->spawn(species, bx, by, bz)) {
                for (ItemStack& worn : baby->equipment) worn = ItemStack();  // (Mobs::spawn rolls a kit; an egg's baby carries none)
                mobSim_->setAge(baby->id, kAnimalBabyAge);
            }
            useUpOne(held);
            return true;
        }
    }
    // Armadillo.mobInteract: a brush takes a scute off a grown one, and wears by sixteen.
    if (std::string_view(mob->species->id) == "armadillo" && !mob->baby() && !held.isEmpty() && held.type().name == "brush") {
        // Armadillo.brushOffScute: the gift table gameplay/armadillo_shed gives the scute.
        if (loot_) {
            for (const ItemStack& stack : loot_->rollMob("gameplay/armadillo_shed", mobLootOf(*mob, false, nullptr), rng_)) itemEntities_.spawn(stack, mob->x, mob->y + 0.3, mob->z, 0.0, 0.2, 0.0, 10, randomFloat() * 6.2831855f);
        }
        const std::array<double, 3> at = {mob->x, mob->y + 0.3, mob->z};
        playWorldSound("entity.armadillo.brush", SoundSource::Neutral, 1.0f, 1.0f, &at);
        advancementEvent("player_interacted_with_entity", "armadillo", "brush");
        if (!creative()) damageHeldTool(16);
        return true;
    }
    // Parrot.mobInteract: a cookie poisons a parrot, and it dies of it.
    if (std::string_view(mob->species->id) == "parrot" && !held.isEmpty() && held.type().name == "cookie") {
        if (!creative()) held.shrink(1);
        if (held.isEmpty()) held = ItemStack();
        mobSim_->hurt(mobId, 1000.0f, player_.x, player_.z, 0.0f, true, true);
        return true;
    }
    // Creeper.mobInteract: flint and steel or a fire charge lights the fuse, and nothing puts it out again.
    if (std::string_view(mob->species->id) == "creeper" && !held.isEmpty() && (held.type().name == "flint_and_steel" || held.type().name == "fire_charge")) {
        mob->ignited = true;
        const std::array<double, 3> at = {mob->x, mob->y + 1.0, mob->z};
        const bool steel = held.type().name == "flint_and_steel";
        playWorldSound(steel ? "item.flintandsteel.use" : "item.firecharge.use", SoundSource::Hostile, 1.0f, 1.0f, &at);
        if (!creative()) {
            if (steel) damageHeldTool(1);
            else held.shrink(1);
            if (held.isEmpty()) held = ItemStack();
        }
        return true;
    }
    // Piglin.mobInteract: an ingot handed to a grown piglin that is not already looking at one, or angry.
    if (std::string_view(mob->species->id) == "piglin" && !held.isEmpty() && held.type().name == "gold_ingot") {
        if (mob->baby() || mob->stateTicks > 0 || mob->angry > 0) return false;
        mob->stateTicks = 120;
        if (!creative()) held.shrink(1);
        // (the trigger is not counted while the player wears gold armour: a piglin-safe piece, as the advancement's player condition says)
        bool goldWorn = false;
        for (const int slot : {Inventory::kFeet, Inventory::kLegs, Inventory::kChest, Inventory::kHead}) {
            const ItemStack& worn = inventory_.item(slot);
            goldWorn = goldWorn || (!worn.isEmpty() && worn.type().name.starts_with("golden_"));
        }
        if (!goldWorn) advancementEvent("player_interacted_with_entity", "piglin", "gold_ingot");
        if (held.isEmpty()) held = ItemStack();
        const std::array<double, 3> at = {mob->x, mob->y + 1.0, mob->z};
        playWorldSound("entity.piglin.admiring_item", SoundSource::Neutral, 1.0f, 1.0f, &at);
        return true;
    }
    // ZombieVillager.mobInteract: a golden apple given to a weakened one starts the cure, which takes three to five minutes.
    if (std::string_view(mob->species->id) == "zombie_villager" && !held.isEmpty() && held.type().name == "golden_apple") {
        const bool weak = std::any_of(mob->effects.begin(), mob->effects.end(), [](const Mob::Effect& e) { return e.id == "weakness"; });
        if (!weak || mob->conversion > 0) return false;
        mob->conversion = 3600 + static_cast<int>(randomFloat() * 2401.0f);
        mob->persistent = true;
        std::erase_if(mob->effects, [](const Mob::Effect& e) { return e.id == "weakness"; });
        if (!creative()) held.shrink(1);
        if (held.isEmpty()) held = ItemStack();
        const std::array<double, 3> at = {mob->x, mob->y + 1.0, mob->z};
        playWorldSound("entity.zombie_villager.cure", SoundSource::Hostile, 1.0f, 1.0f, &at);
        return true;
    }
    // IronGolem.mobInteract: an iron ingot mends a quarter of its health.
    if (std::string_view(mob->species->id) == "iron_golem" && !held.isEmpty() && held.type().name == "iron_ingot") {
        if (mob->health >= mob->healthValue()) return false;
        mob->health = std::min(mob->healthValue(), mob->health + 25.0f);
        if (!creative()) held.shrink(1);
        if (held.isEmpty()) held = ItemStack();
        const std::array<double, 3> at = {mob->x, mob->y + 1.0, mob->z};
        playWorldSound("entity.iron_golem.repair", SoundSource::Neutral, 1.0f, 1.0f, &at);
        return true;
    }
    // CopperGolem.mobInteract: honeycomb waxes it (the honeycomb is used up); an axe scrapes the wax off first, and otherwise takes a weathering stage
    // off, and wears the axe as it would on a block.
    if (std::string_view(mob->species->id) == "copper_golem" && !held.isEmpty()) {
        const std::array<double, 3> at = {mob->x, mob->y + 1.0, mob->z};
        // The level events of the golem's own interaction are drawn on the faces of the block it stands in (its blockPosition).
        const int bx = static_cast<int>(std::floor(mob->x)), by = static_cast<int>(std::floor(mob->y)), bz = static_cast<int>(std::floor(mob->z));
        if (held.type().name == "honeycomb" && copperGolemWax(*mob)) {  // (level event 3003: the wax on the faces)
            sparkleFaces("wax_on", bx, by, bz);
            if (!creative()) useUpOne(held);
            playWorldSound("item.honeycomb.wax_on", SoundSource::Neutral, 1.0f, 1.0f, &at);
            return true;
        }
        if (held.type().name.ends_with("_axe")) {
            const bool waxed = mob->copperWeatherTick == -2;  // (an axe takes the wax off first: level event 3004; otherwise a stage, 3005)
            if (copperGolemAxe(*mob)) {
                sparkleFaces(waxed ? "wax_off" : "scrape", bx, by, bz);
                playWorldSound("item.axe.scrape", SoundSource::Neutral, 1.0f, 1.0f, &at);
                wearTool(held, 1);
                return true;
            }
        }
    }
    // Allay.mobInteract: an item given to it is what it goes gathering; an empty hand takes it back.
    if (std::string_view(mob->species->id) == "allay") {
        // Allay.mobInteract: an amethyst shard (the duplicates_allays tag) copies a dancing allay, and the shard is used up.
        if (!held.isEmpty() && held.type().name == "amethyst_shard" && mobSim_->duplicateAllay(mobId)) {
            if (!creative()) {
                held.shrink(1);
                if (held.isEmpty()) held = ItemStack();
            }
            return true;
        }
        ItemStack& kept = mob->equipment[kMobHand];
        if (kept.isEmpty() && !held.isEmpty()) {
            kept = held.copyWithCount(1);
            mob->equipmentDropChance[kMobHand] = 1.0f;
            mob->likedPlayer = true;  // (LIKED_PLAYER: the items it brings go back to this player)
            if (!creative()) {
                held.shrink(1);
                if (held.isEmpty()) held = ItemStack();
            }
        } else if (!kept.isEmpty() && held.isEmpty()) {
            held = kept;
            kept = ItemStack();
        } else {
            return false;
        }
        const std::array<double, 3> at = {mob->x, mob->y, mob->z};
        playWorldSound("entity.allay.item_given", SoundSource::Neutral, 1.0f, 1.0f, &at);
        return true;
    }
    const AnimalFoods* foods = animalFoods_.get();
    if (foods == nullptr) return false;
    const std::string species = mob->species->id;
    const AnimalRule* rule = animalRule(species);
    const bool empty = held.isEmpty();
    const std::string itemName = empty ? std::string() : held.type().name;
    const std::array<double, 3> where = {mob->x, mob->y + static_cast<double>(mob->height) * 0.5, mob->z};
    // Bucketable.bucketPlayer through AbstractFish.mobInteract: a water bucket on a fish has the fish in it, and the bucket of that fish is left
    // in the hand. A fish has nothing else to say to anything.
    if (itemName == "water_bucket" && !fishBucketItem(species).empty() && bucketFish(mobId, offhand)) return true;
    // Animal.usePlayerItem: one item of the stack is gone (nothing in creative).
    const auto useOne = [&] {
        if (creative()) return;
        held.shrink(1);
        if (held.isEmpty()) held = ItemStack();
    };
    if (species == "sulfur_cube" && useOnSulfurCube(*mob, offhand)) return true;

    // Sheep.shear: shears on a sheep with its wool on give one to three wool of its colour, and it is left shorn until it has eaten some grass. A lamb
    // has none to give.
    if (species == "sheep" && itemName == "shears") {
        const std::vector<ItemStack> wool = mobSim_->shear(mobId);
        if (wool.empty()) return false;
        playWorldSound("entity.sheep.shear", SoundSource::Players, 1.0f, 1.0f, &where);  // (Sheep.shear from a player: SoundSource.PLAYERS)
        if (!creative()) damageHeldTool(1);  // (Sheep.shear wears the shears by one)
        for (const ItemStack& stack : wool) itemEntities_.spawn(stack, mob->x, mob->y + 0.5, mob->z, 0.0, 0.2, 0.0, 10, randomFloat() * 6.2831855f);
        return true;
    }
    // Sheep.mobInteract / Wolf.mobInteract: a dye colours a sheep's wool, or the collar of a tamed wolf or cat.
    if (const int dye = dyeOfItem(itemName); dye >= 0) {
        if (!mobSim_->dye(mobId, dye)) return false;
        useOne();
        playWorldSound("item.dye.use", SoundSource::Neutral, 1.0f, 1.0f, &where);
        return true;
    }
    // MushroomCow.mobInteract: a bowl is filled with stew, and shears take the mushrooms off, which leaves a cow. Grown ones only.
    if (species == "mooshroom" && !mob->baby() && itemName == "bowl") {
        if (const auto stew = itemRegistry().find("mushroom_stew")) {
            if (!creative()) held.shrink(1);
            if (held.isEmpty()) held = ItemStack(*stew, 1);
            else {
                ItemStack filled(*stew, 1);
                if (!inventory_.add(filled)) itemEntities_.spawn(filled, player_.x, player_.y + 1.0, player_.z, 0.0, 0.2, 0.0, 10, 0.0f);
            }
            playWorldSound("entity.mooshroom.milk", SoundSource::Neutral, 1.0f, 1.0f, &where);
            return true;
        }
    }
    if (species == "mooshroom" && !mob->baby() && itemName == "shears") {
        const double x = mob->x, y = mob->y, z = mob->z;
        // MushroomCow.shear: the shearing table gives its variant's mushrooms (five of them), rolled before it turns into a cow.
        if (loot_) {
            for (const ItemStack& stack : loot_->rollMob("shearing/mooshroom", mobLootOf(*mob, false, nullptr), rng_)) itemEntities_.spawn(stack, x, y + 1.0, z, 0.0, 0.2, 0.0, 10, randomFloat() * 6.2831855f);
        }
        playWorldSound("entity.mooshroom.shear", SoundSource::Players, 1.0f, 1.0f, &where);  // (MushroomCow.mobInteract: shear(level, SoundSource.PLAYERS, ...))
        if (!creative()) damageHeldTool(1);
        mobSim_->remove([mobId](const Mob& other) { return other.id == mobId; });
        mobSim_->spawn("cow", x, y, z);
        return true;
    }
    // Bogged.mobInteract: shears take its mushrooms (the shearing table shearing/bogged, rolled before it is sheared, spawned at the height of its box)
    // and wear the shears by one. Once sheared it is not sheared again.
    if (species == "bogged" && !mob->sheared && itemName == "shears") {
        const double x = mob->x, y = mob->y + static_cast<double>(mob->height), z = mob->z;
        if (loot_) {
            for (const ItemStack& stack : loot_->rollMob("shearing/bogged", mobLootOf(*mob, false, nullptr), rng_)) itemEntities_.spawn(stack, x, y, z, 0.0, 0.2, 0.0, 10, randomFloat() * 6.2831855f);
        }
        playWorldSound("entity.bogged.shear", SoundSource::Players, 1.0f, 1.0f, &where);  // (Bogged.mobInteract: shear(level, SoundSource.PLAYERS, ...))
        if (!creative()) damageHeldTool(1);
        mob->sheared = true;
        return true;
    }
    // Cow.mobInteract's bucket is the bucket's own: left to useBucket, which fills one with milk.
    if ((species == "cow" || species == "mooshroom") && itemName == "bucket") return false;

    // AbstractHorse.mobInteract: sneaking at a tamed, grown one opens its window, whatever is in the hand.
    if (isHorseKind(species) && mob->tamed && !mob->baby() && player_.sneaking) {
        openHorseInventory(mobId);
        return true;
    }
    // Animal.mobInteract: the food of the species. A grown animal falls in love (and goes looking for a partner); a baby grows a tenth of the way it
    // had left to grow. One that is in its cooldown, or already in love, takes nothing and does not use the food. A hurt wolf is healed two points a
    // piece by the meat it is fed, in love or not (Wolf.mobInteract).
    if (isHorseKind(species) && !empty && mountFood(species, itemName).edible()) {
        if (!mobSim_->feedMount(mobId, itemName)) return false;
        useOne();
        return true;
    }
    // Dolphin.mobInteract: a fish (ItemTags.FISHES) is eaten. A baby grows as a feeding makes it grow; a grown one has the fish (setGotFish) and
    // swims to the nearest shipwreck or ocean ruin (the dolphin_located tag: DolphinSwimToTreasureGoal, which finds it when the goal starts).
    if (species == "dolphin" && !empty && (itemName == "cod" || itemName == "cooked_cod" || itemName == "salmon" || itemName == "cooked_salmon" ||
                                           itemName == "pufferfish" || itemName == "tropical_fish")) {
        playWorldSound("entity.dolphin.eat", SoundSource::Neutral, 1.0f, 1.0f, &where);
        if (mob->baby()) {
            mobSim_->feed(mobId);
        } else if (const Structures* structures = dims_[static_cast<std::size_t>(dimension_)].structures; structures != nullptr) {
            const int fromX = static_cast<int>(std::floor(mob->x)), fromZ = static_cast<int>(std::floor(mob->z));
            bool found = false;
            double best = 0.0;
            std::array<int, 2> spot{};
            for (const char* kind : {"shipwreck", "shipwreck_beached", "ocean_ruin_cold", "ocean_ruin_warm"}) {
                int x = 0, z = 0;
                if (!structures->nearestStructure(kind, fromX, fromZ, &x, &z)) continue;
                const double dx = x - mob->x, dz = z - mob->z, distSq = dx * dx + dz * dz;
                if (!found || distSq < best) {
                    found = true;
                    best = distSq;
                    spot = {x, z};
                }
            }
            if (found) {
                if (Mob* dolphin = mobSim_->find(mobId); dolphin != nullptr) {
                    dolphin->gotFish = true;
                    dolphin->treasure = {spot[0], 0, spot[1]};
                }
            }
        }
        useOne();
        return true;
    }
    // Tadpole.mobInteract and Tadpole.feed: a slime ball (ItemTags.FROG_FOOD) speeds it up. It ages by AgeableMob.getSpeedUpSecondsWhenFeeding of
    // the ticks left to be a frog (the seconds left over 20, times 0.1, cut to a whole number), times 20 ticks. Tadpole.ageUp turns it into a frog
    // once its age reaches 24000 (the tadpole's own clock, stateTicks, in world/mob_special.cpp).
    if (species == "tadpole" && !empty && itemName == "slime_ball" && !mob->ageLocked) {
        useOne();
        const int ticksLeft = std::max(0, 24000 - mob->stateTicks);
        const int secondsUp = static_cast<int>(static_cast<float>(ticksLeft / 20) * 0.1f);
        mob->stateTicks += secondsUp * 20;
        return true;
    }
    // AgeableMob.canUseGoldenDandelion, setAgeLocked and Tadpole.setAgeLockedData: a golden dandelion on a baby toggles its age lock, sets its age
    // back to 0 and is used up. The sound is the lock's or the unlock's (GOLDEN_DANDELION_USE, GOLDEN_DANDELION_UNUSE).
    if (species == "tadpole" && !empty && itemName == "golden_dandelion") {
        mob->ageLocked = !mob->ageLocked;
        mob->stateTicks = 0;
        useOne();
        playWorldSound(mob->ageLocked ? "block.golden_dandelion.use" : "block.golden_dandelion.unuse", SoundSource::Players, 1.0f, 1.0f, &where);
        return true;
    }
    if (rule != nullptr && !empty && foods->isFood(species, held.item)) {
        const Mobs::Fed fed = mobSim_->feed(mobId);
        const bool healed = species == "wolf" && mob->tamed && mob->health < mob->healthValue();
        if (healed) mob->health = std::min(mob->healthValue(), mob->health + 2.0f);
        if (fed == Mobs::Fed::Nothing && !healed) return false;
        if (fed != Mobs::Fed::Nothing) {
            // (PlayerInteractedWithEntity: the entity as it is after the feeding, a baby or not, for the criteria that ask for one)
            const Mob* fedMob = mobSim_->find(mobId);
            advancementEvent("player_interacted_with_entity", std::string(species), itemName, "", "", "", "", -1, -1.0, {std::string("is_baby=") + (fedMob != nullptr && fedMob->baby() ? "true" : "false")});
        }
        if (fed == Mobs::Fed::InLove) loveCause_.insert(mobId);  // (Animal.setInLove(player): the player's love, for bred_animals)
        useOne();
        return true;
    }
    // TamableAnimal.tame: a bone for a wolf, a cod or a salmon for a cat or an ocelot, seeds for a parrot — one attempt in three, one in ten for a
    // parrot — and the item is used up whether or not the animal gave in (the game's smoke where the hearts did not come).
    if (rule != nullptr && !mob->tamed && !mob->baby() && !empty && animalTameItem(*rule, *foods, itemName, held.item)) {
        mobSim_->tame(mobId);
        if (const Mob* tamed = mobSim_->find(mobId); tamed != nullptr && tamed->tamed) {
            // (TameAnimalTrigger: the tamed animal as the criteria see it. A cat's coat is its cat_variant file's name, in the renderer's order, so
            // complete_catalogue counts each of the eleven)
            std::set<std::string> facts;
            static const char* const kCatCoats[11] = {"tabby", "black", "red", "siamese", "british_shorthair", "calico", "persian", "ragdoll", "white", "jellie", "all_black"};
            if (species == "cat") facts.insert(std::string("minecraft:cat/variant=minecraft:") + kCatCoats[std::clamp(tamed->variant - 1, 0, 10)]);
            // (a wolf's variant file: pale is the usual picture, 0; the others follow the biomes the wolf_variant files name, as rollLook numbers them)
            static const char* const kWolfVariants[9] = {"pale", "ashen", "black", "chestnut", "rusty", "spotted", "striped", "woods", "snowy"};
            if (species == "wolf") facts.insert(std::string("minecraft:wolf/variant=minecraft:") + kWolfVariants[std::clamp(tamed->variant, 0, 8)]);
            advancementEvent("tame_animal", std::string(species), {}, {}, {}, {}, {}, -1, -1.0, facts);
        }
        useOne();
        return true;
    }
    if (saddleMob(mobId, offhand)) return true;  // (a pig and a strider take one too)
    // Pig.mobInteract, Strider.mobInteract and AbstractHorse.mobInteract: get on. A horse that nobody has tamed bucks until it gives in or throws the rider.
    if (interactMount(mobId, offhand)) return true;
    // Wolf.mobInteract: a sitting wolf in damaged wolf armour takes an armadillo scute (the armour's repair item) and mends an eighth of its durability
    // (repairUnit: the max damage times 0.125, as an int). The advancement sees the armour as it is after the mending (repair_wolf_armor).
    if (species == "wolf" && mob->tamed && mob->sitting && itemName == "armadillo_scute" && !mob->mount.bodyArmor.isEmpty() &&
        mob->mount.bodyArmor.type().name == "wolf_armor" && mob->mount.bodyArmor.isDamaged()) {
        playWorldSound("item.wolf_armor.repair", SoundSource::Neutral, 1.0f, 1.0f, &neck);
        ItemStack& armor = mob->mount.bodyArmor;
        armor.damage = std::max(0, armor.damage - static_cast<int>(static_cast<float>(armor.maxDamage()) * 0.125f));
        std::set<std::string> facts;
        if (armor.damage == 0) facts.insert("body_armor_undamaged=wolf_armor");  // (the body slot's predicate: wolf_armor with minecraft:damage 0)
        advancementEvent("player_interacted_with_entity", std::string(species), itemName, "", "", "", "", -1, -1.0, facts);
        useOne();
        return true;
    }
    // Wolf.mobInteract / Cat.mobInteract: an empty hand on a tamed one tells it to sit down where it is, and another tells it to come along.
    if (mob->tamed && empty && (species == "wolf" || species == "cat" || species == "ocelot" || species == "parrot")) {
        mobSim_->setSitting(mobId, !mob->sitting);
        return true;
    }
    return false;
}

// FALCON_TEST_ANIMALS="cow,cow:baby,sheep:love,wolf:tame": a row of animals three blocks in front of the player, a little apart, once the world is ready.
// (A test aid, as FALCON_TEST_VILLAGER is: a scripted capture cannot type /summon. ":baby" makes a baby of it, ":love" puts it in love, ":sheared" shears a
// sheep, ":tame" tames it, retrying until it gives in so that a capture always shows a tamed one.)
void GameSession::openTestAnimals() {
    static const char* const list = std::getenv("FALCON_TEST_ANIMALS");
    static bool done = false;
    if (list == nullptr || done || !ready_ || mobSim_ == nullptr) return;
    done = true;
    const double yaw = static_cast<double>(player_.yaw) / 57.29577951308232;
    const double fx = -std::sin(yaw), fz = std::cos(yaw);   // where the player looks
    const double sx = fz, sz = -fx;                         // and the row's own direction, across it
    std::string rest(list);
    int index = 0;
    while (!rest.empty()) {
        const std::size_t comma = rest.find(',');
        const std::string entry = rest.substr(0, comma);
        rest = comma == std::string::npos ? std::string() : rest.substr(comma + 1);
        std::string name = entry, flag;
        if (const std::size_t colon = entry.find(':'); colon != std::string::npos) {
            name = entry.substr(0, colon);
            flag = entry.substr(colon + 1);
        }
        if (name.empty()) continue;
        const double across = static_cast<double>(index) * 1.2;  // (the first in the middle of the view, the rest to the right of it)
        const double x = player_.x + fx * 3.0 + sx * across, z = player_.z + fz * 3.0 + sz * across;
        ++index;
        Mob* mob = mobSim_->spawn(name, x, player_.y + 0.1, z, /*persistent=*/true);
        if (mob == nullptr) continue;
        mob->yaw = mob->yawo = player_.yaw + 180.0f;  // (it looks at the player)
        if (flag == "baby") {
            mobSim_->setAge(mob->id, kAnimalBabyAge);
        } else if (flag == "love") {
            mobSim_->feed(mob->id);
        } else if (flag == "sheared") {
            mobSim_->shear(mob->id);
        } else if (flag == "tame") {
            for (int tries = 0; tries < 40 && !mobSim_->find(mob->id)->tamed; ++tries) mobSim_->tame(mob->id);
        }
        falcon::log::line("FALCON_TEST_ANIMALS: %s #%d at %.1f %.1f %.1f%s\n", mob->species->id, mob->id, mob->x, mob->y, mob->z, flag.empty() ? "" : (" (" + flag + ")").c_str());
    }
}

}  // namespace falcon
