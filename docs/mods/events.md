# Events

The client calls one exported function of a mod:

```
falcon_on_event(i32 event, i32 a0, i32 a1) -> i32
```

`event` is one of the numbers below; `a0` and `a1` are the event's own numbers (0 when it has none); the return value is the mod's answer, which the client logs
nothing about - return `0`. The details of the event that carries strings or coordinates are read with `event_number()` and `event_string()`
([api-reference.md](api-reference.md)), so the signature stays the same for every event.

A module without that export still loads (it may register something from its start-up code another way later), but it is never called. A module whose export has a
different signature is refused when it is loaded.

| Event | Number | `a0` | `a1` | `event_number` | `event_string` | Permission |
|---|---|---|---|---|---|---|
| `kEventInit` | 0 | the API version (2) | 0 | - | - | none |
| `kEventTick` | 1 | 0 | 0 | - | - | none |
| `kEventFrame` | 2 | how far into the tick, in thousandths | 0 | - | - | none |
| `kEventWorldLoad` | 3 | 0 | 0 | - | - | `events` |
| `kEventWorldSave` | 4 | 0 | 0 | - | - | `events` |
| `kEventChatReceived` | 5 | 0 | 0 | - | 0 the line, 1 who said it (empty over a server) | `chat` |
| `kEventChatSent` | 6 | 0 | 0 | - | 0 the line | `chat` |
| `kEventBlockBroken` | 7 | 0 | 0 | 0 x, 1 y, 2 z | 2 the block's id | `events` |
| `kEventBlockPlaced` | 8 | 0 | 0 | 0 x, 1 y, 2 z | 2 the block's id | `events` |
| `kEventItemUsed` | 9 | 0 | 0 | - | 3 the item's id | `events` |
| `kEventPlayerHurt` | 10 | 0 | 0 | 3 the damage, in hundredths of a heart | - | `events` |
| `kEventDimensionChange` | 11 | 0 | 0 | - | 4 `"minecraft:overworld"`, `"minecraft:the_nether"` or `"minecraft:the_end"` | `events` |
| `kEventScreenOpened` | 12 | 0 | 0 | - | 4 the screen's class name, as the game names it | `events` |
| `kEventKeyPressed` | 13 | the key bind's index | 1 | - | - | `keys` |
| `kEventKeyReleased` | 14 | the key bind's index | 0 | - | - | `keys` |
| `kEventKeyHeld` | 15 | the key bind's index | 0 | - | - | `keys` |
| `kEventCommand` | 16 | the command's index | 0 | - | 0 the arguments, as typed | `commands` |
| `kEventModEntityTick` | 17 | the display's id | the tag the mod gave it when it summoned it | - | - | `displays` |
| `kEventEntityTick` | 18 | the entity's id | the tag the mod gave it when it spawned it | - | 5 what the mod calls it | `entities` |
| `kEventEntityHurt` | 19 | the entity's id | its tag | 3 the damage (hundredths), 6 what hurt it | 5 what the mod calls it | `entities` |
| `kEventEntityAttacked` | 20 | the entity's id | its tag | 3 what the player's blow would do (hundredths) | 5 what the mod calls it | `entities` |
| `kEventEntityDeath` | 21 | the entity's id | its tag | 6 what killed it | 5 what the mod calls it | `entities` |
| `kEventExplosion` | 22 | 0 | 0 | 0 x, 1 y, 2 z, 5 the power (hundredths), 3 the blocks it destroyed | - | `events` |

## What each one means

**`kEventInit`** - once, when the mod is loaded: at the client's start-up, or when it is switched on or reloaded in the Mods screen. Register blocks, items, key binds and
commands here, read the settings, set up whatever the mod keeps between events. `a0` is the API version; check it and do nothing if it is not what the mod was written
for. It has a bigger budget than the other events (50 ms).

**`kEventTick`** - 20 times a second while a world is open. `kEventFrame` - once a frame, also while a world is open: **draw the HUD from here** (a HUD element added
during another event is drawn at the next frame at the latest, but it is cleared at the start of every frame, so what is drawn from the tick flickers). `a0` is how far
into the current tick the frame is, in thousandths: a mod that moves something across the screen smoothly uses it instead of the tick.

**`kEventWorldLoad`** - a world has just come into view (the game noticed one is open). `kEventWorldSave` - the game is about to write its save file. Both are delivered
once per world (a load) or per save.

