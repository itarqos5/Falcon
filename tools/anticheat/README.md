# The anticheat lab

A real server with a real anticheat, for testing Falcon's multiplayer tick by tick: **Paper 26.3 (build 273)** with
**GrimAC 2.3.75** on 127.0.0.1, `online-mode=false`, hidden, low RAM. The client joins it with `--connect 127.0.0.1:25565
--username Tester`; the server's own answers (corrections, kicks), Grim's alerts and Grim's violation history are the evidence.
Nothing here is part of a build: the whole folder can be deleted, and `server/` is where the downloaded jars and the world live
(gitignored).

Grim is the anticheat of the public servers that matter here, and it runs on Spigot, Paper, Folia or Fabric only (it hooks
deep into the server's internals). Pumpkin with PatchBukkit and Grim was considered and dropped: no evidence of that combination
working, and Grim's checks are NMS-bound. Paper 26.3 is the closest thing to what a server the player joins runs.

## What is here

```
tools/anticheat/
  README.md            this file
  TESTS.md             the matrix: what each action sends, what Grim checks, what Falcon sends, what passes
  start-server.ps1     fetch what is missing, apply the settings, start hidden, wait for "Done"
  stop-server.ps1      RCON "stop", wait, only then end the process (and only this lab's)
  reset-server.ps1     stop, delete world/logs/Grim history, put the settings back
  rcon.ps1             Invoke-Rcon (dot-source it), and a command line of its own
  run-matrix.ps1       run the rows against the server and write one summary
  config/              the settings snapshot: server.properties, Paper's two yml, Grim's config and punishments
  server/              created by start-server.ps1: the jars, the world, the logs, the plugins' files (NOT committed)
  runs/                created by run-matrix.ps1: one folder per run (NOT committed)
```

## Commands

```
tools\anticheat\start-server.ps1                 # Paper + Grim on 25565, RCON 25575, world spawn 0,1,0
tools\anticheat\start-server.ps1 -Port 25566 -RconPort 25576
tools\anticheat\stop-server.ps1                  # ask it to stop; nothing left running
tools\anticheat\stop-server.ps1 -ForceKill       # if it is wedged
tools\anticheat\reset-server.ps1                 # clean world and history, settings back
tools\anticheat\rcon.ps1 -Command "list"         # one command, the server's answer
tools\anticheat\run-matrix.ps1                   # every core row, from a clean server, then stops the server
tools\anticheat\run-matrix.ps1 -List             # what the rows are
tools\anticheat\run-matrix.ps1 -Only walk,pearl
tools\anticheat\run-matrix.ps1 -IncludeOptional  # the rows that still need tuning (mace, elytra, boat, ...)
tools\anticheat\run-matrix.ps1 -ReuseServer      # use the server that is up; do not reset and do not stop it
```

`start-server.ps1` needs Java 25 or newer (Paper 26.3's minimum). It looks at `-Java`, `JAVA_HOME`, the JDKs under
`C:\Program Files\Java` and `java` on the PATH, in that order, and asks each its version, because `JAVA_HOME` on this PC is an
older JDK. It refuses to start if something else already listens on 25565 or 25575 (another server on this PC used to run on
its own port and its own jar; the two never touch).

The client is `build\Falcon.exe` by default (`run-matrix.ps1 -Exe dist\Falcon.exe` to use another). Its assets and data tables
come from its own defaults; `-Assets` and `-Data` override them. Its scratch game folder is `%TEMP%\falcon-anticheat\game`
(`-GameDir`).

## The server, and why it is set up this way

`config/server.properties` (copied over the server's own on every start, with the port and the RCON password written in):

- `online-mode=false`, `enforce-secure-profile=false`: no account of the player's is ever involved. The harness uses the name
  `Tester`.
- a flat world of bedrock + 60 stone + 3 dirt + grass, grass at y=0, `generate-structures=false`, `level-seed=1`;
- `view-distance=4`, `simulation-distance=4`, a 1 GB heap (`-Memory`), Aikar's flags tuned down (no `AlwaysPreTouch`), the
  process at BelowNormal priority, a hidden window, `spawn-protection=0`, no mobs, no nether, no end;
- no spawn chunks are kept loaded (Paper 26.3 has no keep-spawn-loaded), which is most of the RAM saving. A consequence: before
  a player is online, `setblock`/`fill` at the spawn says "That position is not loaded". The harness's timeline waits for the
  player, so this is only a trap for a hand-typed RCON command;
- `enable-rcon` on 25575 (password `falconlab`): that is how stop, the world setup and the harness talk to the server. Nothing
  opens a console window and nothing has to type into one.
- Paper's `packet-limiter` is left at its default (500 packets in 7 s is a KICK): it is part of what a real server does, and a
  client that bursts packets should be caught by it.

`config/grim-config.yml` is Grim's own file with `check-for-updates: false` (the lab is offline and unattended; one less
external call and the same startup lines every run). `alerts.print-to-console` stays true. `config/grim-punishments.yml` is the
default: no kick at all, `100:40 [alert]` and `1:1 [log]` — the alert goes to the console, and Grim's data store
(`database.enabled: true`) writes the violation to `/grim history`, so a flag below the alert threshold is still counted.
Grim's violation history lives in `server/plugins/GrimAC/data/history.v1.db` (SQLite) and is deleted by `reset-server.ps1`.

## The observer

Grim itself, with no plugin of ours, because it has the flags:

- **alerts to the console**: every alert is a line in `server/logs/latest.log` (`Tester failed Simulation (x1) 0.0001 ...`),
  which is what the harness counts;
- **`/grim history <player>`**: every flag, including those under the alert threshold (`1:1 [log]`), with its session and
  verbose text; the harness stores it per row and checks that it did not grow;
- **`/grim verbose`** from the console (`run-matrix.ps1 -VerboseChecks`) turns on every check's per-tick detail for the length of
  the run: that is the number behind a mismatch, not a feeling.

Paper has no flag to log its own `PlayerFailMoveEvent` (the 100-blocks-per-tick correction), and Grim's `Simulation` fires
before it at 0.001 of a block; an observer plugin was therefore not written.

## Phase 1: the lab, made honest

The first client that joined found two mistakes in the lab's own settings, both in `config/server.properties`:

- `white-list` was **true** with an empty `whitelist.json`, so the server refused every login ("You are not whitelisted on this
  server!"). Nothing had ever joined in phase 0, so nothing had caught it. It is `false` now;
- `allow-flight` was **true**, which turns off the server's own "Flying is not enabled" kick and the `clientIsFloating` counter
  behind it. A real server has it false, and the `creative_fly` and join rows are about exactly that, so it is false now.

`run-matrix.ps1` had three kinds of its own blindness, also fixed:

- every row began where the last one ended (the server saves a player on logout), so a walked distance meant nothing, and a row that
  killed the player left a **dead** body: a dead player ignores `/tp`, so every row after it measured nothing. The saved player is
  thrown away before each row now, so each one starts at the world spawn with full health;
- `data get entity <player>` answers with the whole entity, and RCON cuts the line off part-way, before `Pos` or `Health`: the three
  rows that looked for them always failed. Each row now asks for the one field it needs;
- a timeline command that did nothing (a `tp` that was refused, an `item replace` on a player who was not there) left no trace. Every
  command and its answer is written into the row's file now.

Two aids were added to the client for this, both off unless the environment asks:

- `FALCON_NET_LOG=1`: in the client's own log, every teleport (with its relative mask and what became of it), the body's position
  and motion every ten ticks, every chunk, every chunk batch, and the loader's progress once a second;
- `FALCON_PACKET_LOG=1` (already there from an earlier phase): one line per packet the server sends.

## What phase 1 proved (2026-12-12)

- the lab joins, and Grim is silent for a plain join: `join` PASS with no alert and no history entry, and a player the server puts
  in mid-air falls and lands instead of being kicked for flying (`allow-flight=false` and the body ticked from the login on);
- a server teleport is answered and lands: `teleport` PASS, ended at x 60.5 after `tp Tester 60 1 60 90 0`;
- chat, block placing and breaking, and the inventory and container menus all run with no alert and no "invalid menu";
- the teleport's maths (`calculateAbsolute`: the pitch clamp, `ROTATE_DELTA`, the delta bits) is unit-tested in `falcon_net_tests`.

What it did **not** prove, and what to fix first:

- **the client's chunk stream stalls** (TESTS.md, finding 2): one chunk, no batches, the loading screen waits out its 30 s in every
  row. With the loading screen up the client takes no keys, so the movement rows only show that nothing is flagged, not that the
  movement is the game's. Tried without luck: the play phase's client information, `view-distance=10` on the server (the snapshot
  is back to 4), no GrimAC. This is the next
  thing to fix; everything else in the matrix is downstream of it;
- `creative_fly` therefore cannot yet prove the abilities packet, and the `fall` row takes 0.5 damage from 8 blocks where 5 is
  right (the server drops the movement it gets before it counts the client as loaded);
- mace, elytra, riptide and minecart were not run: they still need their aiming and timing tuned.

The row results, and the evidence for each, are the table at the end of `TESTS.md`.

## What was verified, and what was not

Verified by running it (2026-12-12, phase 0):

- Paper 26.3 build 273 starts with Grim 2.3.75-2168f82 on 127.0.0.1:25565, RCON on 25575, hidden, BelowNormal, in ~10 s
  (`Done (9.5s)`), and `grim version` over RCON answers;
- `reset-server.ps1` deletes the world and Grim's history and restores the settings; `start-server.ps1` starts from that state;
  `stop-server.ps1` (RCON `stop`) ends it, and no Java process of the lab is left;
- `setworldspawn`, `gamerule`, `time set`, `list`, `grim history` all answer over RCON;
- the jars are the pinned ones: Paper `paper-26.3-273.jar` SHA-256
  `2279e4e07120679c8847eee24565b37494b8189b7fd9f33767a3757f2f041364`; Grim `GrimAC.jar` (2.3.75-2168f82) SHA-256
  `8f29f5a358c5a9dc283152a6d42540576df495f8cb91cf210351057b1aff0e47`. `start-server.ps1` fetches either when missing and checks
  the hash. Grim is taken from Modrinth first, and, because Modrinth's CDN began answering 404 on 2026-12-12, from the GitHub
  CI artifact of the same commit through nightly.link second; both were checked to give that exact jar (the artifact link expires
  after 90 days — then update the SHA and the URL in `start-server.ps1`; the lab does not care which build it is as long as the
  config still matches);
- `run-matrix.ps1` was run end to end with a stand-in executable instead of the client (`-Exe C:\Windows\System32\cmd.exe
  -Only join`): it reset and started the server, started the process hidden, sliced the server's log, read Grim's history, wrote
  `summary.md` and `results.csv`, exited non-zero on the failing row, and stopped the server. No Java process was left over.
  What that does *not* prove is any of the client-side timing: the rows' seconds are guesses until a real client runs.

**Not verified in phase 0**: no client ever joined (the build directory was owned by another agent, so the rows could not run).
So "Grim punishes nothing at login" is not yet a measured fact — the `join` row of the matrix is that measurement, and it is the
first thing phase 1 should do. The matrix's row timings (seconds for the join, for aiming, for the clicks) are first guesses;
the aiming uses `/rotate` over RCON because the hidden window has no real mouse to turn the camera with (`--move` moves the
*pointer* for GUI clicks, not the view). The rows that depend on it are marked optional until phase 1 tunes them.

## Phase 1, in order

1. `run-matrix.ps1 -Only join` — one clean login. Confirm Grim logs nothing and the client's join log reads
   `join: in the world ... as entity ...`.
2. `-Only walk,sprint,sneak,stop,jump,step` — the movement rows, with `-VerboseChecks` on a second pass to read the numbers.
3. `-Only fall,teleport,pearl,wind_charge` — the rows the private list of likely failures points at (teleport ack, velocity,
   pitch clamp).
4. The optional rows one at a time, starting with `boat` (the most likely to fail: the client sends `move_vehicle` where the
   vanilla client may not) and `creative_fly` (expected to fail: no `player_abilities` packet exists in Falcon).

The likely-failure list from reading the code is the last section of `TESTS.md`; it is the order in which to look for a fix,
not a list of things to change blindly.
