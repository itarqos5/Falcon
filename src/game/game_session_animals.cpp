// GameSession: the animals. Animal.mobInteract and what it becomes in the game's own classes — the food that makes one fall in love or grows a baby up,
// the shears and the dye of a Sheep, the bone, cod or seeds that tame a wolf, a cat or a parrot (TamableAnimal), the hand that sits one down. The rest
// of the animals (the love, the partner, the baby, the follow) lives in world/mob.cpp; milking a cow is the bucket's own (game_session_buckets.cpp).
#include "falcon/game/game_session.hpp"

#include "falcon/util/log.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>
#include <string_view>

namespace falcon {

// The click of the held item on an animal: what Mob.interact does before the block behind it is looked at. False when the animal has nothing to say to
// this item, so that the click carries on to the block — which is how a bucket still milks a cow, and a block is still put down beside a sheep.
bool GameSession::interactAnimal(int mobId, bool offhand) {
    Mob* mob = mobSim_ ? mobSim_->find(mobId) : nullptr;
    if (mob == nullptr || mob->species == nullptr || mob->dead()) return false;
    const AnimalFoods* foods = animalFoods_.get();
    if (foods == nullptr) return false;
    ItemStack& held = offhand ? inventory_.offhand() : inventory_.selectedItem();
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

    // Sheep.shear: shears on a sheep with its wool on give one to three wool of its colour, and it is left shorn until it has eaten some grass. A lamb
    // has none to give.
    if (species == "sheep" && itemName == "shears") {
        const int wool = mobSim_->shear(mobId);
        if (wool <= 0) return false;
        playWorldSound("entity.sheep.shear", SoundSource::Neutral, 1.0f, 1.0f, &where);
        if (!creative()) damageHeldTool(1);  // (Sheep.shear wears the shears by one)
        if (const auto woolItem = itemRegistry().find(woolItemName(mob->woolColor))) {
            itemEntities_.spawn(ItemStack(*woolItem, wool), mob->x, mob->y + 0.5, mob->z, 0.0, 0.2, 0.0, 10, randomFloat() * 6.2831855f);
        }
        return true;
    }
    // Sheep.mobInteract / Wolf.mobInteract: a dye colours a sheep's wool, or the collar of a tamed wolf or cat.
    if (const int dye = dyeOfItem(itemName); dye >= 0) {
        if (!mobSim_->dye(mobId, dye)) return false;
        useOne();
        playWorldSound("item.dye.use", SoundSource::Neutral, 1.0f, 1.0f, &where);
        return true;
    }
    // Cow.mobInteract's bucket is the bucket's own: left to useBucket, which fills one with milk.
    if ((species == "cow" || species == "mooshroom") && itemName == "bucket") return false;

    // Animal.mobInteract: the food of the species. A grown animal falls in love (and goes looking for a partner); a baby grows a tenth of the way it
    // had left to grow. One that is in its cooldown, or already in love, takes nothing and does not use the food. A hurt wolf is healed two points a
    // piece by the meat it is fed, in love or not (Wolf.mobInteract).
    if (rule != nullptr && !empty && foods->isFood(species, held.item)) {
        const Mobs::Fed fed = mobSim_->feed(mobId);
        const bool healed = species == "wolf" && mob->tamed && mob->health < mob->healthValue();
        if (healed) mob->health = std::min(mob->healthValue(), mob->health + 2.0f);
        if (fed == Mobs::Fed::Nothing && !healed) return false;
        useOne();
        return true;
    }
    // TamableAnimal.tame: a bone for a wolf, a cod or a salmon for a cat or an ocelot, seeds for a parrot — one attempt in three, one in ten for a
    // parrot — and the item is used up whether or not the animal gave in (the game's smoke where the hearts did not come).
    if (rule != nullptr && !mob->tamed && !mob->baby() && !empty && animalTameItem(*rule, *foods, itemName, held.item)) {
        mobSim_->tame(mobId);
        useOne();
        return true;
    }
    // AbstractHorse.mobInteract: a horse, a donkey, a mule or a llama that nobody has tamed has to be ridden until it gives in. Falcon does not let the
    // player sit on an animal, so an empty hand is the whole of the attempt: one in three each time, and it is tamed when one works.
    if (rule != nullptr && rule->tameByHand && !mob->tamed && !mob->baby() && empty) {
        mobSim_->tame(mobId);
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