**`kEventChatReceived`** - a line arrived from a server. The sender is not in the packet Falcon reads today, so field 1 is empty. **`kEventChatSent`** - the player is
sending a line of chat (not a command).

**`kEventBlockBroken`** - a block was broken, with its place and its id (`"minecraft:stone"`). **`kEventBlockPlaced`** - a block appeared where there was one before
(a mod's own `world_set_block` does not send this event back to the mod that made it: the game ignores blocks being set while a mod is running). **`kEventItemUsed`** -
the player started using the item in hand (a bow drawn, food being eaten, a spyglass).

**`kEventPlayerHurt`** - the player was hurt by a mob. Field 3 is the damage in hundredths of a heart (200 would be two hearts), because the ABI has no 64-bit numbers.

**`kEventDimensionChange`**, **`kEventScreenOpened`** - the player went through a portal (or was put in another dimension), or a screen opened. The screen's name is the
client class name, exactly as the client logs it (`TitleScreen`, `InventoryScreen`, ...).

**`kEventKeyPressed` / `Released` / `Held`** - one of the mod's own key binds (`register_key`, [hud-and-keys.md](hud-and-keys.md)). `a0` is the index the
registration returned, so a mod with one key does not have to look at it. `Held` is delivered once a tick while the key stays down.

**`kEventCommand`** - one of the mod's commands was run (`/<modid>:<name> <args>`); the arguments are the event's text, as typed (possibly empty).

**`kEventModEntityTick`** - one game tick of one of the mod's own entities, the `DisplayKind::Mod` displays it summoned with `display_spawn_mod`
([api-reference.md](api-reference.md)). `a0` is that display's id and `a1` the tag the mod gave it when it summoned it, so one event handler serves thousands of
entities: the mod moves each one from here (`display_move`, `display_set_transform`) and removes it when it is done (`display_remove`). The event is delivered
after the display list has been ticked, so the mod may also summon or remove displays from it. It is an **event, not a callback**: the display carries no
function of the mod's, and the same host-side dispatch delivers it as everything else here.

## The second half (version 2)

**`kEventEntityTick`** - one game tick of one of the mod's **real** entities (the ones `entity_spawn` made, not a display): `a0` is its id, `a1` the tag the mod gave it,
and the event runs **before the physics**, so where the mod puts the entity (`entity_move`, `entity_set_number`, a velocity) is where that tick's fall and drag work
from. It goes to the one mod that spawned the entity and to nobody else.

**`kEventEntityHurt`** - an entity of the mod's was hurt (a fall, lava, the void, another mod's blow, the player's): field 3 is the damage in hundredths of a heart and
field 6 what did it. A mod that wants less of it to land calls `entity_incoming_damage(amount)` from the event, in the world's own health points, and that is what
lands; a handler that never calls it leaves the blow as it was. **`kEventEntityAttacked`** is the same for the player's own blow, before it lands.
**`kEventEntityDeath`** - it died, and field 6 says what did it (1 the player, 2 a fall, 3 lava, 4 the void). The three are **events, not callbacks**: the entity holds
no function of the mod's.

**`kEventExplosion`** - something went off: TNT, a creeper, a bed in the Nether, or a mod's own `world_explode`. The power is the game's own number in hundredths (a
TNT is 400), and field 3 is how many blocks the bang destroyed. It is delivered by the client when the physics has finished the bang, once per bang.

## Events that ask first (API version 3)

These are delivered **before** the game does the thing, and the handler may answer with a host call. Every mod that listens hears it in load order and sees what the
earlier ones left (`event_is_cancelled`; `event_cancel(0)` takes a cancel back). They need the `events` permission (`chat` for the chat one) and are not asked in a
server's world, where the server decides (chat excepted).

| Event | Number | What it carries | What may be done |
|---|---|---|---|
| `kEventBlockBreaking` | 23 | x, y, z; block | cancel; `event_set_drops(0)` |
| `kEventBlockPlacing` | 24 | x, y, z; block | cancel |
| `kEventUseBlock` | 25 | x, y, z; block; the item in hand | cancel |
| `kEventUseItem` | 26 | the item | cancel: **how a mod's item gets its own right click** |
| `kEventUseEntity` | 27 | `a0` the mob's id; its type; the item | cancel |
| `kEventAttackEntity` | 28 | `a0` id; type; damage | cancel, `event_set_amount` |
| `kEventPlayerHurting` | 29 | damage before armour; the cause (string 4) | cancel, `event_set_amount` |
| `kEventMobHurting` | 30 | `a0` id; type; damage | cancel, `event_set_amount` |
| `kEventChatSending` | 31 | the line | cancel, `event_set_text` |
| `kEventMobDeath` | 32 | `a0` id; type; x, y, z | nothing: it has happened |

Damage in field 3 is in hundredths; `event_set_amount` takes health points (2.0 is a heart). The answers are `event_cancel(i32) -> i32`,
`event_is_cancelled() -> i32`, `event_set_amount(f32) -> i32`, `event_set_drops(i32) -> i32` and `event_set_text(ptr, len) -> i32`; outside these events they answer
`-5` (unavailable). Right click asks once a press, and a cancelled press does nothing until the button is let go.

## Mobs and projectiles of a mod's own

A real entity (`entity_spawn`, with its model) can act by itself. `entity_set_number` takes, from API version 3:

| Number | | |
|---|---|---|
| 18 `kEntityAiGoal` | 0 nothing, 1 goes after the player, 2 flees, 3 wanders | it steps up blocks; it does not path round walls |
| 19 `kEntityAiSpeed` | blocks a tick | |
| 20 `kEntityAttackDamage` | to the player within reach, once a second | |
| 21 `kEntityProjectileDamage` | 0 or more: it is a projectile | give it a velocity; it strikes a block, a mob or the player once and is removed |

`kEventEntityImpact` (38): `a0` the projectile's id, fields 0..2 where, string 4 what it struck (`block`, `player` or a mob's type). These numbers are not saved with
the world: set them again.

