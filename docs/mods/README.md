# Falcon mods (WebAssembly)

Falcon's own mod API: a mod is a **`.wasm` file** that Falcon loads, sandboxes and runs. A mod can add blocks and items **with everything they do** (what mines them, what
they drop, how they burn, what a random tick does to them, what a tool is fast on, what eating an item does) and **recipes of the four kinds the game has**, draw on the
HUD, bind keys, **read and write the world** (blocks, fills, bangs, light, biomes, a ray, the mobs it summons), **read and write the player** (health, food, experience, a
teleport, the inventory), **keep data with the world**, hear the game's events, keep its own settings and answer chat commands. It can also **throw the game's own
particles** and run emitters that keep putting them out, **summon displays and real entities of its own** (with a model of its own boxes) and move them every tick, and
put up **titles, an action bar line and boss bars** - enough to make a blackhole ([blackhole.md](blackhole.md)). It can be switched off and on again without restarting
the client.

This is a second, separate kind of mod, beside the JVM mods the launcher installs (`docs/JVM.md`): those are Fabric/Quilt/Forge jars, which Falcon only reads (and runs the
start-up code of, in a small Java VM). A **Falcon mod** is the kind that really runs, and the only kind Falcon can run safely.

## Why WebAssembly

A native `.dll` or `.so` plugin cannot be sandboxed inside the same process: once its code runs, it can do anything the client can - read the player's files, open sockets,
start programs. WebAssembly is designed to be the opposite: a module's memory is its own, it reaches nothing outside it, and every way out is a function the host links in.
Falcon links exactly one module of imports into a mod - `falcon`, the functions in [api-reference.md](api-reference.md) - and nothing else. No WASI, no libc, no system
interface of any kind. [sandbox.md](sandbox.md) is the exact list of what a mod cannot do and how each of those is enforced.

There is no native escape hatch, and none is planned as part of this work. If one is ever added it has to be an explicit, off-by-default and clearly-marked-unsafe option,
because nothing in the same process can be sandboxed.

## Where mods live

| Folder | What |
|---|---|
| `<game dir>/mods/*.wasm` | installed by the player, next to `resourcepacks/` and `saves/` |
| `%LOCALAPPDATA%\Falcon\mods\*.wasm` (Windows), `~/.local/share/Falcon/mods` (Linux) | Falcon's own folder, the one the launcher's Mods tab writes to; both folders are read, the game folder first |
| `<game dir>/config/<modid>.json` | a mod's settings and its on/off flag (written by Falcon, never by the mod) |

A mod that brings pictures or models puts them in `<game dir>/mods/<modid>/` as a resource pack (`pack.mcmeta` + `assets/`); that folder then shows up in Resource Packs, and
[registry.md](registry.md) says what goes where.

## Installing a mod

1. Drop the `.wasm` file in the mods folder (the Mods screen has **Open Mods Folder**).
2. Open **Mods** in the game (the title screen, or the pause menu). The **WASM Mods (Falcon Mods)** section lists it with its name, version and state: *Running*, *Switched
   off*, *Stopped* or *Refused*, and the reason when it is not running.
3. Nothing else: a mod in the folder is switched on. Its blocks and items appear in the creative tabs the next time a world is opened; its HUD, keys and events work at once.

## What is real, tonight

Everything in [api-reference.md](api-reference.md) is implemented and gated by permissions, and the events in [events.md](events.md) are delivered - the definitions
and the recipes, the world's writes and queries, the player, the world's data store, the real entities and their events, the emitters, the displays and the overlays
included. What the API cannot do yet (no mob of its own, no custom model outside a pack, no per-mod key binds at run time) is listed honestly in
[limitations.md](limitations.md).

## The documents

| File | What is in it |
|---|---|
| [getting-started.md](getting-started.md) | a hello-world mod from C and from Rust, and the manifest |
| [api-reference.md](api-reference.md) | every host function: signature, permission, return value |
| [events.md](events.md) | the one export the client calls, and every event with what it carries |
| [registry.md](registry.md) | blocks, items, their models, and where a mod's own pictures go |
| [hud-and-keys.md](hud-and-keys.md) | what can be drawn, where it lands, key binds, and the title, action bar and boss bars |
| [sandbox.md](sandbox.md) | exactly what a mod cannot do, the limits, and what happens when one breaks |
| [hot-reload.md](hot-reload.md) | enable, disable and reload, and what happens to what a mod already made |
| [blackhole.md](blackhole.md) | a worked example: particles, hundreds of displays and a boss bar in one C file |
| [limitations.md](limitations.md) | what the API cannot do yet |
