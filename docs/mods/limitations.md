# What the mod API cannot do yet

An honest list, so that nobody has to find these out by trying. Everything in [api-reference.md](api-reference.md) works; this is what is not there.

## The game's content

- **No mob of its own, no projectile.** A mod can summon the game's own mobs (`world_spawn_mob`), real entities of its own with a hitbox, health, gravity and the
  player's blow (`entities`), and displays that draw a model - but an entity of its own has no brain: it does not walk, look for anything, fight or drop anything by
  itself, and the mod moves it from `kEventEntityTick`. A projectile is an entity with `noGravity` and a velocity, which it may build; nothing collides it with what it
  hits.
- **No particle of its own.** `particles_spawn` and the emitters throw the game's own named bursts; there is no custom picture. The emitters do carry the physics
  (gravity, drag, bounce, collision, a pull towards the emitter, the curves of size and opacity), so a vortex or a column of smoke is one emitter rather than a burst
  every tick - but what the game's assets do not have in `particles/*.json`, a mod cannot show.
- **A mod's recipes are in the table; a mod's loot tables and sounds are not.** The four kinds of recipe `recipe_*` registers are the game's own table's; a mod block's
  drop table is its own (`block_add_drop`), not a loot table of the game's; and `sound_play` plays a sound event the game already has (a mod ships no `sounds.json`).
- **A mod's block and item do more than they did, but not everything**: a block has one state (no age property, no stairs' four fashions), no custom collision or
  outline shape, no block entity, no fluid; an item has a tool rule, a food, an armour slot and a fuel time, but no use action of its own (a custom right click, a bow
  that charges), and no custom durability behaviour beyond its max damage.
- **No tints of its own** for an item model; a tint index resolves against the game's own tints.
- **No custom models of its own beyond a resource pack**: an item's picture and a block's model are JSON in a pack ([registry.md](registry.md)), not something the mod's
  code produces. A mod **entity** may bring a model of its own boxes (`entity_model_part`) with a picture from its pack, which is the one place a mod's code decides
  what a thing looks like.
- **No registry queries.** A mod cannot ask whether an item or a block exists, cannot list the game's blocks or items, and cannot read the game's data files
  (`registries.json`, the loot tables, the recipes). What it can read is one block at a time in the world (`world_block`, `world_block_state`), by coordinates, and the
  names it registers are checked where the tables are built.
- **No datapack-style data**: a mod cannot add a tag, a loot table or a worldgen feature by shipping JSON either - Falcon reads those from the game's own data folder,
  and a mod's resource pack is assets only. (Its recipes go through the ABI instead.)
- **A creative tab of its own** is not in the API: a mod's items go to Ingredients and Search.

## The new systems' edges

- **Displays are not saved.** They belong to the world that is open (they do survive a trip to another dimension and back), and a mod that wants them again summons
  them from `kEventWorldLoad`. A **real mod entity** may ask to be saved (`entity_set_flag` 3), and comes back with the world as the save kept it.
- **A mod can only reach its own displays and its own entities.** There is no "list them", and an id that is not the mod's own is `-3`; two mods cannot see, move or
  remove each other's, and a display id and an entity id are two different spacings (`kEventModEntityTick` and `kEventEntityTick`).
- **A display moves a tick at a time.** `display_move` steps a position, drawn interpolated between ticks only - there is no per-frame position function. The
  transformation can be eased (`display_set_transform`'s last argument), but a mod that wants an orbit computes the next position every tick.
- **An item display is held the one way** (the game's `fixed` context, as if in an item frame): the other display contexts (head, ground, gui, hand) are not in the
  ABI yet.
- **The title and the action bar are one each**, as in the game: two mods do not get two of them, the last one shown owns it, and only the owner can retime or clear
  it.
- **The entity tick has one budget for all of a mod's entities** (4 ms a tick, [events.md](events.md)): a mod with a thousand of them must move each one cheaply.
- **An entity's position is set in blocks, not in 1/4096**: the ABI carries an f32, so a mod that steps an entity a thousandth of a block a tick loses that precision
  (and the world's own interpolation between ticks is not in the ABI: it is drawn, not readable).
- **An emitter is a shape and a motion, not a script**: what each of its particles does is the physics of the game's own particles, and a mod cannot run code per
  particle.

## The world and the game

- **The world is read and written, not simulated by the mod**: blocks, light, biomes, the top of a column, a ray, the mobs that are summoned, the items that are
  dropped, the bangs - but no chunk, no structure, no block entity, no NBT, and no way to ask what entity is where (a mod's own entities are the ones it holds the ids
  of; the game's mobs it summoned are only known by the id `world_spawn_mob` answered).
- **No ticking of its own**: no block ticks, no scheduled work, no timers. A mod works from `kEventTick`/`kEventFrame` and counts frames itself. (A block that asks to
  tick every game tick is the one exception, and the client calls the mod for it - that half is the VM mods' (`block_behaviours.hpp`), not yet a wasm event.)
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
- **Only some events can be stopped** (the ones that ask first, [events.md](events.md)), only in the player's own worlds, and a drop can be suppressed but not
  replaced (cancel, set the block and spawn the item instead). A pet's or an arrow's blow on a mob asks; a mob's own fall or burning may too.
- **Some events are not fired yet**: `kEventItemUsed` is delivered when the player *starts using* the item in hand (a bow, food, a spyglass), not for every right click;
  and there is no event for a block being *used* (a chest opened, a lever flipped) and none for a mob the game owns being hurt or dying (only a mod's own entities have
  those).
- **No bulk registration from the start function**: a module with a start section is refused, so everything a mod wants at load time is registered from `kEventInit`.

## Things that are Falcon's, not this API's

- The terrain, mobs and structures are Falcon's own approximations in places (`docs/GAMEPLAY.md`); a mod sees the same world the player does, including its gaps.
- **Mods are not on the client's server list of "what the server allows": in multiplayer a mod is a client-side thing only, and a server cannot ask for or refuse one.
  A block a mod sets on a server is set locally and the server corrects it (`setblock` over the network is not something this API does); reading the world works.
