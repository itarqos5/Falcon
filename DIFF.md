# Falcon vs Minecraft 26.3: what is missing

Audited 2027-01-01 by reading `src/` and comparing it with the game's own `registries.json`, `commands.json` and worldgen data. Nothing was run, so this says what the code does not have.
What the code does have is not proven to match the game: much of it has never been played through.

## Menus

- Superflat worlds get no structures or decoration, and keep plains sky and grass colours.
- No **Realms**. LAN worlds are found and joined, but a Falcon world cannot be opened to LAN.
- F3 is partial: no allocation rate, network rates read 0, the profiler chart has three slices, the ping chart is empty, dump textures writes only the lightmap, and the sound entries and targeted entity and fluid tags are missing.
- Worlds saved by Minecraft are read in part: no entities, player position only in the Overworld, no LZ4-compressed or oversized (`.mcc`) chunks.

## Terrain

Last block-for-block comparison (not rerun here): Overworld 96.07 %, Nether 96.61 %, End 99.99 %. Most blocks are air or stone, so this flatters the details.

- **Villages generate empty**: no villagers and no iron golems. No structure template places its mobs (also no shulkers in End cities).
- The jungle temple is still a hand-built approximation. The game's pieces are used for the other temples, the monument, the mansion, trail ruins and camps, but they place no witch, cat, elder guardian, evoker or vindicator, and trail ruins' suspicious gravel holds no brushing loot.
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

- `/test` (the game test framework: test instance blocks and its runner) is not there.
- `/publish` always fails: there is no integrated server to open to others.
- `/posteffect` changes the picture on OpenGL only, not on Vulkan or Direct3D.
- `data`/`team`/`attribute`: attribute modifiers cannot be added by a command.
- A styled number format keeps named colours and text styles, not hex colours.

## Mobs and AI

- The AI is Falcon's own, not the game's goal and brain system, so behaviour differs in detail everywhere.
- The mannequin does not draw its description, hidden skin layers or main hand; a nautilus has no body armour or inventory screen; redstone does not light a sulfur cube's TNT, and one holding a block cannot be bucketed. None of the four, nor the cushion, has been watched in game.
- No **raids** or pillager waves.
- **Villagers**: no farming or food sharing, no bed claiming, no gossip or reputation, and no offers for treasure maps, dyed armor, potions or stew.
- A **creaking heart** brings out a creaking, without the comparator signal or the particle trails between them.
- Status effects on mobs are limited to instant health and damage, regeneration, poison, wither, speed and slowness, plus the four effects that act on death or when hurt.
- The **Ender Dragon** takes full damage on every part.
- Mobs do not trample farmland, and there are no spawn costs.
- Player effects that only show an icon: nausea, glowing, conduit power, hero of the village and the omens.
- Statistics not counted: animals bred, damage absorbed or resisted, nautilus distance, player kills, raids.
- 23 of 58 advancement triggers are not referenced, so the advancements that need them stay locked.

## Carried over from the earlier report, not rechecked

- **Multiplayer**: tested against one Paper server in offline mode only; online mode, containers, combat, riding, trading and signed chat are untested.
- **Shader packs**: compute programs need OpenGL 4.3; of 14 tested packs, Nostalgia, Mellow and Sundial Lite draw wrongly; on Vulkan, programs that write their own images or buffers are refused; on OpenGL ES (phones) compute programs do not run.
- **Resource packs**: no drag and drop; the incompatible-pack confirmation is skipped.
- **Potions and dispensers**: splash potions do not break on water, thrown potions and lingering clouds are not saved, dispensers cannot equip horses.
- **Weather**: multiplayer ignores the server's weather.
