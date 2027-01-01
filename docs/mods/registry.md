# Blocks, items, models and textures

`register_block` and `register_item` ([api-reference.md](api-reference.md)) add a block and an item to the game's own tables. They are the same tables the game's blocks
are in and the same ones the JVM mods' content lands in, so a mod block is a real block: it can be placed, broken, collides, is lit, drops itself, and is in the
creative search tab.


## A data pack inside a mod

Files under `<mods>/<modid>/data/` (beside the mod's `assets/`) are a data pack that is on whenever the mod is running: world generation, loot tables, recipes,
tags, advancements and structures, laid out as in any data pack. The player's own data packs are laid over it. It takes effect the next time a world is opened,
in the player's own worlds only, and changes what a data pack can change in Falcon (not the block and item registries: those are the mod's own calls).

## Names

A mod's registrations are always in its own namespace, whatever it passes:

| The mod asks for | It gets |
|---|---|
| `"ruby_block"` | `examplemod:ruby_block` |
| `"ruby"` | `examplemod:ruby` |
| `"minecraft:stone"` | `examplemod:stone` (a mod cannot take another namespace's name) |

Two mods cannot collide, and a mod cannot shadow the game. Registering the same name twice from one mod is `FALCON_E_INVALID`. Caps: 64 blocks and 64 items per mod.

## A block

```
register_block(id ptr, id len, hardness (f32), resistance (f32), light (0..15), flags) -> handle
```

- `hardness`: how long it takes to break (`BlockBehaviour.Properties.destroyTime`). 0 or less with the `instant` flag is instant.
- `resistance`: explosion resistance.
- `light`: the light it gives off, 0..15.
- `flags`: bit 0 = it needs the right tool to drop anything; bit 1 = it is not a full cube (no face culling between its neighbours, no skylight shielding).
- Its sound set is `stone`.

The block gets one state (a full cube, or a smaller model of your own) and its own id. What it looks like is a **model**, which a mod brings as a resource pack (below).

## An item

```
register_item(id ptr, id len, maxStack, maxDamage, rarity, blockHandle) -> handle
```

- `maxStack` 1..64, `maxDamage` 0..100000 (a tool: 0 is none), `rarity` 0 common, 1 uncommon, 2 rare, 3 epic.
- `blockHandle`: the handle `register_block` returned, for an item that places a block (a block item), or -1.

An item's model is `assets/<modid>/items/<name>.json`, as the game's own items are (`ItemRegistry` reads `itemModel`). The translation key is
`item.<modid>.<name>`, or `block.<modid>.<name>` for a block item: without a language line the raw key is what the tooltip shows, so ship one (below).

## The mod's own assets: a resource pack in the mod's folder

Falcon reads `<game dir>/mods/<modid>/` as a resource pack. Put a `pack.mcmeta` and an `assets/` folder in it, and it appears in **Options > Resource Packs** as
`<modid>`; turn it on once. It is an ordinary pack, so what goes in it is what the game expects:

```
<game dir>/mods/
├── examplemod.wasm
└── examplemod/
    ├── pack.mcmeta
    └── assets/
        ├── examplemod/
        │   ├── blockstates/ruby_block.json      {"variants":{"":{"model":"examplemod:block/ruby_block"}}}
        │   ├── models/block/ruby_block.json     {"parent":"block/cube_all","textures":{"all":"examplemod:block/ruby_block"}}
        │   ├── models/item/ruby_block.json      {"parent":"examplemod:block/ruby_block"}
        │   ├── models/item/ruby.json            {"parent":"item/generated","textures":{"layer0":"examplemod:item/ruby"}}
        │   ├── textures/block/ruby_block.png
        │   ├── textures/item/ruby.png
        │   └── lang/en_us.json                  {"block.examplemod.ruby_block":"Ruby Block","item.examplemod.ruby":"Ruby"}
        └── (the game's own assets are under assets/minecraft/)
```

`pack.mcmeta` is `{"pack":{"pack_format":46,"description":"Example Mod"}}` (any format number: an unknown one only makes the pack show a warning). **Nothing of the
mod's code is involved**: a resource pack is data, and it cannot run anything, which is why the models are honest JSON and pictures rather than the mod drawing its own.

Without the pack the block still exists and can be placed; it is drawn with the missing-texture cube, and its item with the "no model" sprite.

## A tint

An item model can name a tint index the way the game's do (`"tintindex"` on an element face), and it resolves against the game's own tints. A mod cannot yet supply a
tint of its own per item: [limitations.md](limitations.md).

## Where the items are listed

A mod's items go into the **Search** tab under their translated name and their id, and into one category tab: **Ingredients** unless `item_set_text` 5 names another.
That may be one of the game's (`minecraft:combat`) or one of the mod's own (`examplemod:gems`), made from the first item put in it, named by the translation
`itemGroup.examplemod.gems`. The mods' tabs are on further pages, turned with the arrows above the window.

## What a block a mod made can do

It can be broken (and drops itself, or what its drop table says), placed, pushed, lit, and it collides like a full cube (or, with the "not a full cube" flag, like a small
model whose shape is a cube - the collision shape is not customisable yet).

Since API version 2 a block also says **what it does with itself**, in the record `block_define` takes (the whole list of fields is in
[api-reference.md](api-reference.md) and laid out in `api.hpp`): what tool mines it fast and which tier of that tool gets drops from it (which become the game's own
`mineable/*` and `needs_*_tool` tags, so a diamond pickaxe is fast on it and a wooden one gets nothing), its own drop table, whether it burns and how easily, whether a
block placed on it takes its place, whether a torch may stand on it, whether power runs through it, what a random tick does to it (grow like a cane, spread into
another block, become a tree, lose its leaves), whether it ticks every game tick, and how many slots it holds as a container (with the language key of its window's
title).

What a mod's block still cannot do: have more than one state (a stairs block of four orientations is the game's, not a mod's), grow through the game's own bonemeal
machinery with an age property, or take part in a tag it did not declare.

## Recipes

A mod adds recipes of the four kinds the game has (`recipe_shaped`, `recipe_shapeless`, `recipe_cooking`, `recipe_brewing`), see
[api-reference.md](api-reference.md). They land in the game's own recipe table (`RecipeManager::extended`), so they are crafted by the crafting table and cooked by
the furnace that reads it - a furnace is a container, not a table of its own, so nothing has to be told: the table is where every furnace looks. A recipe naming an
item or a tag this game does not have is dropped where the table is built, and the client logs how many were.

The recipe's id is the mod's namespace and the result (`examplemod:ruby_block#0`), so two recipes for the same result are still two recipes.

## A mod's block or item in a display

The displays ([api-reference.md](api-reference.md), `displays`) show a block state or an item - **including one the mod registered**:

```c
display_spawn_block("examplemod:ruby_block", 21, x, y, z);  /* the block's own model, from the mod's resource pack */
display_spawn_item("examplemod:ruby", 15, x, y, z);         /* the item's model, from the pack */
display_set_model(id, 2 /* a block */, "examplemod:ruby_block", 21, 2.0f /* scale */, 45.0f /* yaw */);
```

A block display draws the block's own model and a mod entity with a block model draws it too, so a block with a model in the mod's pack shows that model. Without
the pack it is the missing-texture cube, exactly as in the world. **Particles are the game's own**: a mod brings no particle pictures, so a burst is one of the
game's names (`flame`, `smoke`, ...), from the game's assets.
