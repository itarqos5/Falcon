# Getting started: a Falcon mod in a few minutes

A Falcon mod is a WebAssembly module with one exported function and one custom section:

- it exports `falcon_on_event(i32 event, i32 a0, i32 a1) -> i32` - the client calls it for every event ([events.md](events.md));
- it carries a **manifest**: a JSON document in a custom section named `falcon.mod`, which the client reads from the file's bytes before it runs anything.

Everything else is optional: imports from the `falcon` module ([api-reference.md](api-reference.md)), its own linear memory for strings, and its own assets folder.

## The manifest

```json
{
  "id": "examplemod",
  "name": "Example Mod",
  "version": "1.0.0",
  "author": "you",
  "description": "Draws a line on the HUD.",
  "api_version": 1,
  "permissions": ["hud"],
  "depends": []
}
```

| Field | Required | What it is |
|---|---|---|
| `id` | yes | the namespace of everything the mod registers: lower case letters, digits, `_`, `-`, `.`, at most 64. It is also the name of its settings file (`config/<id>.json`). |
| `api_version` | yes | the version of this API the mod was written for: **1** or **2**. This client speaks **2**, and a mod written for 1 keeps working; a mod asking for more is refused with a log line rather than half-run. |
| `permissions` | no | what the mod wants to be allowed to do: `registry`, `hud`, `keys`, `world`, `chat`, `events`, `storage`, `commands`, `sound`, `particles`, `displays`, `overlays`, `player`, `entities` ([sandbox.md](sandbox.md)). A permission it did not ask for is refused at the host function, whatever it calls. |
| `name`, `version`, `author`, `description` | no | shown in the Mods screen. |
| `depends` | no | ids of other mods to load first. A missing one is a log line, not a failure. |

## An icon

The Mods screen shows a mod's icon beside its name. Give it one by putting a PNG in a custom section named `falcon.icon`, so that the `.wasm` file carries it:

```sh
llvm-objcopy --add-section=falcon.icon=icon.png mod.wasm   # (wasm-tools or any tool that adds a custom section does as well)
```

A mod that already brings a resource pack can leave that out: `<modid>/pack.png` beside the `.wasm` file is used instead. Either way the PNG is at most
512 x 512 and 256 KiB (64 x 64 is plenty); anything else is ignored and the mod gets the plain icon.

A module with no manifest, a manifest that is not JSON, or one without a legal `id` is listed in the Mods screen as *Refused* with the reason, and never runs.

## From C

Two files and one command (`zig cc`, `clang --target=wasm32`, or `emcc` all work; a bare `wasm32-unknown-unknown` target with no libc is exactly right):

```c
/* mod.c - the manifest, then the one function the client calls. */
#define WASM_EXPORT(name) __attribute__((visibility("default"), used)) name

/* The compiler puts this in a custom section of the .wasm file; the client reads it without running anything. */
__attribute__((section("falcon.mod"), used))
static const char kManifest[] =
    "{\"id\":\"examplemod\",\"name\":\"Example Mod\",\"version\":\"1.0.0\",\"author\":\"you\","
    "\"description\":\"Draws a line on the HUD.\",\"api_version\":1,\"permissions\":[\"hud\"]}";

/* The host functions this mod may import. Nothing else is available: no libc, no WASI, no files. */
__attribute__((import_module("falcon"), import_name("hud_text")))
int falcon_hud_text(int align, int x, int y, int argb, int shadow, const char *text, int length);
__attribute__((import_module("falcon"), import_name("register_block")))
int falcon_register_block(const char *id, int length, float hardness, float resistance, int light, int flags);

/* A string in the module's own memory: a pointer and a length, never NUL-terminated. */
static const char kBlockName[] = "ruby_block";
static const char kHudLine[] = "examplemod is running";

WASM_EXPORT(int) falcon_on_event(int event, int a0, int a1) {
    (void)a0;
    (void)a1;
    if (event == 0) {  /* kEventInit */
        falcon_register_block(kBlockName, sizeof(kBlockName) - 1, 2.0f, 3.0f, 0, 0);
    }
    if (event == 2) {  /* kEventFrame: draw */
        falcon_hud_text(0 /*left*/, 4, 4, 0xFFFFFFFF, 1, kHudLine, sizeof(kHudLine) - 1);
    }
    return 0;
}
```

