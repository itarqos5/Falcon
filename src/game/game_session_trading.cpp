#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/util/log.hpp"
#include "falcon/world/villager_gossip.hpp"

#include <algorithm>
#include <cmath>

// GameSession: villager trading in a world played here — the right click on a villager opens its trades (MerchantMenu), a click in the list fills
// the two cost slots, and taking the result is the trade: the costs leave the inventory, the offer is one use further, the villager is paid its
// experience (and may level up), and the player is paid the few points of experience the game gives for a trade.

namespace falcon {

using namespace session;

namespace {

// LivingEntity.getAmbientSoundInterval for a villager (an AbstractVillager is a Mob, which keeps 80): its ambient timer is reset to minus this.
constexpr int kVillagerAmbientInterval = 80;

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

// Villager.updateSpecialPrices: every offer's special price is reset, then the player's reputation with the villager takes off
// floor(reputation * priceMultiplier) of each offer (a reputation of zero takes nothing), then a player with the hero of the village effect pays less
// of each offer: its first cost times 0.3 plus 0.0625 a level, rounded down, and at least one off.
static void updateSpecialPrices(VillagerTrader& trader, int reputation, int heroAmplifier) {
    for (MerchantOffer& offer : trader.offers) {
        offer.specialPriceDiff = 0;
        if (reputation != 0) offer.specialPriceDiff -= static_cast<int>(std::floor(static_cast<float>(reputation) * offer.priceMultiplier));
        if (heroAmplifier < 0) continue;
        const float share = 0.3f + 0.0625f * static_cast<float>(heroAmplifier);
        offer.specialPriceDiff -= std::max(1, static_cast<int>(std::floor(static_cast<double>(share) * static_cast<double>(offer.costA.count))));
    }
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
    updateSpecialPrices(*villager->trader, villagerReputation(villager->trader->gossip, kPlayerGossipTarget, gameTime_), effectAmplifier("hero_of_the_village"));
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
    addStat("custom/talked_to_villager");
    return true;
}

// MerchantMenu.setSelectionHint and updateSellingItem: the chosen offer's costs go into the two slots (they are the window's own: the player's
// inventory is only charged when the result is taken), and so does what the offer gives.
void GameSession::selectVillagerTrade(int index) {
    Mob* mob = tradeVillager();
    if (mob == nullptr || index < 0 || index >= static_cast<int>(mob->trader->offers.size())) return;
    tradeSelection_ = index;
    refreshTradeSlots();
    // MerchantContainer.setSelectionHint -> updateSellItem -> Villager.notifyTradeUpdated: a result the player can take means the villager says
    // yes, an empty result no. It sounds only once the ambient timer has run 20 ticks since the villager's last sound (the game's check).
    if (mob->ambientTimer > -kVillagerAmbientInterval + 20) {
        mob->ambientTimer = -kVillagerAmbientInterval;
        const std::array<double, 3> where = {mob->x, mob->y, mob->z};
        playWorldSound(tradeSlots_.item(2).isEmpty() ? "entity.villager.no" : "entity.villager.yes", SoundSource::Neutral, 1.0f,
                       0.9f + randomFloat() * 0.2f, &where);
    }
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
    addStat("custom/traded_with_villager");
    if (advancementTree_ && !remote_) {  // VillagerTradeTrigger: the trade, and the height the player trades at (trade_at_world_height)
        advancementTree_->traded(advancements_, player_.y, [this](const AdvancementDef& d) {
            advancements_.erase(d.id);  // (grantAdvancement adds it again and tells the chat)
            grantAdvancement(d.id);
        });
    }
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
            const auto more = tradeData_->rollOffers(trader.profession, trader.level, tradeRandom_, enchantments(), villagerTypeName(mob->variant));
            trader.offers.insert(trader.offers.end(), more.begin(), more.end());
        }
    }
    if (trader.level > before) playWorldSound("entity.player.levelup", SoundSource::Neutral, 1.0f, 1.0f, &where);
    // Villager.notifyTrade: the ambient timer starts again. Taking a result plays no sound in the game (entity.villager.trade is the villager's
    // ambient while its window is open, which Falcon does not make yet).
    mob->ambientTimer = -kVillagerAmbientInterval;
    // Villager.customServerAiStep's TRADE event (ReputationEventType.TRADE, a tick after the trade): the villager remembers the trade as a
    // TRADING gossip of 2 about the player, and its prices for this player are worked out again (Villager.onReputationEventFrom).
    addVillagerGossip(trader.gossip, gameTime_, kPlayerGossipTarget, GossipType::Trading, 2);
    updateSpecialPrices(trader, villagerReputation(trader.gossip, kPlayerGossipTarget, gameTime_), effectAmplifier("hero_of_the_village"));
    remoteMenu_->traderLevel = trader.level;
    remoteMenu_->traderXp = trader.xp;
    remoteMenu_->offers.clear();
    for (const MerchantOffer& each : trader.offers) remoteMenu_->offers.push_back(listedOffer(each));
    refreshTradeSlots();
    falcon::log::line("trade: %s #%d offer %d (%d of %d uses), villager xp %d level %d; paid %s, %s left\n", mob->species->id, mob->id, index, offer.uses, offer.maxUses, trader.xp,
                      trader.level, describeStack(costA).c_str(), std::to_string(heldCount(inventory_, costA)).c_str());
}

// FALCON_TEST_VILLAGER=farmer (or farmer:4 for a villager of that level): a villager of that profession (or of none) two and a half blocks in front
// of the player, once the world is ready (a test aid, as FALCON_TEST_CONTAINER is: a scripted capture cannot type /summon).
void GameSession::openTestVillager() {
    static const char* const setting = std::getenv("FALCON_TEST_VILLAGER");
    static bool done = false;
    if (setting == nullptr || done || !ready_ || mobSim_ == nullptr) return;
    done = true;
    std::string profession = setting;
    int level = 1;
    if (const std::size_t colon = profession.find(':'); colon != std::string::npos) {
        level = std::clamp(std::atoi(profession.c_str() + colon + 1), 1, 5);
        profession.resize(colon);
    }
    const double yaw = static_cast<double>(player_.yaw) / 57.29577951308232;
    const double x = player_.x - std::sin(yaw) * 2.5, z = player_.z + std::cos(yaw) * 2.5;
    Mob* mob = mobSim_->spawn("villager", x, player_.y + 0.1, z, /*persistent=*/true);
    if (mob == nullptr || !mob->trader) return;
    mob->yaw = mob->yawo = player_.yaw + 180.0f;  // (it looks at the player)
    if (!profession.empty() && isTradingProfession(profession) && tradeData_ != nullptr) {  // (a workstation would do it too)
        mob->trader->profession = profession;
        for (int each = 1; each <= level; ++each) {  // (the offers of every level it has reached, as Villager.updateTrades makes them)
            mob->trader->level = each;
            const auto offers = tradeData_->rollOffers(profession, each, tradeRandom_, enchantments(), villagerTypeName(mob->variant));
            mob->trader->offers.insert(mob->trader->offers.end(), offers.begin(), offers.end());
        }
        mob->trader->xp = level > 1 ? villagerNextLevelXp(level - 1) : 0;  // (enough for that level, and no more)
        mob->trader->lastRestock = static_cast<int>(gameTime_);
    }
    falcon::log::line("FALCON_TEST_VILLAGER: villager #%d of %s at %.1f %.1f %.1f, level %d, %zu offers\n", mob->id, profession.c_str(), x, player_.y + 0.1, z, mob->trader->level,
                      mob->trader->offers.size());
}

}  // namespace falcon
