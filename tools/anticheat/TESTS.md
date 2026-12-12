# The anticheat test matrix

What this is: every action of the matrix, what the vanilla client sends for it, what Grim reads, what Falcon sends today (read
from the code, not remembered), and what makes the row pass. The rows themselves are in `run-matrix.ps1` (the `$allRows` table);
this file is the reasoning behind them. The harness, the server and the scripts are described in `README.md`.

The server-side facts here come from the 26.3 server that the Paper jar contains (`javap -c -p -constants -cp
server\versions\26.3\paper-26.3.jar ...` on `ServerGamePacketListenerImpl`, `PositionMoveRotation`, `Input`,
`ServerboundAcceptTeleportationPacket`). Grim's check names are from the Grim sources (`checks/impl/<group>/<name>.java`,
2.3.75-2168f82). Where the vanilla *client*'s own packet code was not read (no client jar on this PC), the row says so.

## How a row passes

1. The client ran and exited on its own (`--capture-after`), with exit code 0.
2. The server printed **no Grim alert for the player** in the lines the row produced
   (`<player> failed <check> (xN) ...`, the alert format in `plugins/GrimAC/config.yml` with `alerts.print-to-console: true`).
3. The server said nothing about the movement: no `moved wrongly!`, no `moved too quickly!`, no
   `multiplayer.disconnect.invalid_player_movement`, no `Flying is not enabled`, and the player was not kicked.
4. No chat validation failure, and the player's row in `/grim history` did not grow (a violation below the alert threshold is
   still written to Grim's data store, `database.enabled: true`; the default punishments only add the console `[alert]` at 100).
5. The row's own expectation (its `Expect` patterns and `Check`), for example "health is below 20" after the fall.

The client is Falcon at `build\Falcon.exe` (hidden: `--background`, `--mute`, `--capture`), the server is Paper 26.3 build 273
with GrimAC 2.3.75, `online-mode=false`, a superflat world whose grass is y=0.

## The rows

### join — join and stand still

- **Vanilla sends**: handshake and login, `login_acknowledged`, in configuration `client_information` and `minecraft:brand`,
  the known-packs answer, `finish_configuration` ack, then `chunk_batch_received` per batch, `player_loaded` once the world is
  on screen, and the keep-alive answers.
- **Grim reads**: the brand (`ClientBrand`, `misc`), the client information (view distance ≤ 32, 2–32), and the first tick:
  `BadPackets` for a packet before the login, `Timer` from the first movement.
- **Falcon sends**: the same, with brand `falcon` (`MultiplayerClient::handleLogin` case 2 sends `minecraft:brand` with
  "falcon"), the known-packs answer empty (`handleConfiguration` case 15), and movement only after `ServerboundPlayerLoadedPacket`
  (`GameSession::pumpRemote`: ready + the first teleport accepted). Its client information is `sendClientInformation`: view
  distance from the option (clamped 2–32), text filtering false, `allowListing`.
- **Passes when**: no alert of any kind, the client log says `join: in the world`, and the server log has no
  "packetevents ... invalid packet". This is the "Grim punishes nothing at login" check.

### walk — walk forward, then stop