```sh
zig cc -target wasm32-freestanding -O2 -Wl,--no-entry -Wl,--export=falcon_on_event -o examplemod.wasm mod.c
# or: clang --target=wasm32 -O2 -nostdlib -Wl,--no-entry -Wl,--export=falcon_on_event -o examplemod.wasm mod.c
```

Two things to get right, or the module is refused:

- **memory limits.** Declare a maximum: `-Wl,--initial-memory=131072 -Wl,--max-memory=131072` (2 pages). A module that lets its memory grow without a maximum is refused,
  because the sandbox has to know how much it can take.
- **no other imports.** Anything but `falcon.*` (a libc call, `wasi_snapshot_preview1`, a compiler helper) is refused by name in the log.

## From Rust

```rust
// src/lib.rs - the manifest lives in its own file, so nobody has to count bytes.
#![no_std]
#![no_main]

#[link_section = "falcon.mod"]
#[used]
static MANIFEST: [u8; include_bytes!("falcon.mod.json").len()] = *include_bytes!("falcon.mod.json");

#[link(wasm_import_module = "falcon")]
extern "C" {
    fn hud_text(align: i32, x: i32, y: i32, argb: i32, shadow: i32, text: *const u8, length: i32) -> i32;
}

static LINE: &[u8] = b"examplemod is running";

#[no_mangle]
pub extern "C" fn falcon_on_event(event: i32, _a0: i32, _a1: i32) -> i32 {
    if event == 2 {
        unsafe { hud_text(0, 4, 4, -1, 1, LINE.as_ptr(), LINE.len() as i32) };
    }
    0
}

#[panic_handler]
fn panic(_: &core::panic::PanicInfo) -> ! { core::arch::wasm32::unreachable() }
```

```toml
# Cargo.toml
[lib]
crate-type = ["cdylib"]
[profile.release]
panic = "abort"
lto = true
```

```sh
cargo build --target wasm32-unknown-unknown --release
# then rename target/wasm32-unknown-unknown/release/examplemod.wasm
```

`#[link_section = "falcon.mod"]` writes the custom section and `wasm_import_module = "falcon"` puts the imports in the `falcon` module. Check the result with
`wasm-objdump -x examplemod.wasm | head -40`: the imports must all read `falcon.<name>`, the section `falcon.mod` must be there, and the memory must have a maximum
(`-C link-arg=-zstack-size=65536` and the default linker settings give one; if `wasm-objdump` shows `memory[0]` without a max, the module will be refused).

## A mod that does more (API version 2)

A block with a recipe, an entity with a model of its own, the light at a place and a value kept in the world. The records are the ones `api.hpp` lays out: the first
word of every one of them is how many bytes the mod wrote, so a field added later goes at the end and an older, shorter record is still read correctly.

