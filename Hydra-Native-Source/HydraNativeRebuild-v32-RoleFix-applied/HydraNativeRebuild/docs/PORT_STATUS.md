# Native port status - source audit

This report describes the current checked-in C++ source. A catalog entry marked native has a handler or bounded routine implementation in this project; it is not a claim of live-game testing or exact Harmony parity.

## Project and runtime

- Native C++17 Windows x64 DLL project; exports `ModStart` for ModLoader 2.0.
- `/MT`, Unicode, the active Visual Studio default platform toolset (`$(DefaultPlatformToolset)`); no BepInEx, Harmony, .NET, NuGet, vcpkg, MinHook, or third-party runtime DLL.
- Worker-thread startup, `UnityWndClass` hook chaining, shared `Local\ModLoaderWindow<pid>` mutex, registered start message, 100 ms game-thread timer.
- IL2CPP runtime export resolver, thread attach, class/method lookup, inherited field lookup, invoke, strings and arrays.
- Dependency-free `MethodInfo.methodPointer` replacement backend retains original pointers. This is not a full inline detour engine or Harmony replacement.
- Native Win32 F9 menu with all 13 original section/category names, module descriptions, routine controls, INI persistence and logging. It is not the original Unity Canvas UI.

## Module inventory

58 of 68 native catalog modules have handlers in this source (49 original Hydra modules plus nine Sicko-derived visual modules/controls):

AssignRoles, BanMidGame, BlockLowLevels, DisableGameEnd, DisableMeetings, DisableSporeTriggers, DisableVentClean, DisableZipline, ExtendLobbyTimer, VoteImmune, ChatLogger, AntiCrash, AntiKick, AntiOverload, BlockServerTeleports, BlockUnauthorizedUpdates, BypassDisconnectPenalty, ForceDTLS, MoveInVents, NoKillChecks, NoPhantomAnimation, NoSabotageCooldown, NoShapeshiftAnimation, UnlockSabotageButton, VentAsCrewmate, AlwaysShowTaskAnimations, Immortality, NoLadderCooldown, NoZiplineCooldown, SpeedModifier, UnlimitedMeetings, UpdateStatsFreeplay, SpoofDevice, SpoofLevel, SpoofVersion, ShowImpostors, AutoReportBodies, DisableCloseDoors, AccurateDisconnectReason, AlwaysVisibleChat, Fullbright, NoSeekerAnimation, RealtimeVotes, ShowAnonymousVotes, ShowGhostMessages, ShowGhosts, ShowProtections, SkipShhhAnimation, SpectatePlayer, Radar, RadarShowGhosts, RadarDrawPlayerIcons, Replay, HideRadarDuringMeetings, ClearReplayAfterMeeting, ReplayDrawPlayerIcons, ReplayLast15Seconds, ShowTime.

The remaining 10 modules are catalogued but unavailable in the menu. Several depend on custom Hazel packet construction, host-authority bypass, identity spoofing, other-player manipulation, or game behaviors that cannot be safely mapped to this method-pointer bridge. The catalog contains per-feature reasons.

## Kick / moderation path

- The Players menu exposes separate Kick (host), Ban (host), and Submit vote controls.
- Host Kick/Ban requests run on the game thread, require an online lobby, refresh the live player list, reject disconnected/stale selections and self-targeting, check AmongUsClient.CanBan, then call the game's ordinary InnerNetClient.KickPlayer(clientId, ban) API.
- Non-host Submit vote submits one normal VoteBanSystem.CmdAddVote(clientId) request. The game decides whether the vote threshold is met and whether the target is removed.
- A non-host forced-disconnect/anti-cheat exploit is not implemented. The UI does not describe a vote as a direct kick.

## Player moderation actions

