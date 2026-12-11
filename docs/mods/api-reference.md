# The host functions

Everything a mod can do. All of them are imported from the `falcon` module; a module that imports anything else is refused (see [sandbox.md](sandbox.md)). The list is
`hostFunctions()` in `src/mods/wasm/host_functions.cpp` - if it is not there, a mod cannot call it.

## Conventions

- **Every function returns `i32`**, except `player_number` and `config_get_number`, which return `f32`. A negative value is a status
  ([below](#status-codes)); the rest are values (handles, lengths, counts, flags).
- **A string from the mod** is a pointer and a length into the mod's own linear memory (`ptr`, `len`), not NUL-terminated. The pointer is checked against the module's
  memory before a byte is read; outside it is `-2` and nothing is read.
- **A string to the mod** is written into a buffer the mod passes (`ptr`, `cap`), and the number of bytes written is returned. If it does not fit, the answer is `-4` and
  nothing is written; ask again with a bigger buffer. A 512-byte buffer is enough for every string this API returns today.
- **The signature in brackets** is what the module must declare: `i(i)` is `i32 f(i32)`, `i(iiff)` is `i32 f(i32, i32, f32, f32)`, `f(i)` is `f32 f(i32)`. A module that
  declares one of these with a different type is refused when it is loaded ("function signature mismatch"), never called with the wrong stack.

## Status codes

| Value | Name | What happened |
|---|---|---|
| `0` | `FALCON_OK` | it worked |
| `-1` | `FALCON_E_PERMISSION` | the manifest did not ask for this group of functions |
| `-2` | `FALCON_E_RANGE` | a pointer or length outside the mod's memory, or a string over 1024 bytes |
| `-3` | `FALCON_E_INVALID` | a bad id, name or argument |
| `-4` | `FALCON_E_FULL` | a cap was hit (too many blocks, items, keys, or the buffer is too small) |
| `-5` | `FALCON_E_UNAVAILABLE` | no world is open, or this build has no WebAssembly runtime |
| `-6` | `FALCON_E_BUDGET` | the event's time budget is spent: the call was refused |
| `-7` | `FALCON_E_INTERNAL` | Falcon could not do it |

## The module itself - no permission

| Function | Signature | Returns |
|---|---|---|
| `api_version` | `i()` | the API version of this client (1). Read it in `kEventInit`, whose `a0` is the same number. |
| `has_permission` | `i(i)` | 1 if the manifest granted that permission bit, 0 if not. The bits are in `include/falcon/mods/wasm/api.hpp`: `registry` 1, `hud` 2, `keys` 4, `world` 8, `chat` 16, `events` 32, `storage` 64, `commands` 128, `sound` 256. |
| `log` | `i(iii)` | `level` (0 info, 1 warn, 2 error), `ptr`, `len`. Writes one line to the client's log, prefixed `[mod:<id>]`, with control characters replaced and the text cut at 512 bytes. Returns 0. |

## Registering items and blocks - permission `registry`

| Function | Signature | Returns |
|---|---|---|
| `register_block` | `i(iiffii)` | `id ptr`, `id len`, `hardness` (f32), `resistance` (f32), `light` (0..15), `flags` (bit 0 requires a tool, bit 1 no full cube). Returns a handle (0, 1, ...) or a status. |
| `register_item` | `i(iiiiii)` | `id ptr`, `id len`, `maxStack` (1..64), `maxDamage` (0..100000), `rarity` (0 common, 1 uncommon, 2 rare, 3 epic), `blockHandle` (a handle from `register_block`, or -1). Returns a handle or a status. |

The name a mod passes is **always put in the mod's own namespace**: `"ruby_block"` becomes `examplemod:ruby_block`, and so does `"minecraft:stone"` - a mod cannot take
another namespace's name, and two mods cannot collide. Registering the same name twice is `-3`. Caps: 64 blocks and 64 items per mod.

They land in the same tables the game's own blocks and items are in (the same ones the VM mods' content goes into), so a mod block is a real block: it can be placed,
broken, drops itself as an item and shows up in the creative search tab. Registering happens while the event runs (usually `kEventInit`); what a mod registered is applied
to the game's registries **when a world is opened** - see [hot-reload.md](hot-reload.md). Their models come from the mod's own resource pack: [registry.md](registry.md).

## The HUD - permission `hud`

The HUD is drawn from `kEventFrame`; what a mod adds is collected for that frame and then forgotten, so draw everything every frame (or call `hud_clear` and draw a part
of it).

| Function | Signature | What it draws |
|---|---|---|
| `hud_clear` | `i()` | removes everything this mod added this frame |
| `hud_text` | `i(iiiiiii)` | `align` (0 left, 1 centred on x, 2 right), `x`, `y`, ARGB colour, `shadow` (0/1), `ptr`, `len` |
| `hud_rect` | `i(iiiii)` | `x0`, `y0`, `x1`, `y1`, ARGB colour |
| `hud_gradient` | `i(iiiiii)` | `x0`, `y0`, `x1`, `y1`, ARGB colour at the top, ARGB colour at the bottom |
| `hud_sprite` | `i(iiiiii)` | `x`, `y`, width, height, `ptr`, `len`: a resource location such as `"minecraft:textures/gui/sprites/hud/heart/full.png"` or `"examplemod:textures/gui/icon.png"` |

Coordinates are GUI units (the same as every screen: 427x240 at GUI scale 2 on an 854x480 window). A picture that is not there is asked for once and then skipped.
[hud-and-keys.md](hud-and-keys.md) has the details and the pitfalls.

## The world and the player - permission `world`

| Function | Signature | What it does |
|---|---|---|
| `world_open` | `i()` | 1 while a world is open (always 0 in the menus) |
| `world_block` | `i(iiiii)` | `x`, `y`, `z`, `ptr`, `cap`: writes the block's id ("minecraft:stone") into the buffer, returns its length, or `-5` if there is no world |
| `world_set_block` | `i(iiiii)` | `x`, `y`, `z`, `ptr`, `len`: places that block (as if it had been set with a command: the neighbours react, sand falls). `-3` for a block id the game does not know |
| `world_spawn_item` | `i(iiifff)` | `ptr`, `len` (an item id), `count` (1..64), `x`, `y`, `z`: drops an item there |
| `world_time` | `i()` | the world's clock in ticks (the day is 24000) |
| `world_text` | `i(iii)` | `which` (0 `"minecraft:overworld"`, `"minecraft:the_nether"` or `"minecraft:the_end"`, 1 the world's name, 2 the player's name, 3 the player's uuid), `ptr`, `cap` |
| `player_number` | `f(i)` | `which`: 0 x, 1 y, 2 z, 3 the body's y (the feet), 4 yaw, 5 pitch, 6 health, 7 food |

All of them are `-5` when no world is open. There is no way to reach a chunk, an entity or a file: coordinates and ids in, numbers and strings out.

## Chat, commands and sounds

| Function | Signature | Permission | What it does |
|---|---|---|---|
| `chat_send` | `i(ii)` | `chat` | puts a line in the player's own chat (cut at 256 bytes). On a server the line is local: it is not sent to the server. |
| `command_register` | `i(iiii)` | `commands` | `name ptr`, `name len`, `usage ptr`, `usage len`: a client command, run as `/<modid>:<name> <args>`. Its event carries the arguments. Up to 32 per mod. |
| `sound_play` | `i(iiff)` | `sound` | `ptr`, `len` (a sound event from `sounds.json`, e.g. `"ui.button.click"`), volume (0..4), pitch (0.5..2). It is a UI sound: not placed in the world. |

## Settings - permission `storage`

A mod's settings live in `<game dir>/config/<modid>.json`, written by Falcon and never by the mod. Values are numbers, flags and short strings; there are no files,
no paths and no reading of anything else. A mod's on/off flag is in the same file.

| Function | Signature | What it does |
|---|---|---|
| `config_set_number` | `i(iif)` | `key ptr`, `key len`, value (f32) |
| `config_set_flag` | `i(iii)` | `key ptr`, `key len`, 0/1 |
| `config_set_text` | `i(iiii)` | `key ptr`, `key len`, `text ptr`, `text len` (at most 4096 bytes) |
| `config_get_number` | `f(ii)` | `key ptr`, `key len` -> the value, 0 when it is not set |
| `config_get_flag` | `i(ii)` | `key ptr`, `key len` -> 0/1 |
| `config_get_text` | `i(iiii)` | `key ptr`, `key len`, `ptr`, `cap` -> the length written |

Keys are at most 64 bytes. A setting is written to the file as soon as it is set.

## The event being delivered - no permission

While a mod's `falcon_on_event` runs, the details of that event can be read:

| Function | Signature | What it does |
|---|---|---|
| `event_number` | `i(i)` | 0 x, 1 y, 2 z, 3 amount (damage in hundredths of a heart, or a count), 4 age. 0 when the event has no such number. |
| `event_string` | `i(iii)` | 0 the text (a chat line, or a command's arguments), 1 who said it, 2 a block id, 3 an item id, 4 a detail (a dimension's or a screen's name); then `ptr`, `cap`. Returns the length written. |

[events.md](events.md) says which of them each event sets.