## A screen of the mod's own

With the `screens` permission: `screen_open(title ptr, len)`, then `screen_button(id, x, y, width, height, label ptr, len)` and `screen_slot(slot, x, y)` (one of the
player's inventory slots, which the player can then pick from and put into; it needs `player` too), in GUI units (`hud_size`). `screen_close()` takes it away, and
Escape always does. One mod's screen is up at a time (`-5` while it is another's).

| Event | Number | |
|---|---|---|
| `kEventScreenButton` | 34 | `a0` the button's id |
| `kEventScreenClick` | 35 | a click elsewhere: `a0` the mouse button, fields 0/1 where |
| `kEventScreenDraw` | 36 | each frame: fields 0/1 the mouse; draw with the `hud_` calls |
| `kEventScreenClosed` | 37 | it went away |

A screen says "Mod: <id>" in its corner. There is no text box: a mod cannot ask the player to type something into it.

## Talking to another mod

`mod_call(id ptr, id len, message ptr, message len, reply ptr, reply cap)` delivers `kEventModMessage` (33) to the mod with that id, at once: string 0 is the
message, string 4 the caller's id. Its handler answers with `event_set_text`, and `mod_call` returns the reply's length (0: no answer). Both mods need the `mods`
permission; `-3` means there is no such mod, `-5` that it cannot be called (not running, not permitted, or already in the chain). A message and a reply are
at most 1024 bytes. What an API looks like inside the text is up to the mod that offers it: **treat a message as untrusted**, whoever sent it.

## The order of events

At start-up: `kEventInit` (for every mod, in the order the mods were loaded, dependencies first) - then `kEventScreenOpened` for the first screen. With a world open,
each tick: `kEventTick` (and `kEventKeyHeld` for the keys held down), then `kEventFrame`; the mod entities the displays ticked that game tick get
`kEventModEntityTick` once each, right after `kEventTick`. A mod's events are never delivered while that mod is already inside one of its own events (a host call
that comes back to the world does not re-enter it), and a mod that traps is not called again until it is reloaded.

## The budget

Each event has a time budget - 50 ms for `kEventInit` and `kEventWorldLoad`, 2 ms for every other one. It is checked at **every host call**: once it is spent, every
function the mod calls answers `FALCON_E_BUDGET`, so a mod that tries to work through the API cannot hold the frame. [sandbox.md](sandbox.md) says plainly what happens
if a mod spins without calling anything at all.

`kEventModEntityTick` is the exception to "one budget each": **all of a mod's entity ticks in one game tick share 4 ms** (`SandboxLimits::entityTickBudgetMillis`),
and once it is spent the rest of that tick's entity ticks are not delivered at all. A thousand entities therefore cost a thousand events but the same 4 ms, not
two seconds; a mod that needs to do more per entity does less per tick (an entity that only moves when its own clock says so). `kEventEntityTick` shares one budget of
its own, the same 4 ms, so a mod with displays and real entities hears of both within two such budgets.
