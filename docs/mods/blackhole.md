# A blackhole, end to end

The worked example this API was widened for: a boss bar, a particle vortex, and hundreds of blocks spiralling into a point in front of the player - the three things a
mod could not do before (`particles`, `displays`, `overlays`). It is one C file and a manifest; nothing of Falcon is linked into it and it needs no libraries.

```c
/* blackhole.c - a Falcon mod: a singularity that eats the blocks round it, with a boss bar and a particle vortex.
 *
 *   zig cc -target wasm32-freestanding -O2 -Wl,--no-entry -Wl,--export=falcon_on_event \
 *          -Wl,--initial-memory=131072 -Wl,--max-memory=131072 -o blackhole.wasm blackhole.c
 *   (or: clang --target=wasm32 -O2 -nostdlib -Wl,--no-entry -Wl,--export=falcon_on_event ...)
 */
#define WASM_EXPORT(name) __attribute__((visibility("default"), used)) name

__attribute__((section("falcon.mod"), used))
static const char kManifest[] =
    "{\"id\":\"blackhole\",\"name\":\"Blackhole\",\"version\":\"1.0.0\",\"author\":\"you\","
    "\"description\":\"A singularity: a particle vortex, blocks pulled in, and a boss bar.\",\"api_version\":1,"
    "\"permissions\":[\"events\",\"world\",\"particles\",\"displays\",\"overlays\"]}";

/* The host functions used here: numbers and (pointer, length) pairs only. */
__attribute__((import_module("falcon"), import_name("player_number")))
float player_number(int which);                       /* 0 x, 1 y, 2 z, 4 yaw, 5 pitch */
__attribute__((import_module("falcon"), import_name("display_spawn_block")))
int display_spawn_block(const char *name, int length, float x, float y, float z);
__attribute__((import_module("falcon"), import_name("display_set_transform")))
int display_set_transform(int id, float tx, float ty, float tz, float qx, float qy, float qz, float qw, float sx, float sy, float sz, int ticks);
__attribute__((import_module("falcon"), import_name("display_remove")))
int display_remove(int id);
__attribute__((import_module("falcon"), import_name("particles_spawn")))
int particles_spawn(const char *name, int length, float x, float y, float z, float vx, float vy, float vz, int count, float spread, float speed,
                    float lifetime, float size, int colour, int flags);
__attribute__((import_module("falcon"), import_name("title_show")))
int title_show(const char *title, int titleLength, const char *subtitle, int subtitleLength, int fadeIn, int stay, int fadeOut);
__attribute__((import_module("falcon"), import_name("bossbar_add")))
int bossbar_add(const char *id, int idLength, const char *name, int nameLength, float progress, int colour, int style);
__attribute__((import_module("falcon"), import_name("bossbar_progress")))
int bossbar_progress(const char *id, int idLength, float progress);

#define S(literal) literal, (int)(sizeof(literal) - 1)   /* a string, as the (pointer, length) the ABI takes */

#define kBlocks 600
#define kPi 3.14159265f

/* Twenty-four directions, 15 degrees apart: a cos/sin table, so the mod needs no libm at all. The vortex rings are cut from it, and the player's yaw is
 * turned into one of them to know where they are looking. */
static const float kDirX[24] = {1.0f,   0.9659f, 0.8660f, 0.7071f, 0.5f,    0.2588f, 0.0f,    -0.2588f, -0.5f,    -0.7071f, -0.8660f, -0.9659f,
                                -1.0f,  -0.9659f, -0.8660f, -0.7071f, -0.5f,  -0.2588f, 0.0f,    0.2588f,  0.5f,     0.7071f,  0.8660f,  0.9659f};
static const float kDirY[24] = {0.0f,   0.2588f, 0.5f,    0.7071f, 0.8660f, 0.9659f, 1.0f,    0.9659f,  0.8660f,  0.7071f,  0.5f,     0.2588f,
                                -0.0f,  -0.2588f, -0.5f,  -0.7071f, -0.8660f, -0.9659f, -1.0f,  -0.9659f, -0.8660f, -0.7071f, -0.5f,   -0.2588f};

/* The blackhole: where it is, and the blocks falling into it (their own angle on the disc, their radius, their scale). */
static float hx, hy, hz;
static int ids[kBlocks];
static float angle[kBlocks], radius[kBlocks];
static int count;
static int ticks;
static int eaten;
static unsigned rnd = 12345u;

static float nextRandom(void) {  /* a small generator of its own: 0..1 */
    rnd = rnd * 1664525u + 1013904223u;
    return (float)(rnd >> 8) / 16777216.0f;
}

/* Where a block is, relative to the hole: on the disc the camera sees, at its own angle and radius. */
static void orbitOf(int i, float out[3]) {
    const int dir = (int)(angle[i] * 24.0f / (2.0f * kPi)) & 23;  /* the ring is the (cos, sin) of the block's own angle */
    out[0] = kDirX[dir] * radius[i];
    out[1] = kDirY[dir] * radius[i];
    out[2] = 0.0f;
}

WASM_EXPORT(int) falcon_on_event(int event, int a0, int a1) {
    if (event == 3) {  /* kEventWorldLoad: the hole is put where the player is looking, and everything is summoned */
        float yaw = player_number(4);
        for (int k = 0; k < 4 && yaw < 0.0f; ++k) yaw += 360.0f;
        const int dir = (int)((yaw + 7.5f) / 15.0f) % 24;
        hx = player_number(0) - kDirY[dir] * 8.0f;  /* eight blocks ahead: forward is (-sin, cos) */
        hy = player_number(1) + 2.0f;
        hz = player_number(2) + kDirX[dir] * 8.0f;
        for (int i = 0; i < kBlocks; ++i, ++count) {
            ids[i] = display_spawn_block(S("minecraft:stone"), hx, hy, hz);  /* (the position is the hole: the translation moves the block) */
            angle[i] = nextRandom() * 2.0f * kPi;
            radius[i] = 1.5f + nextRandom() * 5.0f;
        }
        title_show(S("BLACKHOLE"), S("the end of everything"), 10, 60, 20);
        bossbar_add(S("gravity"), S("Singularity"), 0.0f, /*red*/ 2, /*notched_10*/ 2);
        particles_spawn(S("portal"), hx, hy, hz, 0.0f, 0.0f, 0.0f, 400, 3.0f, 0.1f, 4.0f, 0.4f, 0x00B060FF, 1);
    }
    if (event == 1) {  /* kEventTick: everything falls a little further in */
        if (count == 0) return 0;
        ++ticks;
        for (int i = 0; i < kBlocks; ++i) {
            angle[i] += 0.12f + 0.25f / radius[i];  /* the nearer it is, the faster it goes round */
            if (angle[i] > 2.0f * kPi) angle[i] -= 2.0f * kPi;
            radius[i] *= 0.985f;
            if (radius[i] < 0.6f) {  /* it went in: another one starts at the rim */
                radius[i] = 5.5f + nextRandom() * 1.5f;
                angle[i] = nextRandom() * 2.0f * kPi;
                ++eaten;
            }
        }
        /* The transforms are only sent every third tick, eased over those three: the client does the sliding, so nine hundred blocks cost three hundred
         * calls a tick and not nine hundred. (display_move would step a position; a translation is what the client interpolates.) */
        if (ticks % 3 == 0) {
            for (int i = 0; i < kBlocks; ++i) {
                float offset[3];
                orbitOf(i, offset);
                const float scale = 0.08f + radius[i] * 0.06f;  /* the debris shrinks as it falls */
                display_set_transform(ids[i], offset[0], offset[1], offset[2], 0.0f, 0.0f, 0.0f, 1.0f, scale, scale, scale, 3);
            }
        }
        /* The vortex and the bar move every tick: twenty-four particles and one number, well inside the budget. */
        particles_spawn(S("portal"), hx, hy, hz, 0.0f, 0.0f, 0.0f, 24, 1.4f, 0.05f, 1.2f, 0.3f, 0x00B060FF, 1);
        float progress = (float)(eaten % 600) / 600.0f;
        bossbar_progress(S("gravity"), progress);
        if (eaten == 600) title_show(S("SATURATED"), S("it is full"), 5, 40, 20);  /* one line of drama, once */
    }
    (void)a0;
    (void)a1;
    return 0;
}
```

