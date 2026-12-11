# Turning a mod on, off, and reloading it

Falcon's own mods are made to be swapped while the client is running. The Mods screen has, for the selected mod, **Disable**/**Enable** and **Reload**; the same
happens through `ModHost::setEnabled` / `reloadMod` (`include/falcon/mods/wasm/mod_host.hpp`).

## What takes effect at once

- The mod is **unloaded**: its interpreter runtime is freed, its module's memory is dropped.
- Everything it registered is released: its key binds (they stop being dispatched), its commands, and what it adds to the game's tables - the blocks and items it
  registered are no longer in `ModHost::blocks()` / `items()`, so they are not in the game's registries of the next world.
- What it put **in the world** goes with it: the displays and real entities it summoned are taken out of the list, its emitters stop, its boss bars come off the screen,
  and its title and action bar line are cleared if they were the ones showing. What it kept in the world's own data store stays: it is the world's, and the mod finds it
  again when it is loaded.
- Its HUD is emptied and it stops hearing events.
- Its settings are saved (`config/<modid>.json`) and are there when it is loaded again.
- The player's flag is written to that same file, so it stays off across restarts.

## What waits for the next world

The game's block and item registries are **built once, when a world is opened**, and they are immutable after that (a data pack cannot change them either). So a mod that
registers a block or an item shows it in the **next** world the player opens, not in the one being played. That is the same rule the JVM mods' content follows
(`game/mod_content_apply.cpp`), and the same one the game applies to data packs.

Its **HUD, keys, commands and events** work in the world being played: they are per frame, not per registry.

## What takes effect at the next start

**Key binds.** The key table is made once, before the options file is read, so that a player's own bindings load over the mods' defaults. A mod switched on during a run
therefore has no key in the list until the client is started again: register its keys in `kEventInit` and, if it was installed before the start, they are there. (Its
other events still work; only the bind is missing.)

## Reload

**Reload** unloads the file and loads it again from disk: for a new build of a mod during development. It runs `kEventInit` again, so everything the mod registered at
start-up is registered again, and its settings are read from its config file.

## A mod that broke

A trap unloads the mod by itself (see [sandbox.md](sandbox.md)): it is **Stopped**, with the reason, and the rest of the client carries on. **Reload** brings it back
(after the bug is fixed); **Disable** keeps it from being loaded at the next start.

## Several mods

Up to 32 at once, all independent: one trapping, being switched off or being reloaded never touches another. They are loaded in dependency order when their manifests
declare `depends`, so a library mod is loaded before the mods that use it. Two files with the same id: the first in the folder wins, and the other is refused with
`another mod already calls itself '<id>'`.

## In the game's own world

A block a mod placed stays in the world when the mod is switched off. It is saved as the id it was (`examplemod:ruby_block`), and when the mod is off that id names no
block: the world shows it as missing, exactly as removing a resource pack leaves a block without a model. Switching the mod on again brings it back.