- **Vanilla sends**: every tick while moving, one `ServerboundMovePlayerPacket.Pos` (one position packet per *client* tick is
  what the server enforces: `handleMovePlayer` kicks with `multiplayer.disconnect.invalid_player_movement` when
  `receivedPositionThisTick` is already set; the flag is reset by `client_tick_end`, not by the server's tick). A position is sent
  when the squared distance from the last sent one is `> 4.0E-8`, or when the 20-tick reminder came due. While only standing
  still, one position every 20 ticks.
- **Grim reads**: `Simulation` (`prediction`, the ported 1.8 movement engine), `OffsetHandler`, `Phase` (both also
  `prediction`), and `Timer` from the packet rate against wall time.
- **Falcon sends**: `MultiplayerClient::sendMovement` once per tick from `GameSession::sendRemoteTick`, after `Player::tick`:
  threshold `dx*dx+dy*dy+dz*dz > 4.0E-8 || positionReminder_ >= 20`, then `Pos` (30) or `PosRot` (31), `Rot` (32), `StatusOnly`
  (33) by what changed; flags byte bit 0 `onGround`, bit 1 `horizontalCollision` (the same two flags as
  `ServerboundMovePlayerPacket.packFlags`). `client_tick_end` (13) once per tick after the level's tick.
- **Passes when**: no alert; the client's x/z moved by more than ~4 blocks in the server's answer.

### sprint — sprint forward

- **Vanilla sends**: `player_command` (42) START_SPRINTING (action 1) when the sprint starts and STOP_SPRINTING (2) when it
  ends, the sprint bit in `player_input` (43), and the faster movement itself.
- **Grim reads**: `SprintA`–`SprintG` (the sprint state against the input and the movement), `NoSlow` (`movement`: the sprint
  speed against the ground and the input), `Simulation`.
- **Falcon sends**: `sendSprint` when `player_.sprinting` changes (`GameSession::sendRemoteTick`), `sendInput` when the 7-bit
  input byte changes, with bit 64 for sprint (`sampleInput` sets it from `key.sprint`, or the latched toggle-sprint).
- **Passes when**: no alert and the distance walked is larger than the walk row's.

### sneak — sneak forward

- **Vanilla sends**: the shift bit (32) in `player_input`; the pose itself is the server's (it sets the entity data). Sneaking
  movement is `NoSlow`'s 0.3 multiplier.
- **Grim reads**: `NoSlow`, `SprintA` (sneaking and sprinting at once is impossible), `Simulation`.
- **Falcon sends**: the shift bit from `sampleInput` (`key.sneak`, or the latched toggle-crouch) in the input packet; nothing
  else. The pose is local (`Player::updatePose`, `sneaking = pose == Crouching`) and the server makes its own from the input.
- **Passes when**: no alert.

### stop — walk, stop, stand for three seconds

- **Vanilla sends**: no movement packet at all until the 20-tick reminder, then one position; nothing else.
- **Grim reads**: `Timer`/`TimerLimit`/`NegativeTimer` (a client that keeps sending is fast, one that stops is idle),
  `BadPackets` for a position that repeats endlessly.
- **Falcon sends**: the reminder is `positionReminder_`, advanced in `sendMovement` and sent as a position when it reaches 20;
  after stopping, exactly one `Pos` every 20 ticks (and `client_tick_end` every tick). A stretch where the frame rate is under
  15 FPS drops ticks instead of catching up (`kMaxRemoteTicksPerFrame = 2` in `game_session_internal.hpp`), so Falcon is a
  *slow* client after a stall, never a fast one.
- **Passes when**: no alert.

### jump — jump while walking

- **Vanilla sends**: the jump bit (16) in `player_input`, and the position packets with `onGround` false in the air and true on
  landing (`ServerboundMovePlayerPacket` FLAG_ON_GROUND).
- **Grim reads**: `Simulation` (the 0.42 jump and the 0.08/0.098 gravity while the flag says in the air), `GroundSpoof`,
  `NoFall` (`groundspoof`: a client that claims the ground while falling).
- **Falcon sends**: the same flags from `player_.onGround` / `player_.horizontalCollision` after the ported tick. `onGround` is
  computed by the same collision walk as the game (`Player::move`), so the flags should be the game's, but nothing here has
  compared them tick for tick with a real client.
- **Passes when**: no alert. Watch `Simulation` in `/grim verbose` for an offset at the take-off and landing ticks.

### step — walk over a one-block step

- **Vanilla sends**: nothing special; the y of the position jumps by up to 0.6 within one tick, and `horizontalCollision`
  stays false while a step is taken.
- **Grim reads**: `Simulation` (the 0.6 step-up is part of the tick), `GroundSpoof` if the ground is claimed early.
- **Falcon sends**: `Player::move`'s step-up (the same 0.6 as the game, ported with floats); the block at 0,1,2 and 0,1,3 is
  put there by the harness while the player walks.
- **Passes when**: no alert and the server's y for the player is 1 block higher after the row.

### fall — fall eight blocks and land

- **Vanilla sends**: position packets only; the fall distance is not in any packet. The server works it out from the y delta
  (`ServerGamePacketListenerImpl.handlePlayerPositionChange`) and Grim does the same.
- **Grim reads**: `Simulation` (gravity and the landing), `NoFall` (a client that claims `onGround` while still falling),
  `GroundSpoof`.
- **Falcon sends**: `Pos` per tick from its own integrated fall (`player_.tick` → `aiStep`), so if Falcon's gravity or its
  `onGround` is off by a tick the server/Grim sees it in the y values. The fall damage itself is the server's; the client only
  sees `set_health`.
- **Passes when**: no alert and `Health` in `/data get entity` is below 20 (five damage for eight blocks in a superflat world).

### teleport — the server teleports the player while walking

- **Vanilla sends**: on `player_position` (73: id, x, y, z, dx, dy, dz, yaw, pitch, relative bit set) the client applies the
  change (`PositionMoveRotation.calculateAbsolute`: the parts in the relative set are added to what the player has, and the
  pitch is **clamped to [-90, 90] whatever the flags**), then answers `accept_teleportation` (0) with the teleport's id **and
  its position after applying it** (26.3's packet has id, x, y, z, yRot, xRot). The server checks that answer in
  `handleAcceptTeleportPacket` and runs it through the movement check, so the ack's position is a movement packet in effect.
  It also compares the id with `awaitingTeleport`, and **kicks** (`invalid_player_movement`) if the id matches but the ack's
  position is NaN/inf or there was no pending position.
- **Grim reads**: `Simulation`/`OffsetHandler` around the teleport (`SetbackBlocker` in `movement` decides what is ignored
  after a setback), and `BadPackets` for an ack that is not the one asked for.
- **Falcon sends**: `MultiplayerClient::handlePlay` case 73 calls `h.teleport` (which adds the relative parts in
  `GameSession::connectRemote`), then reads `h.self()` and sends `ack` (0) with id and the position/yaw/pitch, then sets
  `last_` and `positionReminder_ = 0`. **Two differences from the game found by reading this**: an *absolute* pitch is not
  clamped (`player_.pitch = player_.pitchO = pitch`, while `calculateAbsolute` clamps), and the `ROTATE_DELTA` relative flag
  (bit 8 in `Relative`'s order, which also rotates the velocity delta) is not read at all.
  The rotation-only packet (74) is handled with the clamp, and answered with a `Rot` packet back, as the game does.
- **Passes when**: no alert and the player's `Pos` in the answer is near 60,60 (the teleport landed). The interesting failure
  is a `Simulation`/`OffsetHandler` alert at the teleport tick, or a correction (a second `player_position`) shortly after.

### pearl — throw an ender pearl

- **Vanilla sends**: `use_item` (67: hand, sequence, yaw, pitch) on the press and `player_action` RELEASE_USE_ITEM (41,
  action 5) on the release. The pearl is the server's entity; when it lands the server teleports the player with
  `player_position` and the client acks as above.
- **Grim reads**: `Post`/`TransactionOrder` (`misc`) and `PacketOrder*` for use and release, `Simulation` for the teleport
  that follows (it is a setback-like jump, not movement), `BadPackets` for the sequence numbers.
- **Falcon sends**: `GameSession::interact` → `remote_->sendUseItem(player_.yaw, player_.pitch, offHand)` once per press
  (`usingRemote_` latch) and `sendAction(5)` on release; the pearl's flight is drawn from the server's entity and its position
  corrections, the teleport is handled as the teleport row. The item is put in slot 0 by the harness (`/item replace entity`),
  not by `--give`, so nothing creative-ish happens.
- **Passes when**: no alert and the player moved (x or z more than 3).

### wind charge — a wind charge aimed down

- **Vanilla sends**: use_item + RELEASE_USE_ITEM like the pearl; then nothing: the burst is the server's, and the velocity it
  gives the player comes back as `set_entity_motion` (103).
- **Grim reads**: `KnockbackHandler` and `ExplosionHandler` (`velocity`: the client must follow the velocity it was given,
  within the tolerance), then `Simulation`/`NoFall` as the player falls.
- **Falcon sends**: the same use packets; `h.velocity` puts vx/vy/vz on the player from 103 and the client integrates them.
  Nothing is sent back for the velocity itself; the movement packets carry its consequences.
- **Passes when**: no alert and the player's y is above 1.5 (the wind jump happened). `KnockbackHandler` alerts are the ones
  to look for: they mean Falcon's y did not follow the server's velocity.

### chat — type a chat line

- **Vanilla sends**: `chat` (9: message, timestamp, salt, signature, last-seen update) once the chat session is known, or the
  same without a signature when it is not; the server answers with player chat; `chat_ack` (6) every 64 signed messages.
- **Grim reads**: `ChatA`–`ChatD` (rate and content), and the server itself fails ("chat validation failed") when a signed
  message does not validate.
- **Falcon sends**: `sendChat` (9) with a signature when `chatSessionSent_ && haveChatKeys_` (session update 10 is sent once
  the play phase begins), otherwise the unsigned fields; `lastSeen_` is the game's tracker and `chat_ack` (6) goes out past
  the threshold. The harness opens the chat (T = 84), types, and presses Enter (257).
- **Passes when**: the server log shows `Tester: hello falcon` (or `<Tester>`) and no validation failure.

### place_break — place a block and break it

- **Vanilla sends**: `use_item_on` (66: hand, block pos, face, cursor x/y/z as floats, inside-block flag, world-border flag,
  sequence) and `player_action` (41) START_DESTROY_BLOCK (0) / STOP_DESTROY_BLOCK (2) with a sequence that goes up with every
  action, plus `punch` (46, a swing) around them. The server acknowledges block changes (`block_changed_ack`) and resends the
  blocks the client got wrong.
- **Grim reads**: `scaffolding` (`PositionPlace`, `RotationPlace`, `FarPlace`, `InvalidPlaceFace`), `breaking` (`FastBreak`,
  `InvalidBreak`, `PositionBreakA/B`, `NoSwingBreak`, `RotationBreak`), `MultiActions*` if two actions land in one tick.
- **Falcon sends**: `sendUseItemOn` (66) and `sendDig` (41, actions 0/1/2) from `GameSession::digSurvival`/`interact`, each with
  `++sequence_`, and `sendSwing` (46) on the swing. The click's cursor coordinates are the eye ray's hit point relative to the
  block (floats), as the game's `BlockHitResult`.
- **Passes when**: no alert (the harness aims down with `/rotate` before the clicks, so the block under the player is hit).

### inventory — open and close the inventory

- **Vanilla sends**: nothing at all for opening the player's own inventory; clicks are `container_click` (18: container id 0,
  state id, slot, button, click type, changed slots and the carried stack as `HashedStack`s) and closing sends
  `container_close` (19).
- **Grim reads**: `PacketOrderA`–`PacketOrderP` (a click before the menu is open, a state id from the future), `BadPackets` for
  the slot numbers. The server logs `Player {} interacted with invalid menu {}` at debug level when it disagrees and resends
  the menu; it does not kick.
- **Falcon sends**: nothing for opening/closing the player's menu except the click (`inventoryMenu_->onClicked` →
  `sendContainerClick(0, ...)`) and `sendContainerClose(0)` on close. Its `HashedStack` has **no component hashes**
  (`writeHashedStack` writes 0 added and 0 removed components), which is legal but lets a click on a stack with components be
  answered with a resync.
- **Passes when**: no alert and no "interacted with invalid menu" in the row's server lines.

### mace — fall onto a zombie with a mace (optional)

- **Vanilla sends**: `attack` (1) on the click, and the position while falling. The smash's damage is the server's.
- **Grim reads**: `combat` (`Reach`, `Hitboxes`), `Simulation` (the fall and the sudden stop), `MultiActions*` for a second
  action in the same tick.
- **Falcon sends**: `sendAttack` (1) once per click (`entityUnderCrosshair` decides the target from its own box test), `punch`
  (46) for the swing. The mace's smash sound/first-person effect is local (`game_session_blocks.cpp`), not a packet.
- **Passes when**: no alert. This row needs the fall's timing tuned in phase 1 (the harness aims 80° down and drops the player
  onto a NoAI zombie; whether the click lands before the ground does is the unknown).

