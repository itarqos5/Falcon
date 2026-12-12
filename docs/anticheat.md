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
  The last section is the list of places the reading found Falcon can differ (no `player_abilities` packet, the client-simulated
  boat, the unclamped teleport pitch, the unread `ROTATE_DELTA`, the dropped ticks under 15 FPS, the hashed stacks without
  component hashes, ...).
- **One command**: `tools\anticheat\run-matrix.ps1` starts from a clean server, runs the rows (the client hidden, scripted with
  `--key`/`--press`/`--type`, the server steered over RCON), and writes `tools\anticheat\runs\<time>\summary.md` plus one text
  file per row. It exits non-zero if any row failed, and it stops the server when it is done.