- The Players area now refreshes a live player list from `PlayerControl.AllPlayerControls` and can submit one normal vote-kick through the source-confirmed `VoteBanSystem.CmdAddVote(clientId)` method. The original Hydra `PlayersSection` calls the same method. Non-host players may submit an ordinary vote; the game's own vote count and authority rules determine whether the player is removed. This is not a direct ban and does not bypass the host/server.
- The native menu can request the lobby timer extension through `LobbyBehaviour.RpcExtendLobbyTimer()`. It is host-only, online-lobby-only, and remains subject to the game's own server-side availability checks. Unlike the source module's automatic response to the timer-expiring RPC, this native port exposes a manual request button.


## Community bot watchlist

- `botinfo.txt` is seeded from the user-provided `augl.net/SpamBots` paste: 1,631 unique PUIDs and 1,631 unique friend codes in the supplied snapshot. The snapshot states "Updated Nov 28" and says it is not comprehensive.
- The native loader reads the file from the Among Us game folder. It parses tab-separated PUID, friend code, and optional note fields; validates identifiers; ignores comments, malformed lines, and duplicates; and matches PUID first with friend code as fallback. Display names are not used as identifiers.
- The Players control displays `[WATCHLIST MATCH]`. The F9 menu can copy the selected live player's PUID/friend code into editable fields, add/update entries, reload changes from disk, and request moderation.
- A watchlist match is only a community report/lead, not proof. No automatic ban occurs. Moderation requires an explicit confirmation and a second live-match check on the Unity thread. Hosts use the normal `InnerNetClient.CanBan` + `KickPlayer(clientId, true)` game path; non-hosts submit one ordinary `VoteBanSystem.CmdAddVote` vote. No non-host ban bypass is present.

## Routines