### elytra — glide from 40 blocks up (optional)

- **Vanilla sends**: `player_command` START_FALL_FLYING (42, action 6) when the wings open in the air, then the gliding
  position each tick.
- **Grim reads**: `elytra` (`ElytraA`–`ElytraI`: the glide is a simulation of its own), `Simulation` for the first ticks,
  `NoSlow`.
- **Falcon sends**: `sendFallFlying` in the tick `player_.startedGliding` is set (`player_movement.cpp`: a second jump in the
  air with an elytra on), then the position from its own glide (`player.cpp`: the `fallFlying` branch of `aiStep`)
- **Passes when**: no alert. The Elytra checks are the least likely to be perfectly matched: the glide physics is the game's
  formula, but so far it has only been compared by eye.

### riptide — riptide a trident in the rain (optional)

- **Vanilla sends**: `use_item` and the release, like every use; the launch is `set_entity_motion` from the server.
- **Grim reads**: `KnockbackHandler`/`ExplosionHandler` (`velocity`), then `Simulation`/`Elytra` if the trident launches into a
  glide.
- **Falcon sends**: the use packets and then the velocity as in the wind charge row; the riptide's spin is local.
- **Passes when**: no alert and the player moved. Rain is set with `/weather rain 9999` because a superflat world has no water.