```c
#define WASM_EXPORT(name) __attribute__((visibility("default"), used))
__attribute__((section("falcon.mod"), used))
static const char kManifest[] =
    "{\"id\":\"examplemod\",\"api_version\":2,\"permissions\":[\"registry\",\"world\",\"entities\",\"storage\"]}";

__attribute__((import_module("falcon"), import_name("block_define")))   int falcon_block_define(const void *, int, const char *, int);
__attribute__((import_module("falcon"), import_name("recipe_shaped")))   int falcon_recipe_shaped(const char *, int, int, const char *, int);
__attribute__((import_module("falcon"), import_name("recipe_shaped_row"))) int falcon_recipe_shaped_row(int, const char *, int);
__attribute__((import_module("falcon"), import_name("recipe_shaped_key"))) int falcon_recipe_shaped_key(int, int, const char *, int);
__attribute__((import_module("falcon"), import_name("entity_spawn")))    int falcon_entity_spawn(const char *, int, float, float, float, int);
__attribute__((import_module("falcon"), import_name("entity_set_model"))) int falcon_entity_set_model(int, int, const char *, int);
__attribute__((import_module("falcon"), import_name("entity_model_part"))) int falcon_entity_model_part(int, int, const void *, int);
__attribute__((import_module("falcon"), import_name("world_light")))     int falcon_world_light(int, int, int);
__attribute__((import_module("falcon"), import_name("data_set")))        int falcon_data_set(const char *, int, const char *, int);

/* BlockDefRecord: the size word, then hardness, resistance, light, flags, tool class, tier, drop kind, the two fire odds, the random tick, the slots. A block
   that needs a pickaxe of iron, that burns, and that ticks. */
static const int kRuby[] = {48, 0x40000000 /* 2.0f */, 0x40400000 /* 3.0f */, 7, 0x41 /* a tool, flammable, ticking */,
                            1 /* pickaxe */, 5 /* iron */, 0 /* drops itself */, 5, 20, 0, 0};

/* One box of a model of the mod's own: a post an eighth of a turn round, a block and a half tall. */
static const int kPost[] = {80, 0, 0, 0, 0, 0x3F490FDB /* 0.785f */, 0, -4, -24, -4, 8, 24, 8, 0x3F800000, 0x3F333333, 0x3FCCCCCD, 0, 0, 16, 16};

static const char kBlockName[] = "ruby_block", kRow[] = "RR", kRedstone[] = "minecraft:redstone";
static const char kTorch[] = "minecraft:torch", kBlob[] = "blob", kTexture[] = "examplemod:textures/entity/blob.png";
static const char kSpawned[] = "spawned", kYes[] = "yes", kNo[] = "no";

WASM_EXPORT(int) falcon_on_event(int event, int a0, int a1) {
    (void)a0; (void)a1;
    if (event == 0) {  /* kEventInit: everything that is not the world */
        const int block = falcon_block_define(kRuby, sizeof(kRuby), kBlockName, sizeof(kBlockName) - 1);
        const int recipe = falcon_recipe_shaped(kTorch, sizeof(kTorch) - 1, 4, (const char *)0, 0);
        falcon_recipe_shaped_row(recipe, kRow, 2);
        falcon_recipe_shaped_key(recipe, 'R', kRedstone, sizeof(kRedstone) - 1);
        (void)block;
    }
    if (event == 3) {  /* kEventWorldLoad: everything that needs the world */
        const int light = falcon_world_light(0, 70, 0);              /* the sky's light in bits 8-11, the blocks' in bits 0-3 */
        const int sunny = ((light >> 8) & 15) > 0;
        falcon_data_set(kSpawned, 7, sunny ? kYes : kNo, sunny ? 3 : 2);  /* kept in the world's own save */
        const int blob = falcon_entity_spawn(kBlob, 4, 0.5f, 70.0f, 0.5f, 7 /* a tag of the mod's own */);
        falcon_entity_set_model(blob, 3 /* the mod's own boxes */, (const char *)0, 0);
        /* (the picture's name is set with entity_set_text(blob, 1, ...), and the box above goes in with entity_model_part(blob, 0, kPost, sizeof(kPost))) */
    }
    return 0;
}
```

What is worth noticing: the block's definition is **numbers in a record**, and its strings and drops come through the calls that follow it; the recipe is made by one
call and then filled in a row and a key at a time; the entity shows a model of the mod's own boxes, from a picture in the mod's pack
(`<game dir>/mods/examplemod/assets/examplemod/textures/entity/blob.png`); and what the mod keeps in the world goes in with the world's own save, so it is there again
when the player comes back to it ([api-reference.md](api-reference.md) has every call).

## Trying it

1. Copy the `.wasm` into `<game dir>/mods/` (Mods screen -> **Open Mods Folder**).
2. **Mods** in the client: the file is listed under **WASM Mods (Falcon Mods)** as *Running*, and the right-hand side shows what it asked to be allowed to do.
3. Open a world: the line is drawn in the top-left corner, and `examplemod:ruby_block` is in the creative search tab.

If something is wrong, the Mods screen says so (*Refused* with the reason, or *Stopped* with the trap's message), and the client's log has the same line prefixed
`[mod:examplemod]`. The log is `logs/latest.log` in Falcon's folder.
