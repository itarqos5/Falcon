# What the mod API cannot do yet

An honest list, so that nobody has to find these out by trying. Everything in [api-reference.md](api-reference.md) works; this is what is not there.

## The game's content

- **No mobs, projectiles or physics.** A mod can summon block, item and text displays and its own generic entities, and move them every tick
  ([api-reference.md](api-reference.md), `displays`) - but nothing walks, falls, collides, fights or drops anything, and there is no mob, projectile or item entity of
  the mod's own. What a display shows is an item or a block the game already has: a mod cannot draw a model of its own outside a resource pack.
- **No particle of its own.** `particles_spawn` throws the game's own named bursts; there is no custom picture, custom gravity, drag or collision, and no flat
  (ground-aligned) particle. What the game does not have in its `particles/*.json`, a mod cannot show. **Every particle falls**: the engine's own gravity is not in
  the ABI, so a cloud that is meant to hang in the air is spawned again every tick (a vortex is fresh particles, not a lifetime-long one - see
  [blackhole.md](blackhole.md)).
- **No recipes, loot tables, sounds or tags of its own.** A mod's block or item is not in any recipe, cannot be cooked, and has no drop table beyond "itself". A mod
  cannot add a sound event: `sound_play` plays one the game already has.
- **No custom block behaviour.** A mod block is a plain full cube (or a smaller model of its own with the "not a full cube" flag). No redstone, no container, no growth,
  no fluid, no custom collision or outline shape, no block entity.
- **No item behaviour.** An item is a stack: no custom use action, no durability behaviour, no food, no tool. `register_item` sets a max stack, a max damage and a rarity;
  the game's own mechanics apply, and there are none for an item without a class of its own.
- **No tints of its own** for an item model; a tint index resolves against the game's own tints.
- **No custom models of its own beyond a resource pack**: an item's picture and a block's model are JSON in a pack ([registry.md](registry.md)), not something the mod's
  code produces.
- **No registry queries.** A mod cannot ask whether an item or a block exists, cannot list the game's blocks or items, and cannot read the game's data files
  (`registries.json`, the loot tables, the recipes). What it can read is one block at a time in the world (`world_block`), by coordinates.
- **No datapack-style data**: a mod cannot add a recipe, a tag, a loot table or a worldgen feature by shipping JSON either - Falcon reads those from the game's own
  data folder, and a mod's resource pack is assets only.
- **A creative tab of its own** is not in the API: a mod's items go to Ingredients and Search.

## The new systems' edges

- **Displays are not saved.** They belong to the world that is open (they do survive a trip to another dimension and back), and a mod that wants them again summons
  them from `kEventWorldLoad`.
- **A mod can only reach its own displays.** There is no "list the displays", and `display_number` answers 0 for an id that is not the mod's own; two mods cannot
  see, move or remove each other's.
- **A display moves a tick at a time.** `display_move` steps a position, drawn interpolated between ticks only - there is no per-frame position function. The
  transformation can be eased (`display_set_transform`'s last argument), but a mod that wants an orbit computes the next position every tick.
- **An item display is held the one way** (the game's `fixed` context, as if in an item frame): the other display contexts (head, ground, gui, hand) are not in the
  ABI yet.
- **The title and the action bar are one each**, as in the game: two mods do not get two of them, the last one shown owns it, and only the owner can retime or clear
  it.
- **The entity tick has one budget for all of a mod's entities** (4 ms a tick, [events.md](events.md)): a mod with a thousand of them must move each one cheaply.

## The world and the game

- **Block read and write only** for the world: no chunk, no light, no biome, no structure, no entity, no player inventory, no NBT.
- **No ticking of its own**: no block ticks, no scheduled work, no timers. A mod works from `kEventTick`/`kEventFrame` and counts frames itself.
- **No screens of its own.** A mod cannot open a screen or add a button to one (the JVM mods can add a button; that is the VM's API, not this one). `kEventScreenOpened`
  tells it a screen opened, and a click is not a thing it can hear.
- **No mouse or scroll input** other than the keys it binds.
- **No text formatting helpers**: chat and HUD text are plain UTF-8; the game's `§`-codes go through as they are, and there is no `Text.translatable` for a mod's own
  keys (a mod can read its language file itself with `config_*` - it cannot ship one that Falcon merges).
- **No network, ever** - not a limitation to be lifted, but the point ([sandbox.md](sandbox.md)). A mod that wants data from the internet needs a separate tool to
  download it.

## The API's edges

- **Key binds do not take effect until the client is restarted** ([hot-reload.md](hot-reload.md)); blocks and items take effect in the next world.
- **Chat a mod sends is local**: `chat_send` puts a line in the player's own chat; it is not sent to a server, and a server's chat cannot be answered by a mod.
- **The sender of a chat line is empty**: the packet Falcon reads keeps the display text only.
- **Numbers are 32 bits.** There is no `i64` in the ABI: a damage arrives in hundredths of a heart, and a mod that needs a 64-bit value carries it as two numbers.
- **One export**: `falcon_on_event`. A mod cannot expose functions for another mod to call; there is no cross-mod API on this side.
- **A mod cannot stop an event.** It hears a block being broken, it cannot cancel it or change the drop.
- **Some events are not fired yet**: `kEventItemUsed` is delivered when the player *starts using* the item in hand (a bow, food, a spyglass), not for every right click;
  and there is no event for a block being *used* (a chest opened, a lever flipped).
- **No bulk registration from the start function**: a module with a start section is refused, so everything a mod wants at load time is registered from `kEventInit`.

## Things that are Falcon's, not this API's

- The terrain, mobs and structures are Falcon's own approximations in places (`docs/GAMEPLAY.md`); a mod sees the same world the player does, including its gaps.
- **Mods are not on the client's server list of "what the server allows": in multiplayer a mod is a client-side thing only, and a server cannot ask for or refuse one.
  A block a mod sets on a server is set locally and the server corrects it (`setblock` over the network is not something this API does); reading the world works.
