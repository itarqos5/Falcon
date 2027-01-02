// A mod's item, block and recipes: the records a mod registers (game/mod_registration.hpp) turned into the game's own tables (ItemRegistry::extended,
// BlockRegistry::extended, RecipeManager::extended), and what the game then does with them - what a tool mines and how fast, what a block is for the tags, the
// recipe book laying a mod's recipe out and the player crafting it, and a furnace cooking one.
#include "test_items_support.hpp"

#include "falcon/game/mining.hpp"
#include "falcon/game/mod_registration.hpp"
#include "falcon/world/block_tags.hpp"

namespace {

// The block of the example mod: a full cube that gives off light and wants a pickaxe.
ExtraBlock rubyBlockDef() {
    ExtraBlock def;
    def.name = "examplemod:ruby_block";
    def.hardness = 3.0f;
    def.resistance = 6.0f;
    def.light = 15;
    def.requiresTool = true;
    def.sound = "amethyst_block";
    def.tags = {"minecraft:mineable/pickaxe"};
    return def;
}

// The item of the example mod that places it.
ExtraItem rubyBlockItemDef() {
    ExtraItem def;
    def.name = "examplemod:ruby_block";
    def.translationKey = "block.examplemod.ruby_block";
    def.itemModel = "examplemod:ruby_block";
    def.block = "examplemod:ruby_block";
    return def;
}

ExtraItem rubyItemDef() {
    ExtraItem def;
    def.name = "examplemod:ruby";
    def.translationKey = "item.examplemod.ruby";
    def.itemModel = "examplemod:ruby";
    def.rarity = Rarity::Uncommon;
    return def;
}

// A mod's pickaxe: a diamond's durability and a diamond tool's rule, and what it is worth in the hand.
ExtraItem rubyPickaxeDef() {
    ExtraItem def;
    def.name = "examplemod:ruby_pickaxe";
    def.translationKey = "item.examplemod.ruby_pickaxe";
    def.itemModel = "examplemod:ruby_pickaxe";
    def.maxStack = 1;
    def.maxDamage = 1561;
    def.rarity = Rarity::Rare;
    def.glint = true;
    def.isTool = true;
    def.toolDamagePerBlock = 1;
    def.toolRules = {{"#minecraft:mineable/pickaxe", true, 8.0f, 1}, {"examplemod:ruby_block", true, 12.0f, 1}};
    def.attackDamageBonus = 4.0f;
    def.attackSpeedBonus = -2.8f;
    def.enchantability = 10;
    def.repairItems = "minecraft:diamond";
    def.fuelBurnTicks = 0;
    return def;
}

ExtraItem rubyAppleDef() {
    ExtraItem def;
    def.name = "examplemod:ruby_apple";
    def.translationKey = "item.examplemod.ruby_apple";
    def.itemModel = "examplemod:ruby_apple";
    def.rarity = Rarity::Rare;
    def.food = FoodInfo{4, 2.4f, true};
    def.consumable = true;
    def.consumeSeconds = 1.0f;
    def.consumeAnimation = "eat";
    def.consumeSound = "entity.generic.eat";
    def.consumeParticles = true;
    def.consumeEffects = {{"regeneration", 100, 1, true, 1.0f}};
    def.useRemainder = "minecraft:bowl";
    return def;
}

}  // namespace

