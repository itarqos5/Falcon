# The sandbox: what a mod cannot do, and what happens when one breaks

A Falcon mod runs in an interpreter Falcon embeds (**wasm3**, MIT). WebAssembly is a sandbox by construction, and Falcon closes every door it can:

1. **It can only call what Falcon links into it.** A module declares the functions it imports, by module and name. Falcon links exactly one module - `falcon` - and
   exactly the functions in [api-reference.md](api-reference.md). Every import is checked **against the file's bytes, before the module is loaded**: an import of
   `wasi_snapshot_preview1`, `env`, a libc name or another module of the mod's own is a refusal with a log line, not a link error at run time. WASI is not compiled into
   this build (`BUILD_WASI=none`), so even a module that got past the check would find nothing to link against.
2. **It has no filesystem, no network, no processes and no OS calls**, because there is no function for any of them. There is no `open`, no `socket`, no `system`, no
   `clock_gettime`; the mod cannot name a path; its settings are read and written by the host through a fixed key/value API, into one file per mod.
3. **Its memory is its own.** A pointer it passes is checked against its own linear memory before Falcon reads or writes a byte of it (`FALCON_E_RANGE` otherwise), and
   **the memory is capped**: a module may declare at most 256 pages (16 MiB) and **must declare a maximum** - one that lets its memory grow without a limit is refused,
   because the sandbox has to know what it can take.
4. **It never touches a Falcon object.** Host functions take integers, floats and (pointer, length) pairs into the mod's memory. There is no way to hand a mod a
   `std::string`, a `GameSession` or a pointer into the client's heap: what the mod asks for is copied.
5. **Everything is on the game thread.** A mod's events run inside the frame or the tick that delivered them: no mod code runs on a worker thread, and no host function
   races the renderer.
6. **Its file is checked first.** A file over 4 MiB, one that defines more than 4096 functions, one with a **start function** (it would run at load, before any check),
   or one that does not parse as WebAssembly 1.0 is refused, with the reason in the Mods screen and in the log.
7. **Its manifest is a permission list, and it is enforced per function.** The bits are `registry`, `hud`, `keys`, `world`, `chat`, `events`, `storage`, `commands`,
   `sound`, `particles`, `displays`, `overlays`, `player`, `entities`. A mod that did not ask for `world` gets `FALCON_E_PERMISSION` from `world_block`,
   `world_set_block`, `world_spawn_item`, `player_number` and the rest, whatever it does; a mod that did not ask for `events` is not called for the game's events at
   all. The permissions are shown in the Mods screen, from the manifest, before the mod has run.

## What each group allows, and what it still refuses

