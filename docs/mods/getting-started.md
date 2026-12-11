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
| `api_version` | yes | the version of this API the mod was written for. This client speaks **1**; a mod asking for more is refused with a log line rather than half-run. |
| `permissions` | no | what the mod wants to be allowed to do: `registry`, `hud`, `keys`, `world`, `chat`, `events`, `storage`, `commands`, `sound`, `particles`, `displays`, `overlays` ([sandbox.md](sandbox.md)). A permission it did not ask for is refused at the host function, whatever it calls. |
| `name`, `version`, `author`, `description` | no | shown in the Mods screen. |
| `depends` | no | ids of other mods to load first. A missing one is a log line, not a failure. |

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

## Trying it

1. Copy the `.wasm` into `<game dir>/mods/` (Mods screen -> **Open Mods Folder**).
2. **Mods** in the client: the file is listed under **WASM Mods (Falcon Mods)** as *Running*, and the right-hand side shows what it asked to be allowed to do.
3. Open a world: the line is drawn in the top-left corner, and `examplemod:ruby_block` is in the creative search tab.

If something is wrong, the Mods screen says so (*Refused* with the reason, or *Stopped* with the trap's message), and the client's log has the same line prefixed
`[mod:examplemod]`. The log is `logs/latest.log` in Falcon's folder.
