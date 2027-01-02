# Falcon vs Minecraft 26.3: what is missing

Audited 2027-01-01 by reading `src/` and comparing it with the game's own `registries.json`, `commands.json` and worldgen data, and updated 2027-01-02 for what has been done since. Nothing was run, so this says what the code does not have.
What the code does have is not proven to match the game: much of it has never been played through.

## Menus

- Superflat worlds get no structures or decoration, and keep plains sky and grass colours.
- No **Realms**. LAN worlds are found and joined, but a Falcon world cannot be opened to LAN.
- F3 is partial: no allocation rate, network rates read 0, the profiler chart has three slices, the ping chart is empty, dump textures writes only the lightmap, and the sound entries and targeted entity and fluid tags are missing.
- Worlds saved by Minecraft are read in part: creatures, frames, paintings, stands, boats and carts come with their chunks (dropped items, projectiles and floor or ceiling frames do not), the player position only in the Overworld, no LZ4-compressed or oversized (`.mcc`) chunks.

## Terrain

Last block-for-block comparison (not rerun here): Overworld 96.07 %, Nether 96.61 %, End 99.99 %. Most blocks are air or stone, so this flatters the details.

- The jungle temple is still a hand-built approximation.
- Structure processors not ported: lava submersion (ruined portals in lava).
- Nether fossils do not reshape the ground around them.
- LODs show the surface only, without mineshafts, trial chambers or ancient cities.

## Blocks, items and crafting

- Loot: `copy_components` covers custom names, shulker box contents, pot sherds, banner patterns and a hive's bees, not the rest (a player head's profile, for one).

## Commands

- `/test` (the game test framework: test instance blocks and its runner) is not there.
- `/publish` always fails: there is no integrated server to open to others.
- `/posteffect` changes the picture on OpenGL only, not on Vulkan or Direct3D.
- `data`/`team`/`attribute`: attribute modifiers cannot be added by a command.
- A styled number format keeps named colours and text styles, not hex colours.

## Mobs and AI

- The AI is Falcon's own, not the game's goal and brain system, so behaviour differs in detail everywhere.
- The mannequin does not draw its description, hidden skin layers or main hand; a nautilus has no body armour or inventory screen; redstone does not light a sulfur cube's TNT, and one holding a block cannot be bucketed. None of the four, nor the cushion, has been watched in game.
- **Villagers**: bed claiming is partial, and gossip changes prices without all of the game's sources.
- Status effects on mobs: absorption, health boost and hunger do nothing on them.
- There are no spawn costs.

## Carried over from the earlier report, not rechecked

- **Multiplayer**: tested against one Paper server in offline mode only; online mode, containers, combat, riding, trading and signed chat are untested.
- **Shader packs**: compute programs need OpenGL 4.3; of 14 tested packs, Nostalgia, Mellow and Sundial Lite draw wrongly; on Vulkan, programs that write their own images or buffers are refused; on OpenGL ES (phones) compute programs do not run.
- **Resource packs**: no drag and drop; the incompatible-pack confirmation is skipped.
- **Potions and dispensers**: splash potions do not break on water, thrown potions and lingering clouds are not saved, dispensers cannot equip horses.
- **Weather**: multiplayer ignores the server's weather.
