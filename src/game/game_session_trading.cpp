#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/util/log.hpp"

#include "falcon/world/breeding.hpp"
#include "falcon/world/mob.hpp"

#include <algorithm>
#include <cmath>

// GameSession: villager trading in a world played here — the right click on a villager opens its trades (MerchantMenu), a click in the list fills
// the two cost slots, and taking the result is the trade: the costs leave the inventory, the offer is one use further, the villager is paid its
// experience (and may level up), and the player is paid the few points of experience the game gives for a trade.

namespace falcon {

using namespace session;

namespace {

// The name the game gives a villager of that profession ("entity.minecraft.villager.farmer"); a plain "Villager" before it has a job.
std::string villagerName(const Language& language, const std::string& profession) {
    if (profession.empty()) return language.get("entity.minecraft.villager.none");
    const std::string key = "entity.minecraft.villager." + profession;
    const std::string name = language.get(key);
    return name == key ? language.get("entity.minecraft.villager") : name;
}

// The priced offer as the window lists it (net::TradeOffer): what it costs with its demand already in it, so that the list and the slots show
// the same numbers.
net::TradeOffer listedOffer(const MerchantOffer& offer) {
    net::TradeOffer out;
    out.costA = offer.getCostA();
    out.costB = offer.getCostB();
    out.result = offer.result;
    out.outOfStock = offer.outOfStock();
    out.uses = offer.uses;
    out.maxUses = offer.maxUses;
    out.xp = offer.xp;
    out.priceMultiplier = 0.0f;  // (the costs are priced already: the list must not add the demand again)
    out.demand = 0;
    out.specialPriceDiff = 0;
    return out;
}

// A stack as a log line reads it ("wheat x20", "none"): what a scripted run shows for the window's slots.
std::string describeStack(const ItemStack& stack) {
    if (stack.isEmpty()) return "none";
    return stack.type().name + " x" + std::to_string(stack.count);
}

// How many of `stack` the player holds in the inventory (the 36 and the offhand).
int heldCount(const Inventory& inventory, const ItemStack& stack) {
    if (stack.isEmpty()) return 0;
    int total = 0;
    for (int slot = 0; slot < Inventory::kSize; ++slot) {
        const ItemStack& there = inventory.item(slot);
        if (isSameItemSameComponents(there, stack)) total += there.count;
    }
    return total;
}

// Takes `count` of `stack` out of the inventory, from the first slots that hold it (ContainerHelper.removeItem's walk).
void takeFromInventory(Inventory& inventory, const ItemStack& stack, int count) {
    for (int slot = 0; slot < Inventory::kSize && count > 0; ++slot) {
        ItemStack& there = inventory.item(slot);
        if (!isSameItemSameComponents(there, stack)) continue;
        const int taken = std::min(there.count, count);
        there.shrink(taken);
        if (there.isEmpty()) there = ItemStack();
        count -= taken;
    }
}

}  // namespace

// The villager the open window belongs to, or null when the window is closed or the villager is gone.
Mob* GameSession::tradeVillager() {
    if (!remoteMenuOpen_ || tradeMobId_ == 0 || !mobSim_) return nullptr;
    Mob* mob = mobSim_->find(tradeMobId_);
    if (mob == nullptr || !mob->trader) return nullptr;
    return mob;
}

// Villager.mobInteract: a villager with a job opens its trades; one that has none, or nothing to sell, only says "no". A dead villager leaves the
// window shut, as it does in the game.
bool GameSession::interactVillager(int mobId) {
    Mob* mob = mobSim_ ? mobSim_->find(mobId) : nullptr;
    if (mob == nullptr || mob->species == nullptr || std::string_view(mob->species->id) != "villager") return false;
    if (mob->dead()) return true;
    const std::array<double, 3> where = {mob->x, mob->y, mob->z};
    if (!mob->trader || mob->trader->profession.empty() || mob->trader->offers.empty()) {
        playWorldSound("entity.villager.no", SoundSource::Neutral, 1.0f, 0.9f + randomFloat() * 0.2f, &where);  // (Villager says no)
        return true;
    }
    openVillagerTrades(mobId);
    return true;
}

bool GameSession::openVillagerTrades(int mobId) {
    Mob* villager = mobSim_ ? mobSim_->find(mobId) : nullptr;
    if (villager == nullptr || !villager->trader || villager->trader->offers.empty()) return false;
    tradeMobId_ = mobId;
    tradeSelection_ = -1;
    tradeSlots_.clearContent();
    remoteMenu_.reset();
    remoteMenu_ = std::make_unique<RemoteMenu>(inventoryMenu_->player(), RemoteMenuKind::Merchant, 0, 1, &tradeSlots_, /*local=*/true);
    remoteMenu_->onRemoved = [this] {
        // (a test aid: what the window still held when it was closed, so that a scripted run can see the costs going back with it)
        falcon::log::line("trade window closed; slots %s %s %s\n", describeStack(tradeSlots_.item(0)).c_str(), describeStack(tradeSlots_.item(1)).c_str(),
                          describeStack(tradeSlots_.item(2)).c_str());
        remoteMenuOpen_ = false;
        tradeMobId_ = 0;
        tradeSelection_ = -1;
        tradeSlots_.clearContent();
    };
    remoteMenu_->experienceLevel = [this] { return vitals_.level; };
    remoteMenu_->onSelectTrade = [this](int index) { selectVillagerTrade(index); };
    remoteMenu_->canTakeTrade = [this] { return canTakeVillagerTrade(); };
    remoteMenu_->onTradeTaken = [this] { takeVillagerTrade(); };
    const VillagerTrader& trader = *villager->trader;
    remoteMenu_->offers.clear();
    for (const MerchantOffer& offer : trader.offers) remoteMenu_->offers.push_back(listedOffer(offer));
    remoteMenu_->traderLevel = trader.level;
    remoteMenu_->traderXp = trader.xp;
    remoteMenu_->showProgress = trader.level >= 1 && trader.level <= 5;
    remoteMenuTitle_ = villagerName(services_.language, trader.profession);
    remoteMenuStyledTitle_.clear();
    remoteMenuOpen_ = true;
    containerOpenRequested_ = true;
    return true;
}

// MerchantMenu.setSelectionHint and updateSellingItem: the chosen offer's costs go into the two slots (they are the window's own: the player's
// inventory is only charged when the result is taken), and so does what the offer gives.
void GameSession::selectVillagerTrade(int index) {
    Mob* mob = tradeVillager();
    if (mob == nullptr || index < 0 || index >= static_cast<int>(mob->trader->offers.size())) return;
    tradeSelection_ = index;
    refreshTradeSlots();
}

void GameSession::refreshTradeSlots() {
    Mob* mob = tradeVillager();
    if (mob == nullptr || remoteMenu_ == nullptr || remoteMenu_->kind() != RemoteMenuKind::Merchant) return;
    const int index = tradeSelection_;
    const VillagerTrader& trader = *mob->trader;
    if (index < 0 || index >= static_cast<int>(trader.offers.size())) {
        tradeSlots_.item(0) = ItemStack();
        tradeSlots_.item(1) = ItemStack();
        tradeSlots_.item(2) = ItemStack();
        return;
    }
    const MerchantOffer& offer = trader.offers[static_cast<std::size_t>(index)];
    tradeSlots_.item(0) = offer.getCostA();
    tradeSlots_.item(1) = offer.getCostB();
    tradeSlots_.item(2) = canTakeVillagerTrade() ? offer.result : ItemStack();
}

// MerchantResultSlot.mayPickup: there is an offer chosen and not used up, and the player holds what it costs.
bool GameSession::canTakeVillagerTrade() {
    Mob* mob = tradeVillager();
    if (mob == nullptr || remoteMenu_ == nullptr) return false;
    const int index = tradeSelection_;
    if (index < 0 || index >= static_cast<int>(mob->trader->offers.size())) return false;
    const MerchantOffer& offer = mob->trader->offers[static_cast<std::size_t>(index)];
    if (offer.result.isEmpty() || offer.outOfStock()) return false;
    const ItemStack costA = offer.getCostA(), costB = offer.getCostB();
    return heldCount(inventory_, costA) >= costA.count && (costB.isEmpty() || heldCount(inventory_, costB) >= costB.count);
}

// MerchantResultSlot.onTake: the trade itself. The costs leave the inventory, the offer is one use further (MerchantOffer.increaseUses), the
// villager earns its experience and levels up past a threshold (Villager.setVillagerXp, with the game's own sound and particles), and the player is
// paid the three to six points of experience a trade gives (Villager.rewardTradeXp).
void GameSession::takeVillagerTrade() {
    Mob* mob = tradeVillager();
    if (mob == nullptr || remoteMenu_ == nullptr) return;
    const int index = tradeSelection_;
    VillagerTrader& trader = *mob->trader;
    if (index < 0 || index >= static_cast<int>(trader.offers.size())) return;
    MerchantOffer& offer = trader.offers[static_cast<std::size_t>(index)];
    if (offer.outOfStock() || !canTakeVillagerTrade()) return;
    const std::array<double, 3> where = {mob->x, mob->y, mob->z};
    // (a trade is paid for in every game mode: the game's payment slots work the same in creative)
    const ItemStack costA = offer.getCostA(), costB = offer.getCostB();
    takeFromInventory(inventory_, costA, costA.count);
    if (!costB.isEmpty()) takeFromInventory(inventory_, costB, costB.count);
    offer.increaseUses();
    if (offer.rewardExp) addExperience(3 + static_cast<int>(randomFloat() * 4.0f));  // (the orbs a traded villager throws)
    // Villager.notifyTrade: the experience of the offer, and a level while the next threshold is passed.
    const int before = trader.level;
    trader.xp += offer.xp;
    while (trader.level < 5 && trader.xp >= villagerNextLevelXp(trader.level)) {
        ++trader.level;
        // The new level brings the two offers of that level with it (Villager.updateTrades).
        if (tradeData_ != nullptr) {
            const auto more = tradeData_->rollOffers(trader.profession, trader.level, tradeRandom_, enchantments());
            trader.offers.insert(trader.offers.end(), more.begin(), more.end());
        }
    }
    if (trader.level > before) playWorldSound("entity.player.levelup", SoundSource::Neutral, 1.0f, 1.0f, &where);
    playWorldSound("entity.villager.trade", SoundSource::Neutral, 1.0f, 0.9f + randomFloat() * 0.2f, &where);
    remoteMenu_->traderLevel = trader.level;
    remoteMenu_->traderXp = trader.xp;
    remoteMenu_->offers.clear();
    for (const MerchantOffer& each : trader.offers) remoteMenu_->offers.push_back(listedOffer(each));
    refreshTradeSlots();
    falcon::log::line("trade: %s #%d offer %d (%d of %d uses), villager xp %d level %d; paid %s, %s left\n", mob->species->id, mob->id, index, offer.uses, offer.maxUses, trader.xp,
                      trader.level, describeStack(costA).c_str(), std::to_string(heldCount(inventory_, costA)).c_str());
}

// FALCON_TEST_VILLAGER=farmer (or farmer:4 for a villager of that level; @desert for the clothes of a biome; ,baby for a baby; none or nitwit
// for a villager of no profession): a villager two and a half blocks in front of the player, looked at, once the world is ready (a test aid, as
// FALCON_TEST_CONTAINER is: a scripted capture cannot type /summon).
void GameSession::openTestVillager() {
    static const char* const setting = std::getenv("FALCON_TEST_VILLAGER");
    static bool done = false;
    if (setting == nullptr || done || !ready_ || mobSim_ == nullptr) return;
    std::string spec = setting;
    bool baby = false;
    if (const std::size_t comma = spec.find(','); comma != std::string::npos) {  // (",baby": how it is drawn)
        baby = spec.find("baby", comma + 1) != std::string::npos;
        spec.resize(comma);
    }
    std::string biome;
    if (const std::size_t at = spec.find('@'); at != std::string::npos) {
        biome = spec.substr(at + 1);
        spec.resize(at);
    }
    std::string profession = spec;
    int level = 1;
    if (const std::size_t colon = profession.find(':'); colon != std::string::npos) {
        level = std::clamp(std::atoi(profession.c_str() + colon + 1), 1, 5);
        profession.resize(colon);
    }
    const bool trading = !profession.empty() && isTradingProfession(profession);
    if (trading && tradeData_ == nullptr) return;  // (its offers are still being read on the loading thread: try again next frame)
    done = true;
    const double yaw = static_cast<double>(player_.yaw) / 57.29577951308232;
    const double x = player_.x - std::sin(yaw) * 2.5, z = player_.z + std::cos(yaw) * 2.5;
    // The ground there can be a step above or below the player's: stand it on the top of the column, not inside a block or in the air over
    // a drop (the first block with collision found going down from above the player's eye; the two blocks above it must be clear).
    double feetY = player_.y + 0.1;
    const int bx = static_cast<int>(std::floor(x)), bz = static_cast<int>(std::floor(z));
    if (renderer_.level().isLoaded(bx, bz)) {
        const auto solidAt = [&](int by) { return !collisionShapes().shape(renderer_.level().block(bx, by, bz)).empty(); };
        for (int by = static_cast<int>(std::floor(player_.y)) + 2; by >= static_cast<int>(std::floor(player_.y)) - 4; --by) {
            if (!solidAt(by)) continue;
            if (!solidAt(by + 1) && !solidAt(by + 2)) feetY = static_cast<double>(by + 1) + 0.1;
            break;
        }
    }
    Mob* mob = mobSim_->spawn("villager", x, feetY, z, /*persistent=*/true);
    if (mob == nullptr || !mob->trader) return;
    mob->yaw = mob->yawo = player_.yaw + 180.0f;  // (it looks at the player)
    mob->sitting = true;  // (passive() holds a sitting mob still: it stays where it was put instead of wandering off before the capture)
    if (!biome.empty()) mob->variant = villagerTypeOfBiome(biome);
    if (baby) mobSim_->setAge(mob->id, kAnimalBabyAge);
    if (trading) {  // (a workstation would do it too)
        mob->trader->profession = profession;
        for (int each = 1; each <= level; ++each) {  // (the offers of every level it has reached, as Villager.updateTrades makes them)
            mob->trader->level = each;
            const auto offers = tradeData_->rollOffers(profession, each, tradeRandom_, enchantments());
            mob->trader->offers.insert(mob->trader->offers.end(), offers.begin(), offers.end());
        }
        mob->trader->xp = level > 1 ? villagerNextLevelXp(level - 1) : 0;  // (enough for that level, and no more)
        mob->trader->lastRestock = static_cast<int>(gameTime_);
    } else if (profession == "nitwit") {  // (the one profession with no badge and no trades)
        mob->trader->profession = "nitwit";
        mob->trader->level = 0;
    }
    // (the view turns to it at once: a capture moves no mouse, and the window may have caught the cursor on the way in)
    const double dx = mob->x - player_.x, dz = mob->z - player_.z;
    const double dy = mob->y + (baby ? 0.3 : 1.55) - (player_.y + 1.62);
    player_.yaw = player_.yawO = static_cast<float>(std::atan2(-dx, dz) * 57.29577951308232);
    player_.pitch = player_.pitchO = static_cast<float>(std::atan2(-dy, std::sqrt(dx * dx + dz * dz)) * 57.29577951308232);
    falcon::log::line("FALCON_TEST_VILLAGER: villager #%d of %s at %.1f %.1f %.1f, level %d, %zu offers%s%s\n", mob->id, profession.c_str(), x, feetY, z,
                      mob->trader->level, mob->trader->offers.size(), biome.empty() ? "" : (" of " + biome).c_str(), baby ? ", baby" : "");
}

}  // namespace falcon
