# Falcon vs Minecraft 26.3: what is missing

Audited 2027-01-01 by reading `src/` and comparing it with the game's own `registries.json`, `commands.json` and worldgen data. Nothing was run, so this says what the code does not have.
What the code does have is not proven to match the game: much of it has never been played through.

## Menus

- **Re-Create** a world is a stub.
- Create New World has no **Customize** editors (Superflat, Single Biome) and no **Debug** world type.
- **Saved Hotbars** creative tab lists nothing.
- No **Realms** and no **LAN** world discovery.
- No **quick actions** (G) or **social interactions** (P) screens; the keys are listed in Controls only.
- No **Tab** keyboard focus navigation.
- The accessibility guide link and the Xbox settings button do nothing.
- F3 chords listed but not handled: crash, debug options, dump textures, dump version, reload resource packs, profiling, the three charts, lightmap, improved transparency, pause on lost focus, copy recreate command.
- A Minecraft world's region files are not read: it opens as a newly generated world with the same seed.

## Terrain

Last block-for-block comparison (not rerun here): Overworld 96.07 %, Nether 96.61 %, End 99.99 %. Most blocks are air or stone, so this flatters the details.

- **Villages generate empty**: no villagers and no iron golems. No structure template places its mobs (also no shulkers in End cities).
- **Coral reefs** are not generated.
- **Mangroves have no roots** (`mangrove_root_placer`) and no hanging propagules (`attached_to_leaves`).
- The **pale moss** tree decorator is missing.
- Hand-built approximations instead of the game's layout: desert pyramid, jungle temple, swamp hut, woodland mansion, ocean monument, trail ruins, abandoned camps, buried treasure.
- Structure processors not ported: block ageing (mossy and cracked ruined portals) and lava submersion.
- Nether fossils do not reshape the ground around them.
- LODs show the surface only, without mineshafts, trial chambers or ancient cities.

## Blocks, items and crafting

- No **enchantment glint**.
- **Armor trims** are made and named in tooltips but not drawn.
- **Maps** have no markers or player arrow, and cannot be extended (`crafting_special_mapextending`).
- Pistons move in one tick: no sliding block and no pushing of entities.
- The fishing rod cannot hook entities.
- Loot: 25 of 42 loot functions and 9 of 20 conditions are not referenced in the code, among them `furnace_smelt`, `exploration_map`, `set_random_dyes`, `set_random_potion` and `enchanted_count_increase`.
- Particles: 34 of 128 types are not referenced (for example sonic boom, shriek, sculk charge, vibration, vault and trial spawner effects, geysers).

## Commands

- Server administration: `ban`, `ban-ip`, `banlist`, `pardon`, `pardon-ip`, `kick`, `op`, `deop`, `whitelist`, `publish`, `unpublish`, `stop`, `setidletimeout`, `transfer`.
- Also missing: `debug`, `jfr`, `perf`, `test`, `fetchprofile`, `version`, `posteffect`, `waypoint`, `forceload`.
- A few argument forms are refused, such as a styled scoreboard number format and some `data modify` sources.

## Mobs and AI

- The AI is Falcon's own, not the game's goal and brain system, so behaviour differs in detail everywhere.
- Entities not there at all: **mannequin, sulfur cube, zombie nautilus** (and the cushion object).
- No **raids** or pillager waves.
- **Villagers**: no farming or food sharing, no bed claiming, no gossip or reputation, and no offers for treasure maps, dyed armor, potions or stew.
- A **creaking heart** only makes its sound; it does not bring out a creaking.
- Status effects on mobs are limited to instant health and damage, regeneration, poison, wither, speed and slowness, plus the four effects that act on death or when hurt.
- The **Ender Dragon** takes full damage on every part.
- Mobs do not trample farmland, and there are no spawn costs.
- Player effects that only show an icon: nausea, glowing, conduit power, hero of the village, breath of the nautilus and the omens.
- Statistics not counted: animals bred, damage absorbed or resisted, nautilus distance, player kills, raids.
- 23 of 58 advancement triggers are not referenced, so the advancements that need them stay locked.

## Carried over from the earlier report, not rechecked

- **Multiplayer**: tested against one Paper server in offline mode only; online mode, containers, combat, riding, trading and signed chat are untested.
- **Shader packs**: no compute shaders or custom 3D textures; 7 tested packs draw wrongly; Vulkan cannot run packs.
- **Resource packs**: no drag and drop; the incompatible-pack confirmation is skipped.
- **Potions and dispensers**: splash potions do not break on water, thrown potions and lingering clouds are not saved, dispensers cannot equip horses.
- **Weather**: multiplayer ignores the server's weather.