Two details worth knowing before copying it:

- **The hole is a position; the motion is a translation.** Every block display is summoned once, at the hole, and the translation of its transformation carries it
  round the disc. That is what lets the client ease the movement between the mod's updates (`display_set_transform`'s last argument): the mod sends the next place
  every third tick and the client slides the blocks in between. Sending three hundred transforms a tick is a few hundred host calls; sending three thousand would
  be refused with `FALCON_E_BUDGET` halfway through the tick, and half the ring would hop.
- **Nothing here needs a tick per entity.** `kEventModEntityTick` (the event a `display_spawn_mod` entity gets) is for entities whose *own* behaviour is
  individual. A ring that moves as one thing is one loop in `kEventTick`, and the shared 4 ms that the entity ticks would have had is left alone.

## What the pieces are

| Piece | The call | What it costs |
|---|---|---|
| the blocks | `display_spawn_block` × 600, then `display_set_transform` every third tick | 2048 displays are the cap; a display is one draw call a frame |
| the vortex | `particles_spawn` × 24 a tick, one big burst at the start | 2048 particles a tick is the cap; the engine's pool is 16384 |
| the drama | `bossbar_add` once, `bossbar_progress` a tick, `title_show` twice | one bar, 16 per mod |

## In Rust

The same calls, declared as imports - a mod is the same `.wasm` whatever wrote it:

```rust
#[link(wasm_import_module = "falcon")]
extern "C" {
    fn particles_spawn(name: *const u8, length: i32, x: f32, y: f32, z: f32, vx: f32, vy: f32, vz: f32, count: i32, spread: f32, speed: f32,
                       lifetime: f32, size: f32, colour: i32, flags: i32) -> i32;
    fn display_spawn_block(name: *const u8, length: i32, x: f32, y: f32, z: f32) -> i32;
    fn display_set_transform(id: i32, tx: f32, ty: f32, tz: f32, qx: f32, qy: f32, qz: f32, qw: f32, sx: f32, sy: f32, sz: f32, ticks: i32) -> i32;
    fn bossbar_add(id: *const u8, id_length: i32, name: *const u8, name_length: i32, progress: f32, colour: i32, style: i32) -> i32;
}

static STONE: &[u8] = b"minecraft:stone";

// ... and the same ring, with the same two calls a tick.
```

[api-reference.md](api-reference.md) has every function; [events.md](events.md) has the events; the manifest and the build line are in
[getting-started.md](getting-started.md).