void test_mod_items_and_recipes() {
    // A tool's rules and a stack's name are looked up in the *installed* registries (ItemStack::type is itemRegistry()), so the mod's tables are installed here for
    // the checks below and the ones that were there are put back at the end: this test is not their only user.
    const auto previousBlocks = currentBlockRegistry();
    const auto previousItems = currentItemRegistry();
    const auto previousRecipes = currentRecipeManager();

    // ---- a mod's block: what it sets reaches the state the world works with ----
    const auto blocks = BlockRegistry::extended(*BlockRegistry::makeMinimal(), {rubyBlockDef()});
    const auto rubyBlock = blocks->findBlock("examplemod:ruby_block");
    CHECK(rubyBlock.has_value() && blocks->stateCount() == BlockRegistry::makeMinimal()->stateCount() + 1);
    if (!rubyBlock) return;
    installBlockRegistry(blocks);
    const StateInfo& info = blocks->state(blocks->defaultState(*rubyBlock));
    CHECK(info.hardness == 3.0f && info.explosionResistance == 6.0f && info.emission == 15);  // (its light: glowstone's)
    CHECK(info.has(kStateRequiresTool) && info.has(kStateOpaqueCube) && info.has(kStateFullCollision) && info.has(kStateHasModel));
    CHECK(blocks->type(*rubyBlock).sound == "amethyst_block" && blocks->type(*rubyBlock).item == "examplemod:ruby_block");

    // ---- a mod's items: every field of ItemType that its record carries ----
    const auto base = ItemRegistry::makeMinimal(blocks.get());
    const auto items = ItemRegistry::extended(*base, {rubyItemDef(), rubyPickaxeDef(), rubyAppleDef(), rubyBlockItemDef()}, blocks.get());
    CHECK(items->size() == base->size() + 4);
    installItemRegistry(items);
    const auto ruby = items->find("examplemod:ruby");
    const auto pickaxe = items->find("examplemod:ruby_pickaxe");
    const auto apple = items->find("examplemod:ruby_apple");
    const auto blockItem = items->find("examplemod:ruby_block");
    CHECK(ruby && pickaxe && apple && blockItem);
    if (!ruby || !pickaxe || !apple || !blockItem) return;
    const ItemType& pick = items->item(*pickaxe);
    CHECK(pick.maxStack == 1 && pick.maxDamage == 1561 && pick.isDamageable());  // (a diamond pickaxe's wear)
    CHECK(pick.isTool && pick.toolDamagePerBlock == 1 && pick.toolRules.size() == 2);
    CHECK(!pick.toolRules.empty() && pick.toolRules[0].blocks == "#minecraft:mineable/pickaxe" && pick.toolRules[0].hasSpeed && pick.toolRules[0].speed == 8.0f &&
          pick.toolRules[0].correctForDrops == 1);
    CHECK(pick.attackDamage() == 5.0f && std::abs(pick.attackSpeed() - 1.2f) < 1e-6f && pick.hasAttackModifiers);  // 1 + 4, 4 - 2.8
    CHECK(pick.enchantability == 10 && pick.repairItems == "minecraft:diamond" && pick.rarity == Rarity::Rare && pick.glint);
    CHECK(items->item(*ruby).maxStack == 64 && !items->item(*ruby).isDamageable() && !items->item(*ruby).consumable);
    // the block item places its block, and the block's own item is the mod's: the two directions the drops and placing ask
    CHECK(items->item(*blockItem).blockIndex == *rubyBlock && items->itemOfBlock(*rubyBlock) == *blockItem);
    // a food is consumable, with what eating it takes and what it applies
    const ItemType& eat = items->item(*apple);
    CHECK(eat.consumable && eat.food.has_value() && eat.food->nutrition == 4 && eat.food->saturation == 2.4f && eat.food->canAlwaysEat);
    CHECK(eat.consumeSeconds == 1.0f && eat.consumeAnimation == "eat" && eat.consumeSound == "entity.generic.eat" && eat.consumeEffects.size() == 1 &&
          eat.consumeEffects[0].id == "regeneration" && eat.consumeEffects[0].duration == 100 && eat.consumeEffects[0].amplifier == 1);
    CHECK(eat.useRemainder == "minecraft:bowl");
    // What the conversion made of the records, as numbers (what a report on them quotes).
    std::printf("mod item %s: maxStack %d, maxDamage %d, tool %d with %zu rules, attack %.2f at %.2f, enchantability %d, repairs with %s, block %d\n", pick.name.c_str(),
                pick.maxStack, pick.maxDamage, pick.isTool ? 1 : 0, pick.toolRules.size(), pick.attackDamage(), pick.attackSpeed(), pick.enchantability,
                pick.repairItems.c_str(), items->item(*blockItem).blockIndex);
    std::printf("mod item %s: food %d, effects %zu, consumes in %.1fs, leaves %s, rarity %d, glint %d\n", eat.name.c_str(), eat.food ? eat.food->nutrition : 0,
                eat.consumeEffects.size(), static_cast<double>(eat.consumeSeconds), eat.useRemainder.c_str(), static_cast<int>(eat.rarity), eat.glint ? 1 : 0);
    std::printf("mod block %s: hardness %.1f, resistance %.1f, light %d, requires a tool %d, sound %s\n", blocks->type(*rubyBlock).name.c_str(), info.hardness,
                info.explosionResistance, static_cast<int>(info.emission), info.has(kStateRequiresTool) ? 1 : 0, blocks->type(*rubyBlock).sound.c_str());
    // the ids go on from the game's, and a name the registry already has is not taken twice
    CHECK(items->item(*ruby).protocolId == base->size() && ItemRegistry::extended(*items, {rubyItemDef()}, blocks.get())->size() == items->size());

    // ---- the tags: a mod's block in one, so the game's own tool is the right one for it ----
    {
        BlockTags tags(std::filesystem::path("no such tag folder"), *blocks);
        const auto stone = static_cast<std::size_t>(*blocks->findBlock("stone"));
        CHECK(!tags.contains("minecraft:mineable/pickaxe", stone));
        tags.define("minecraft:mineable/pickaxe", {"examplemod:ruby_block", "examplemod:no_such_block"});  // (a name that is no block is ignored)
        CHECK(tags.contains("minecraft:mineable/pickaxe", static_cast<std::size_t>(*rubyBlock)) && !tags.contains("minecraft:mineable/pickaxe", stone));
        tags.define("minecraft:needs_iron_tool", {"examplemod:ruby_block"});
        CHECK(tags.contains("minecraft:needs_iron_tool", static_cast<std::size_t>(*rubyBlock)));
    }

    // ---- what the mod's tool does to the mod's block: the tag's speed (8) for the diamond rule, and a rule that names the block itself (12) ----
    {
        BlockTags tags(std::filesystem::path("no such tag folder"), *blocks);
        tags.define("minecraft:mineable/pickaxe", {"examplemod:ruby_block"});
        MiningRules mining(*blocks, tags);
        const Block state = blocks->defaultState(*rubyBlock);
        CHECK(mining.toolSpeed(ItemStack(*pickaxe, 1), state) == 8.0f);  // (the tag's rule is the first one that names the block: a diamond tool's speed)
        CHECK(mining.correctForDrops(ItemStack(*pickaxe, 1), state) && !mining.correctForDrops(ItemStack(*ruby, 1), state));
        // ... and the tag on its own is what the diamond rule is for: a tool with only that rule is fast on the block once the block is in the tag
        ExtraItem tagOnly = rubyPickaxeDef();
        tagOnly.toolRules = {{"#minecraft:mineable/pickaxe", true, 8.0f, 1}};
        const auto tagTool = ItemRegistry::extended(*base, {tagOnly}, blocks.get());
        const auto tagPick = tagTool->find("examplemod:ruby_pickaxe");
        CHECK(tagPick.has_value());
        if (tagPick) {
            installItemRegistry(tagTool);  // (the tool's own table: a stack's rules are read through the installed registry)
            CHECK(MiningRules(*blocks, tags).toolSpeed(ItemStack(*tagPick, 1), state) == 8.0f);
            // a block that needs a tool gives nothing to a tool with no rule that names it (the tag is what makes the rule name it)
            BlockTags empty(std::filesystem::path("no such tag folder"), *blocks);
            CHECK(MiningRules(*blocks, empty).toolSpeed(ItemStack(*tagPick, 1), state) == 1.0f);
            installItemRegistry(items);
        }
    }

    // ---- the record a mod's own calls land on ----
    {
        ModRegistrations record("examplemod");
        CHECK(record.empty() && record.owner() == "examplemod");
        CHECK(record.registerItem(rubyItemDef()) && record.registerBlock(rubyBlockDef()) && record.items().size() == 1 && record.blocks().size() == 1);
        ExtraShapedRecipe shaped;
        shaped.id = "examplemod:ruby_block";
        shaped.pattern = {"RR", "RR"};
        shaped.key = {{'R', {"examplemod:ruby"}}};
        shaped.result = "examplemod:ruby_block";
        CHECK(record.addShapedRecipe(shaped) && record.recipes().shaped.size() == 1);
        CHECK(!record.addShapedRecipe(ExtraShapedRecipe{}));  // (no result, no pattern: refused, and nothing is added)
        CHECK(record.recipes().size() == 1);
        ExtraShapelessRecipe shapeless;
        shapeless.id = "examplemod:ruby_apple";
        shapeless.ingredients = {{"examplemod:ruby"}, {"minecraft:apple"}};
        shapeless.result = "examplemod:ruby_apple";
        ExtraCookingRecipe cooking;
        cooking.id = "examplemod:ruby_from_ruby_block";
        cooking.ingredient = {"examplemod:ruby_block"};
        cooking.result = "examplemod:ruby";
        ExtraBrewingRecipe brewing;
        brewing.id = "examplemod:strength_from_ruby";
        brewing.inputPotion = "water";
        brewing.reagent = {"examplemod:ruby"};
        brewing.outputPotion = "strength";
        CHECK(record.addShapelessRecipe(shapeless) && record.addCookingRecipe(cooking) && record.addBrewingRecipe(brewing));
        CHECK(record.recipes().size() == 4 && record.recipes().shapeless.size() == 1 && record.recipes().cooking.size() == 1 && record.recipes().brewing.size() == 1);
        // the allowance: a mod cannot fill the tables
        for (std::size_t i = record.recipes().size(); i < kMaxModRecipes; ++i) CHECK(record.addShapedRecipe(shaped));
        CHECK(!record.addShapedRecipe(shaped) && record.recipes().size() == kMaxModRecipes);
        record.clear();  // (the mod was unloaded: its recipes go with it)
        CHECK(record.empty() && record.recipes().size() == 0);
    }

    // ---- the recipes a mod adds, against its own items and the game's ----
    ExtraRecipes extra;
    {
        ExtraShapedRecipe shaped;  // 4 rubies -> a block, in the inventory's own 2 x 2
        shaped.id = "examplemod:ruby_block";
        shaped.pattern = {"RR", "RR"};
        shaped.key = {{'R', {"examplemod:ruby"}}};
        shaped.result = "examplemod:ruby_block";
        extra.shaped.push_back(shaped);
        ExtraShapedRecipe sameGrid;  // the game's own stick recipe, written again: the game's is found first
        sameGrid.id = "examplemod:stick_again";
        sameGrid.pattern = {"P", "P"};
        sameGrid.key = {{'P', {"#minecraft:planks"}}};  // (a tag: the planks of the game's own tag table)
        sameGrid.result = "examplemod:ruby_block";
        sameGrid.count = 9;
        extra.shaped.push_back(sameGrid);
    }
    {
        ExtraShapelessRecipe shapeless;  // a ruby and an apple
        shapeless.id = "examplemod:ruby_apple";
        shapeless.ingredients = {{"examplemod:ruby"}, {"minecraft:apple"}};
        shapeless.result = "examplemod:ruby_apple";
        extra.shapeless.push_back(shapeless);
        ExtraShapelessRecipe gone;  // names an item that is not there: dropped
        gone.id = "examplemod:nothing";
        gone.ingredients = {{"examplemod:nope"}};
        gone.result = "examplemod:ruby";
        extra.shapeless.push_back(gone);
        ExtraCookingRecipe cooking;  // a blast furnace turns a ruby block back into a ruby
        cooking.id = "examplemod:ruby_from_ruby_block";
        cooking.kind = CookingKind::Blasting;
        cooking.ingredient = {"examplemod:ruby_block"};
        cooking.result = "examplemod:ruby";
        cooking.cookingTime = 100;
        cooking.experience = 0.7f;
        extra.cooking.push_back(cooking);
        ExtraBrewingRecipe brewing;  // water and a ruby make a potion of strength
        brewing.id = "examplemod:strength_from_ruby";
        brewing.inputPotion = "water";
        brewing.reagent = {"examplemod:ruby"};
        brewing.outputPotion = "strength";
        extra.brewing.push_back(brewing);
        ExtraBrewingRecipe notABottle;  // the game's own apple is no bottle: dropped
        notABottle.id = "examplemod:bad_brew";
        notABottle.input = "minecraft:apple";
        notABottle.inputPotion = "water";
        notABottle.reagent = {"examplemod:ruby"};
        notABottle.outputPotion = "strength";
        extra.brewing.push_back(notABottle);
    }
    CHECK(extra.size() == 7);
    const auto minimal = RecipeManager::makeMinimal(*items);
    std::size_t dropped = 0;
    const auto manager = RecipeManager::extended(*minimal, extra, *items, std::filesystem::path("no such data folder"), dropped);
    CHECK(dropped == 2);  // (the shapeless one with a name that is not there, and the brew that is no bottle)
    CHECK(manager->shaped().size() == minimal->shaped().size() + 2 && manager->shapeless().size() == minimal->shapeless().size() + 1);
    CHECK(manager->cooking().size() == minimal->cooking().size() + 1 && manager->brewing().size() == minimal->brewing().size() + 1);
    // The mods' recipes as the table holds them: the ids, what they make and how.
    for (const ShapedRecipe& r : manager->shaped()) {
        if (r.id.rfind("examplemod:", 0) == 0) std::printf("mod recipe (shaped) %s: %dx%d, %d of %s\n", r.id.c_str(), r.width, r.height, r.result.count, r.result.type().name.c_str());
    }
    for (const ShapelessRecipe& r : manager->shapeless()) {
        if (r.id.rfind("examplemod:", 0) == 0) std::printf("mod recipe (shapeless) %s: %zu ingredients, %d of %s\n", r.id.c_str(), r.ingredients.size(), r.result.count, r.result.type().name.c_str());
    }
    for (const CookingRecipe& r : manager->cooking()) {
        if (r.id.rfind("examplemod:", 0) == 0) std::printf("mod recipe (cooking %d) %s: %d ticks, %.2f xp, %d of %s\n", static_cast<int>(r.kind), r.id.c_str(), r.cookingTime, static_cast<double>(r.experience), r.result.count, r.result.type().name.c_str());
    }
    for (const BrewingRecipe& r : manager->brewing()) {
        if (r.id.rfind("examplemod:", 0) == 0) std::printf("mod recipe (brewing) %s: %s + %zu reagents -> %s\n", r.id.c_str(), r.inputPotion.c_str(), r.reagent.size(), r.outputPotion.c_str());
    }

    {  // the grid: four rubies make the block, and the mod's recipe is found by the manager
        const std::vector<ItemStack> grid(4, ItemStack(*ruby, 1));
        const auto match = manager->find(CraftingInput::fromGrid(2, 2, grid));
        CHECK(match.has_value() && match->result.item == *blockItem && match->result.count == 1);
        // three rubies is not four: nothing matches
        std::vector<ItemStack> three(4);
        three[0] = ItemStack(*ruby, 1);
        three[1] = ItemStack(*ruby, 1);
        three[3] = ItemStack(*ruby, 1);
        CHECK(!manager->find(CraftingInput::fromGrid(2, 2, three)).has_value());
        // a mod recipe that repeats one of the game's loses to it: two planks still make sticks, not nine blocks of ruby
        std::vector<ItemStack> planks(2, S("oak_planks", 1));
        const auto sticks = manager->find(CraftingInput::fromGrid(1, 2, planks));
        CHECK(sticks.has_value() && sticks->result.item == itemNamed("stick") && sticks->result.count == 4);
        // the shapeless one: a ruby and an apple, either way round
        std::vector<ItemStack> two = {ItemStack(*ruby, 1), S("apple", 1)};
        const auto brewed = manager->find(CraftingInput::fromGrid(2, 1, two));
        CHECK(brewed.has_value() && brewed->result.item == *apple);
        std::swap(two[0], two[1]);
        CHECK(manager->find(CraftingInput::fromGrid(2, 1, two)).has_value());
    }
    {  // the furnace's side: the recipe a blast furnace cooks a ruby block by, with its own time and experience
        const CookingRecipe* recipe = manager->findCooking(CookingKind::Blasting, ItemStack(*blockItem, 1));
        CHECK(recipe != nullptr && recipe->result.item == *ruby && recipe->cookingTime == 100 && recipe->experience == 0.7f);
        CHECK(manager->findCooking(CookingKind::Smelting, ItemStack(*blockItem, 1)) == nullptr);  // (a blast furnace recipe, not a furnace one)
        // ... and a real blast furnace cooks it: a coal burns and 100 ticks later the ruby is out (the blast furnace goes through a recipe twice as fast)
        BlockStorage furnace(StorageKind::BlastFurnace);
        furnace.items.item(0) = ItemStack(*blockItem, 1);
        furnace.items.item(1) = S("coal", 1);
        tickFurnace(furnace, manager.get());
        CHECK(furnace.furnace.litTimeRemaining == 800);  // (a coal's 1600 ticks, halved)
        for (int i = 0; i < 100; ++i) tickFurnace(furnace, manager.get());
        CHECK(furnace.items.item(2).item == *ruby && furnace.items.item(2).count == 1 && furnace.items.item(0).isEmpty());
        CHECK(furnace.furnace.recipesUsed.size() == 1 && furnace.furnace.recipesUsed.begin()->second == 1);
    }
    {  // the brewing stand's side: water and a ruby make a potion of strength (PotionBrewing.getMatchingRecipe)
        const BrewingRecipe* recipe = manager->findBrewing(itemNamed("potion"), "water", *ruby);
        CHECK(recipe != nullptr && recipe->outputPotion == "strength" && recipe->output == itemNamed("potion"));
        CHECK(manager->isBrewingIngredient(*ruby));  // (what the stand's ingredient slot takes)
        CHECK(manager->findBrewing(itemNamed("potion"), "thick", *ruby) == nullptr);  // (only from water)
    }

    {  // the recipe book: a mod's recipe is listed, can be made, and the player can craft it
        installRecipeManager(manager);
        Rig rig;
        rig.inventory.item(0) = ItemStack(*ruby, 4);
        RecipeBook book(2, 2);
        book.refresh(rig.inventory);
        for (int i = 0; i < book.size(); ++i) {  // (the session unlocks a mod's recipes, which have no advancement to do it)
            for (const Ingredient& ingredient : book.recipe(i).ingredients) {
                for (const std::uint16_t id : ingredient.items) {
                    if (static_cast<Item>(id) == *ruby) book.state().known.insert(book.recipe(i).id);
                }
            }
        }
        book.refresh(rig.inventory);
        int index = -1;
        for (const RecipeBook::Button& button : book.buttons()) {
            for (const int recipe : button.recipes) {
                if (book.recipe(recipe).result.item == *blockItem) index = recipe;
            }
        }
        CHECK(index >= 0);  // (it is listed: the inventory holds what it takes)
        if (index >= 0) {
            CHECK(book.recipe(index).ingredients.size() == 4 && book.craftable(index));
            CHECK(book.place(index, *rig.menu, InventoryMenu::kCraftStart, InventoryMenu::kInvStart, InventoryMenu::kHotbarEnd, false));
            CHECK(rig.inventory.countOf(*ruby) == 0);
            CHECK_SLOT(rig, kRes, "examplemod:ruby_blockx1");
            rig.click(kRes, 0, ClickType::QuickMove);
            CHECK_SLOT(rig, kRes, "-");
            CHECK(rig.inventory.countOf(*blockItem) == 1 && rig.dropped.empty());
        }
    }

    // The tables the rest of this test file's tests were using.
    installBlockRegistry(previousBlocks ? previousBlocks : BlockRegistry::makeMinimal());
    installItemRegistry(previousItems ? previousItems : ItemRegistry::makeMinimal(&blockRegistry()));
    installRecipeManager(previousRecipes);
}