1 of 13 routines have native code: `AutoTriggerSpores` (Fungle-only, five-second cadence; enumerates available mushrooms and calls the local player's normal `RpcTriggerSpores` method). All other routines remain catalogued but disabled. In particular, repeated report/vote/chat/zipline/influencer RPCs and forced remote-teleport routines are not implemented.

## Defensive checks

- AntiCrash: tracks `CoStartGame`/`GameManager.StartGame` state and blocks `ReportDeadBody` before game initialization completes.
- RPC validation covers Hydra's 18 named check families (16 have source-derived checks marked implemented; `SetScanner` and `UpdateSystem` are partial): `AddVote`, `CheckName`, `ClimbLadder`, `CloseDoorsOfType`, `CompleteTask`, `EnterVent`, `Exiled`, `ExitVent`, `PlayAnimation`, `ReportDeadBody`, `SetColor`, `SetLevel`, `SetName`, `SetScanner`, `SetStartCounter`, `SnapTo`, `UpdateSystem`, and `UsePlatform`. `UpdateSystem` validates map support, player/net-id resolution, dead-player restrictions, host-only Mushroom Mixup, sabotage role/vent/map restrictions, Reactor/LifeSupp operation flags, and Electrical switch payloads; `HudOverrideSystemType` behavior is not yet reproduced. `SetScanner` does not yet reproduce the original check that the player has a MedBay scan task.
- Game-data path: `ReadyFlag` duplicate/unknown-client checks, `SceneChangeFlag` unknown-client/Tutorial rejection, `DespawnFlag` object ownership/host/spawn-type checks via the closed `allObjects` dictionary, invalid tag and message-length bounds. Rejected framed messages recycle their `MessageReader`, matching the source `DataHandler`.
- Invalid incoming messages are dropped locally and logged; this project does not claim to replace server-side validation or moderation.

## Known parity gaps

- Harmony prefixes/postfixes can chain and order; this pointer replacement backend does not reproduce the complete Harmony model. Direct/inlined call sites or generic/vtable paths may bypass MethodInfo pointer dispatch.
- The native Win32 menu is not the original Unity Canvas UI and its category/controls layout is not pixel-identical to Hydra's Unity menu.
- Some implemented modules are narrower than the original. `NoPhantomAnimation` suppresses the local appear animation but does not port the source's off-map vanish coroutine. `AlwaysShowTaskAnimations` uses the source-documented `GetVisualTasks` getter alternative, not its custom RPC writer, and may not cover optimized HnS paths. `ShowGhostMessages` omits optional bounce/audio behavior. `DisableCloseDoors` only suppresses the local close path. `SpoofDevice` supports the source's known platform values and profile fields; `SpoofVersion` uses `SpoofedVersion=0` to fall back to the runtime's current broadcast version and applies the original +25 modded-protocol modifier when selected.
- The original Unity UI, all network serializers, and all 93 Harmony behaviors are not reproduced.

## Deliberately not implemented

- Intentional lobby crash (`CrashLobby`) and mass-ban exploit (`TempBanAll`).
- Host-authority bypasses and unauthorized player-removal/kick exploits.
- Packet floods, repeated remote teleports, and other spam/disruption routines.
- Other modules that rely on those mechanisms or rewrite other players' network state are left visible as unavailable catalog items, not represented by dummy toggles.

## Validation and build status

- RPC and SystemTypes byte ordinals are generated from the ordered fields in the supplied metadata dump and checked by `tests/validate_project.py`. The validator checks 68 module entries, 13 routine entries, 93 Harmony declarations / 83 unique method tokens, all additional native hook targets, 18 RPC check mappings, Visual Studio source file paths, and the absence of external mod/runtime dependencies.
- Clang C++17 syntax-only parse passed for all project `.cpp` files with a temporary mocked Win32 header (`/tmp/winstub`).
- This environment does not provide MSVC, Visual Studio, Windows SDK/linker, or a running Among Us client. No Windows DLL build or live game test has been performed.
- The provided game archive identifies IL2CPP metadata v31 and UnityPlayer 2022.3.44f1. `Among Us.exe` and the in-game display version were not supplied.


## Crewmate vent access and Players-panel Murder

`VentAsCrewmate` is now implemented for private/local games. The native `Vent.CanUse` hook temporarily grants the local living player's `CanVent` permission only while the original game method runs, so the game's range, obstruction, cleaning, and cooldown checks remain active. The vent button is exposed only while the feature is enabled and the session passes the private/local guard; disabling the feature hides the button and exits an active vent.

The Players panel includes a confirmed `Murder selected player` action. It revalidates the selected live target, match-start state, meeting state, and player life state on the Unity game thread. In public lobbies, only the actual local Impostor role can submit the game's normal `CmdCheckMurder` request, preserving vanilla role, range, cooldown, and server-authority checks; public crewmate kills remain rejected. Private/local sessions retain the original `PlayersSection.AttemptMurder` permission branches. The advanced `NoKillChecks` HUD module remains separate from this UI action.


## Sicko-derived local visual ports

- Radar is a Win32 GDI overlay using player positions already available to the local client. It is read-only and click-through; it is available in any session where the client exposes player transforms, including public online matches.
- Replay stores a bounded in-memory history of up to 300 frames (at most five samples per second) wherever player transforms are available. Nothing is written to disk or uploaded.
- RadarShowGhosts optionally includes dead/ghost players when their transforms are locally available.
- RadarDrawPlayerIcons switches radar markers from plain dots to player-ID markers.
- HideRadarDuringMeetings hides only the radar layer during active meetings; replay capture and replay display remain independent.
- ClearReplayAfterMeeting discards the in-memory replay trail on the meeting-end transition when enabled.
- ReplayDrawPlayerIcons draws markers and player IDs at positions in the latest captured replay frame.
- ReplayLast15Seconds limits the displayed trail to the latest fifteen seconds while retaining the full rolling capture buffer.
- ShowTime adds a local system-clock readout to the overlay and does not require game or network data.
- These nine visual modules/controls reuse Hydra's runtime resolver, thread attachment, player snapshot and menu. No ImGui, Detours, networking, downloads, or added runtime libraries are introduced.
- These are native visual equivalents, not full reproductions of Sicko's map-textured radar or replay scrubber/export UI. Those presentation features remain parity gaps.