### boat — board a boat and paddle (optional)

- **Vanilla sends**: `paddle_boat` (35: two booleans) while a paddle is in the water and the rider's `Rot` (32) every tick —
  the rider's *position* is the vehicle's and is never sent. The boat's own movement is the **server's** (it sends
  `move_vehicle`, 58), and whether the client also sends `move_vehicle` (34) for a boat is the question this row answers.
- **Grim reads**: `vehicle` (`VehicleA`–`VehicleF`), `VehicleTimer`, `Simulation` with the player as a passenger
  (`ServerGamePacketListenerImpl.handlePlayerPositionChange` ignores a passenger's position and forces the player to its
  current one, so nothing the client says about a rider's position matters).
- **Falcon sends**: `GameSession::tickRiding` simulates the boat itself (`BoatBody::tick`, a port of `AbstractBoat`) and sends
  `sendMoveVehicle` (34) **every tick while steering**, plus `sendPaddleBoat` (35); `MultiplayerClient::handlePlay` case 58
  (`h.moveVehicle`, the server's own boat position) also answers with `sendMoveVehicle` of its own. That is more than the
  vanilla client is believed to send (vanilla: server-authoritative boat, client sends paddle + rot); if Grim's Vehicle checks
  see the client claiming a boat position the server disagrees with, they will flag. **This is the row most likely to fail.**
- **Passes when**: no alert and the boat's and the player's positions both moved in the answer.

### minecart — ride a minecart on a rail (optional)

- **Vanilla sends**: as a passenger: `Rot` every tick, no position, no move_vehicle (the cart has no controls).
- **Grim reads**: `VehicleTimer`, `Simulation` with a passenger; `BadPacketsQ`/`Y` for a passenger that sends movement.
- **Falcon sends**: the same `Rot`-only path (`sendRemoteTick(input, riding = true, nullptr)`).
- **Passes when**: no alert. The cart does not move on its own here unless it is pushed; the row checks the passenger state,
  not the ride.

### damage — a zombie hits the player (optional)

- **Vanilla sends**: nothing for being hit; the knockback comes back as `set_entity_motion` (103) and the client's own
  movement shows its effect.
- **Grim reads**: `KnockbackHandler` (the client must take the velocity it was given), `Simulation`, `NoFall`.
- **Falcon sends**: `h.velocity` sets the player's velocity from 103; the movement packets then carry the result. The hurt
  animation and the view tilt are local (`h.health` compares the new health with the old).
- **Passes when**: no alert and the health is below 20.

### container — open a chest and move an item (optional)

- **Vanilla sends**: `container_click` (18) with the **open container's** id and state id, the changed slots and the carried
  stack as `HashedStack`s; `container_close` (19) when the window closes.
- **Grim reads**: `PacketOrderA`–`P` for a click outside an open window, a state id that is not the menu's, or a slot that does
  not exist; the server resends the menu and logs at debug.
- **Falcon sends**: `h.openContainer` makes a `RemoteMenu`, and its clicks go out through `sendContainerClick(id, ...)` with the
  last state id the server sent for that container (`containerStates_`); the hashed stacks have no component hashes, as in the
  inventory row. A window Falcon cannot show is closed at once (`sendContainerClose`).
- **Passes when**: no alert and no "invalid menu" line. The harness's `--click` at 320,200 is inside the chest window at 640×360
  with GUI scale 2; that coordinate needs checking in phase 1.

### creative_fly — double-tap jump and fly (optional, expected to fail today)

- **Vanilla sends**: `player_abilities` (the `ServerboundPlayerAbilitiesPacket`, flying bit) on the toggle, and then movement
  with the flying speed.
- **Grim reads**: `FlightA` (`flight`), `Simulation` against the server's abilities, and the server itself kicks a player that
  flies without the ability ("Flying is not enabled", `tickPlayer` / `getMaximumFlyingTicks`).
- **Falcon sends**: **nothing**. `Player::toggleFlying` changes `player_.flying` locally, and there is no
  `ServerboundPlayerAbilitiesPacket` anywhere in `src/net`. In creative a jump-jump therefore flies the client and not the
  server. This row exists to prove the gap and to check the fix later.
- **Passes when**: it will fail until the packet is written; the failure text is the finding.

## What phase 1 changed in the client, and which row shows it

Found by running the matrix, not by reading it (the lab's own two mistakes are in `README.md`):

1. **The body was not ticked until the terrain was on screen.** `GameSession::update` returned before `tickPlayer` while the
   loading screen was up, and `sendRemoteTick` sent nothing until `player_loaded`. A player the server put in the air (a logout
   in mid-air, a teleport up) was therefore a body hanging still for as long as the load took, and the server kicks that after 80
   ticks off the ground (`getMaximumFlyingTicks`; "Flying is not enabled"). The body is now ticked and its position sent from the
   login teleport on, as the game's own client does; the server ignores movement until the load ack, and the fall is done by then.
   Row: **join** with `allow-flight=false` (a fresh join lands at y = 1 with no kick; a join at y = 9 falls and lands).
2. **The chunk stream stalls after the one chunk the player stands in** (open). The server sends `level_chunk_with_light` for the
   player's own chunk and then nothing: no `chunk_batch_start`, no more chunks, for as long as the client is on and whatever the
   client does, so the client never holds more than one chunk, the loading screen waits out its 30 s
   (`LevelLoadTracker.CLIENT_WAIT_TIMEOUT_MS`) in every multiplayer row, and `player_loaded` is never sent. Tried and no help:
   sending the play phase's `ServerboundClientInformationPacket` (id 14, now sent right after the login packet);
   `view-distance=10` on the server; the same without GrimAC loaded. One scratch build also sent `player_loaded` from the first
   tick, which does make the server take the client's movement at once (it counts for `hasClientLoaded`) but still sends only one
   chunk. What that means for the rows: the server takes movement from its own 3-second load timeout, so the movement rows do
   move the player on the server, but the client's own world is one chunk wide, so its body walks out of it and falls.
3. **No `ServerboundPlayerAbilitiesPacket`.** Every change of the local flying state now sends one (id 40, one byte, bit 2), and the
   server's own abilities packet does not bounce back as an echo. Row: **creative_fly** ("the server does not have the player
   flying" was the failure it proved, `abilities {..., flying:1b, ...}` is the pass).
4. **The teleport was not `PositionMoveRotation.calculateAbsolute`.** The absolute pitch was not clamped, `Relative.ROTATE_DELTA`
   (bit 256) was not read, and the motion the packet carries is only a delta where its bit says so. All three now follow the
   server's own rule (`net::resolveTeleport`, unit-tested in `falcon_net_tests`). Row: **teleport** (the ack and the movement
   after it), and the maths by test.
5. **The sprint bit of `player_input` followed the toggle latch, not the sprint.** In toggle-sprint the key can be latched on
   while the player has stopped, and the two disagree for as long as that lasts (Grim compares the input with the sprint state).
   The bit is `player_.sprinting` now. Row: **sprint**.
6. **The server's `move_vehicle` was echoed back.** The client answered the server's own vehicle position with a `move_vehicle` of
   its own, a second one in the same tick as the one the tick sends. It answers with nothing now. Row: **boat**.
7. **A stall on a server dropped ticks.** `kMaxRemoteTicksPerFrame` was 2 where the game's own limit is 10, so after a slow frame
   the client ran slower than the server (a pearl or a knockback then lands wrong and is corrected). It catches up like the game
   now; every tick still ends with `client_tick_end`, which is what the server's one-position-a-tick count is reset by. Row:
   **stop** (an idle client is still idle; the catch-up is not a burst of position packets within one server tick).

What was **not** changed, and why:

- **`HashedStack` still carries no component hashes** (`writeHashedStack`): it sends the item, the count, and zero added and zero
  removed components. That is legal, but a click on a stack with components (damage, an enchantment, a custom name) cannot be
  validated by the server, which answers with a resync of the slot. Vanilla sends the real hashes, which are a 32-bit hash of each
  component's encoded form; writing those means carrying the component registry and its hash order. The cost of not doing it is a
  resync, not a flag. Rows: **inventory**, **container** (both pass without it).
- **The 30 s read timeout** (`MultiplayerClient::pump`) is the same 30 s the game's own connection uses, and a server's keep-alive
  is 15 s, so a healthy connection never reaches it. Left alone.
- **`sendRotation` for the rotation-only packet (74)** still goes out as the packet is read, not at the tick. It carries no
  position, so the server's one-position-a-tick kick cannot fire from it, and nothing in Grim reads it as a timer.
- **The rider's seat** is worked out from the vehicle's *server* position plus the passenger attachment point (the game's own
  `Entity.positionRider`), not from a local table of the server's seat.



These are from reading `src/net/multiplayer_client.cpp`, `src/game/game_session_remote.cpp`, `src/game/game_session_player.cpp`
and `src/world/player.cpp` in this phase; none of them has been run against the server yet (the client was owned by another
agent). Ordered by how likely each is to cost an alert on a real server.

1. **A creative-mode flight with no `player_abilities` packet** (`Player::toggleFlying`; no sender in `src/net`). The server
   does not know the player flies: "Flying is not enabled" kick, or `FlightA`. Definite difference, will be visible in the
   `creative_fly` row.
2. **Boat movement is sent by the client.** `GameSession::tickRiding` runs `BoatBody::tick` locally and sends
   `move_vehicle` (34) every tick while steering (and again from the server's own `move_vehicle` handler). If vanilla sends no
   `move_vehicle` for a boat (the boat is server-side), every tick is a claim Grim's `Vehicle*` checks compare with the server's
   motion. Also `MultiplayerClient::handlePlay` case 58 echoes the server's position back as a client `move_vehicle`, which can
   only add another packet per correction.
3. **The absolute pitch of a teleport is not clamped.** `handlePlay` case 73 → `h.teleport` sets `player_.pitch = pitch` for an
   absolute teleport; `PositionMoveRotation.calculateAbsolute` clamps to `[-90, 90]` whatever the flags (the rotation-only
   packet 74 *is* clamped). A `/tp` with a pitch beyond the range, or a plugin's teleport, leaves Falcon looking past straight
   up/down, and the ack reports that pitch back. Grim's `AimModulo360` and the server's own movement handling read it.
4. **The `ROTATE_DELTA` relative flag is not implemented.** `h.teleport` reads bits 1–128 (positions, angles, velocity) but
   `Relative` also has `ROTATE_DELTA`, which rotates the *velocity* by the angle the teleport changed (`calculateAbsolute`).
   A teleport that both moves and turns the player will give Falcon a velocity in the wrong direction.
5. **The teleport is applied at once, in the packet pump, not at the start of the next tick.** Vanilla queues the position
   (`ClientPacketListener`'s pending teleport) and applies it in the player's tick, so its ack and its first movement after it
   are in tick order. Falcon's ack goes out the moment the packet is read, before the tick; the server accepts that (the ack
   is not a tick packet), but the *next* movement packet of the same frame is computed from the new position without the tick
   having run the collision pass, so a teleport into a wall differs from the game by a tick of collision resolution.
6. **The tick rate falls below 20 after a slow frame.** `tickPlayer` uses `kMaxRemoteTicksPerFrame = 2` and throws the rest of
   the accumulator away, so under ~15 FPS the client runs slower than the server. Grim's Timer only flags *fast* clients, so
   this is not a ban, but a pearl, a knockback or a wind charge lands in the wrong place locally, and the correction that
   follows is an extra `player_position`. The vanilla client never drops ticks (it catches up, up to its 10-tick limit).
7. **The rider's position is a local table.** `MultiplayerClient::tickPlayers` puts a passenger on `kMountSeats` /
   `BoatBody::seat` and subtracts 0.6 itself, where the game takes the passenger's position from the server. While riding
   nothing but `Rot` is sent, so Grim cannot see it — but the camera and every local prediction of where the player will
   dismount are Falcon's own.
8. **`HashedStack` without component hashes** (`writeHashedStack`): legal on the wire, but a click on a stack with components
   (damage, enchantments, a custom name) cannot be validated by the server and is answered with a resync, which a server with a
   packet-order check may log. Vanilla sends the real hashes.
9. **`sendSprint` sends the command but the input byte is separate.** Vanilla couples them in the same tick; Falcon sends
   `sprint` when `player_.sprinting` changed and `input` when the input byte changed, and both before the movement, so the
   order is right — but in toggle-sprint mode `input.sprint` follows the latch while `player_.sprinting` can stay true with the
   latch off, which is the state Grim's `SprintB` looks at.
10. **`sendRotation` from the rotation-only packet (74) goes out immediately**, outside the tick and outside `client_tick_end`.
    It carries no position, so the server's `receivedPositionThisTick` kick cannot fire from it; but it is a movement packet
    the vanilla client may instead send at the end of its tick, and a very fast sequence of `/rotate` commands could produce
    more than one `Rot` between two tick ends. Nothing in Grim clearly flags this; keep it in mind for the `Aim`/`Timer` rows.
11. **The 30-second read timeout is Falcon's own** (`MultiplayerClient::pump`), shorter than the server's keep-alive of 30 s in
    paper-global defaults; a client frozen for 30 s leaves the server rather than being kicked. Fine for a test, a difference
    for a player (vanilla waits longer).
12. **The brand is `falcon`**, which is not in Grim's ignored list: `ClientBrand` tells operators, it does not punish. A server
    plugin that blacklists unknown brands would; note it, do not "fix" it to say vanilla.

What the reading did **not** find a difference in: the movement threshold (`> 4.0E-8`), the 20-tick reminder, the flags byte
(`onGround` 1, `horizontalCollision` 2), the input byte's bits (1/2/4/8/16/32/64, the game's `Input` flags), the ack's fields
(id, x, y, z, yRot, xRot), the use/release packet pair, the sprint command's action numbers, and the order of the packets
inside a tick (input, sprint, held slot, fall flying, movement, then `client_tick_end`).

## Phase 1: the rows as they stand (2026-12-12)

Measured with `run-matrix.ps1` against Paper 26.3 + Grim 2.3.75, a fresh player per row, `allow-flight=false`:

| row | result | what proved it |
|---|---|---|
| join | PASS | 0 alerts, no history growth; a join in mid-air falls and lands instead of being kicked for flying |
| walk, sprint, sneak, stop, jump, step | PASS | 0 alerts, no history growth. **Caveat:** while the loading screen is stuck (finding 2 above) the client takes no keys, so these rows show that nothing is flagged, not that the movement is the game's |
| fall | PASS | health 19.5 from 8 blocks — and it should be 15: only part of the fall is counted, because the server drops the movement it gets before it counts the client as loaded. Unexplained, open |
| teleport | PASS | the player ended at x 60.5 after `tp Tester 60 1 60 90 0`: the ack and the position after it are right |
| pearl | PASS | (weak) the position moved, but with the loading screen stuck the throw itself was never exercised |
| wind_charge | FAIL | no knockback: `set_entity_motion` arrives, the jump does not happen (0 alerts) |
| chat, place_break, inventory | PASS | the server's own lines (the chat text, the block change) and no "invalid menu" / no alert |
| boat | PASS | 0 alerts with `move_vehicle` sent and the echo removed (weak: the row cannot steer while the loading screen is stuck) |
| damage | FAIL | the zombie killed the player (health 0). The knockback itself produced no alert |
| container | PASS | 0 alerts, no "interacted with invalid menu" |
| creative_fly | FAIL | the server's copy still says `flying: 0b`. With the loading screen stuck the double-tap jump never reaches the body, so the abilities packet could not be exercised — this row is the one that will prove it once finding 2 is fixed |
| mace, elytra, riptide, minecart | not run | they need aiming, a mob and a fall timer that have never been tuned |

What holds all of this back is finding 2: the client's world is one chunk wide for the whole row, so most of the input-driven rows
cannot do what they are named after. Fix that, then re-run the whole matrix before believing any of the movement rows.