| Permission | What it allows | What it still cannot do |
|---|---|---|
| `registry` | `register_block`, `register_item` and the whole definitions (`block_define`, `item_define`, the calls that fill them in) and the four recipe kinds | name anything outside its own namespace, hold more than 64 blocks, 64 items or 256 recipes, or change a registration after it is made |
| `world` | `world_block`, `world_block_state`, `world_set_block`, `world_fill`, `world_break_block`, `world_explode`, `world_spawn_mob`, `world_spawn_item`, `world_time`, `world_text`, `world_light`, `world_biome`, `world_chunk_loaded`, `world_top`, `world_raycast`, `world_dimension_loaded` | write a chunk that is not loaded or a cell outside the build height, fill more than 32768 blocks, explode with more power than four TNT, write more than 32768 blocks in one game tick, or reach a file, a chunk or a network |
| `player` | `player_number` (from the body's numbers on), `player_set_number`, `player_add_experience`, `player_teleport`, `player_set_velocity`, and the inventory (`player_slot`, `player_count`, `player_give`, `player_take`, `player_set_slot`) | write the player of a server's world, hurt a creative or spectator one, heal a dead one, or make more than 32 writes in one game tick |
| `storage` | the settings (`config_*`, kept in a file between runs) and the world's own store (`data_set/get/remove/keys/count`) | read a file, name a path, keep more than 64 keys or a value over 4096 bytes, or change another mod's keys (they are keyed by its id) |
| `mods` | `mod_call`, and being called (`kEventModMessage`) | reach a mod that did not ask for `mods` itself, or anything but the text it is handed |
| `screens` | `screen_open`, `screen_button`, `screen_slot`, `screen_close`, and their events | hide whose screen it is, keep it from closing on Escape, or take typed text |
| `entities` | `entity_spawn`, the setters, `entity_hurt`, `entity_remove`, `entity_clear`, `entity_incoming_damage`, and their events | touch an entity it did not spawn, hold more than 256, spawn more than 16 in one game tick, or store a callback in the entity |
| `particles` | `particles_spawn` (one burst) and the emitters (`emitter_add/update/move/remove/clear`) | bring a particle picture of its own, spawn more than 512 particles in one call or 2048 in one tick, keep more than 64 emitters, or place any at all while no world is open |
| `displays` | `display_spawn_block/item/text/mod`, the setters (`display_set_*`, `display_move`, `display_remove`, `display_clear`) and the `kEventModEntityTick` event | touch a display it did not summon (an id belongs to the mod that made it), hold more than 2048 of them, or keep them across a world close |
| `overlays` | `title_show/times/clear`, `action_bar_set/clear` and the boss bars (`bossbar_*`) | clear or retime another mod's title or action bar, touch another mod's bar (ids are namespaced `<modid>:...`), or hold more than 16 bars |

`world` and `storage` are the two groups that grew in API version 2 rather than being new: the world's writes and queries beyond a block read and a block write are
still the `world` trust, and the data a mod keeps in the world is still `storage`. `player` and `entities` are new, because writing the player's health and summoning
a thing the world ticks are heavier than looking at a block.

The caps are not the client's only line of defence, which is why they can be generous: a refused burst, write, entity or recipe is a status in the module's own hand,
and what does get through is bounded by the engine's own pool (16384 particles), by the game's own `max_block_modifications`, and by the fact that a display costs one
draw call.

## What is not possible, and why

A native plugin (`.dll` / `.so`) **cannot** be sandboxed in the same process: once its code is loaded, it has the client's own privileges and can do anything a program
can. That is why it is not how Falcon loads mods, and it is the reason this API exists at all. If a native escape hatch is ever added it has to be an explicit,
off-by-default and clearly-marked-unsafe option - and it is not part of this work.

## The budget

Each event has a time budget: **50 ms** for `kEventInit` and `kEventWorldLoad`, **2 ms** for every other event. It is enforced at every host call: once the budget is
spent, each function answers `FALCON_E_BUDGET` and does nothing. A mod that works in a loop through the API therefore cannot hold the frame.

**Be clear about what this is not.** wasm3 has no way to interrupt a module that is executing, so a mod that spins inside pure computation - a `loop` with no host call -
cannot be pre-empted. What Falcon does about it:

- the budget is checked at **every host call**, which is where any real work would go: once it is spent, each function answers `FALCON_E_BUDGET` and does nothing, so a
  mod that works in a loop through the API cannot hold the frame;
- the time each mod spends in an event is measured (an average per tick), shown in the Mods screen, and logged at start-up - a slow mod can be seen rather than guessed
  at;
- mod code runs on the game's own thread, inside the tick or frame that delivered the event, so a mod that freezes the client is exactly as visible as a freeze from any
  other cause, and the log names it.

What is **not** claimed: there is no instruction counter and no watchdog that can stop a module in the middle of a loop. A mod that never returns and never calls a host
function will freeze the client, exactly as a Java mod that hangs the tick does. If that matters more than the interpreter's speed, the honest next step is a runtime with
fuel metering (WAMR); it is not in this build.

## Limits, in one place

| Limit | Value | Where |
|---|---|---|
| a mod file's size | 4 MiB | `SandboxLimits::maxFileBytes` |
| linear memory | 16 MiB, and the module must declare a maximum | `maxMemoryPages` |
| functions a module may define | 4096 | `maxFunctions` |
| mods loaded at once | 32 | `maxModules` |
| one event's time | 50 ms (init, world load), 2 ms (the rest) | `initBudgetMillis`, `eventBudgetMillis` |
| HUD commands per frame per mod | 256 | `maxHudCommands` |
| blocks / items / keys per mod | 64 / 64 / 32 | `maxBlocks`, `maxItems`, `maxKeys` |
| particles per call / per tick per mod | 512 / 2048 | `maxParticlesPerCall`, `maxParticlesPerTick` |
| displays and mod entities per mod | 2048 | `maxDisplays` |
| real mod entities per mod | 256 | `maxEntities` |
| entity spawns in one game tick | 16 | `maxEntitySpawnsPerTick` |
| emitters per mod / their particles a tick | 64 / 2048 | `maxEmitters`, `maxEmitterRatePerTick` |
| recipes per mod | 256 | `maxRecipes` |
| drops per block / tool rules and effects per item | 16 / 8 and 8 | `maxDropsPerBlock`, `maxToolRulesPerItem`, `maxConsumeEffectsPerItem` |
| block writes in one game tick | 32768 | `maxWorldWritesPerTick` |
| player writes in one game tick | 32 | `maxPlayerWritesPerTick` |
| keys a mod keeps in a world / writes in one tick | 64 / 64 | `maxDataKeys`, `maxDataWritesPerTick` |
| one value it keeps in a world | 4096 bytes | `maxDataValueBytes` |
| boss bars per mod | 16 | `maxBossBars` |
| all of a mod's entity ticks in one game tick | 4 ms, together | `entityTickBudgetMillis` |
| one setting's text | 4096 bytes | `maxConfigValueBytes` |
| a string a host function accepts | 1024 bytes | `kMaxHostString` |

They are in `include/falcon/mods/wasm/api.hpp` (`SandboxLimits`), so a mod's documentation can cite them and the Mods screen shows the memory one.

## When a mod breaks

A trap - a panic, a division by zero, an out-of-bounds access, `unreachable`, a stack overflow, an unresolved import - is caught by the interpreter, never by the
client:

1. The mod is marked **Stopped** (the Mods screen says so, with the message, e.g. `[trap] integer divide by zero`), and a line goes to the client's log:
   `[mod:examplemod] stopped: [trap] integer divide by zero`.
2. Its registrations are released: what it added to the HUD, its keys, its commands and its blocks and items (for the next world) are gone.
3. It is not called again - not on the next tick, not on the next event - until the player presses **Reload** in the Mods screen.
4. **The client keeps running.** A trap is a `const char*` result from `m3_CallV`, which the host turns into a `ModState::Trapped`; no C++ exception crosses the
   module boundary, and no host function can throw (a bad pointer is a status, an allocation failure is a status).

A mod that is *refused* (before it ever runs) is a different state with its own reason: no manifest, an import the sandbox will not link, a newer `api_version`, a
memory limit over the cap, a start function, a file that is not a module, or two mods with the same id.
