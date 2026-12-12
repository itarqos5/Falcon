# The anticheat lab (Paper + Grim)

The multiplayer tick has to be the vanilla client's tick, packet for packet, or the servers that run Grim flag it. The lab for
that is a real server with a real anticheat, and the matrix of actions the two are compared over:
`tools/anticheat/`. This page is only the pointer to it; the reasoning lives with the files.

- **The server**: Paper 26.3 (build 273) with GrimAC 2.3.75, `online-mode=false`, a hidden 1 GB process on 127.0.0.1:25565 with
  RCON on 25575, a superflat world, four chunks of view, no mobs and no spawn chunks. `tools\anticheat\start-server.ps1`,
  `stop-server.ps1`, `reset-server.ps1`; the settings are the snapshot in `tools\anticheat\config`, applied on every start.
- **The evidence**: Grim's alerts in the server log (`alerts.print-to-console`), its violation history (`/grim history`, every
  flag including those under the alert threshold), and `/grim verbose` for a run that needs the numbers. Nothing of ours is
  loaded on the server; the lab is deletable by deleting `tools/anticheat/server` and the folder.
- **The matrix**: `tools/anticheat/TESTS.md`, one section per action (walk, sprint, sneak, jump, a step, a fall, the server
  teleport, ender pearl, wind charge, mace, elytra, riptide, boat, minecart, damage, inventory, containers, placing and
  breaking, chat, creative flight). Each says what the vanilla client sends, what Grim checks (its check names), what Falcon
  sends today (from `src/net/multiplayer_client.cpp` and `src/game/game_session_remote.cpp`, not remembered), and what passes.
  The last sections are what phase 1 changed in the client and why (the body ticked from the login, the play phase's client
  information, `player_abilities`, the teleport's `calculateAbsolute`, the sprint bit, the vehicle echo, the tick catch-up), and
  what it deliberately left alone (the hashed stacks without component hashes, the 30 s read timeout, the rotation packet's
  timing).
- **One command**: `tools\anticheat\run-matrix.ps1` starts from a clean server, runs the rows (the client hidden, scripted with
  `--key`/`--press`/`--type`, the server steered over RCON), and writes `tools\anticheat\runs\<time>\summary.md` plus one text
  file per row: the client's log, the server's lines, every server command the row sent with its answer, and Grim's history. It
  exits non-zero if any row failed, and it stops the server when it is done.
- **Reading the client's side**: `FALCON_NET_LOG=1` puts the client's own view in its log (each teleport with its relative mask,
  the body every ten ticks, every chunk and chunk batch, the loader once a second); `FALCON_PACKET_LOG=1` logs every packet the
  server sends. A mismatch is a disagreement between two machines, and the server's log only has one half of it.
