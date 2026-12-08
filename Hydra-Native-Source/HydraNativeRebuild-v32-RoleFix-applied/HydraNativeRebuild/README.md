# Hydra Native 2.3 - ModLoader 2.0

This is a dependency-free native C++17 Windows x64 project that uses the custom ModLoader 2.0 `ModStart` ABI. It does not use BepInEx, Harmony, .NET, NuGet, vcpkg, MinHook, or any third-party runtime DLL. It uses Windows APIs and IL2CPP exports already provided by the running Among Us `GameAssembly.dll`.

## Build

1. Extract the project folder.
2. Open `HydraNative.sln` in Visual Studio 2022.
3. Select **Release | x64**.
4. Build the `HydraNative` project.
5. Copy `x64\Release\HydraNative.dll` into the game's `mods` folder beside the existing `version.dll` loader.
6. Start Among Us. The mod writes `hydranative_log.txt` and `HydraNative.ini` beside `Among Us.exe`.
7. Press **F9** to show/hide the native configuration window, styled after NameMod's own menu.

Project settings: C++17, Unicode, `/MT`. The project uses `$(DefaultPlatformToolset)` so Visual Studio selects the C++ toolset already installed with your IDE instead of requiring v143 specifically. `User32.lib` and `Gdi32.lib` are the only explicit import libraries (the latter for the native menu's Segoe UI font); other OS APIs are linked through the normal Windows toolchain defaults.

## Runtime architecture

- `ModStart` pins the DLL and starts initialization on a worker thread.
- The mod locates `UnityWndClass` and chains the window procedure while holding the same `Local\ModLoaderWindow<pid>` mutex used by the supplied NameMod.
- A registered window message starts a 100 ms timer; callbacks execute on Unity's window thread.
- IL2CPP exports are resolved from `GameAssembly.dll` and the game thread is attached before invoking managed methods.
- Harmony method metadata tokens and the `RpcCalls`/`SystemTypes` enum ordinals were resolved from the uploaded metadata v31 archive. `metadata/HydraMethodManifest.hpp` contains the original 93 patch declarations; `metadata/native_extra_hooks.csv` records additional native hook/invocation targets.
- The internal hook backend swaps `MethodInfo.methodPointer` under `VirtualProtect` and `InterlockedCompareExchangePointer`, retaining the original pointer for each hook.

## Current feature coverage

See `docs/PORT_STATUS.md`, `docs/BUILD_VALIDATION.md`, and the module notes in `src/ModuleCatalog.cpp`. 58 of 68 native catalog modules and 1 of 13 routines currently have native handler code. The nine Sicko-derived visual modules/controls are Radar, Radar Ghosts, Radar Player Icons, bounded in-memory Replay, Hide Radar During Meetings, Clear Replay After Meeting, Replay Player Icons, Replay Last 15 Seconds, and Show Time. Radar and Replay are read-only client-side visuals and are available in any session where the local game client exposes player transforms; they are not gated on host status or private-room status. Radar can optionally include locally available ghost positions and draw player-ID markers. Replay can clear its in-memory history after meetings, display a fifteen-second trail window, and optionally draw player markers from the latest recorded frame. Show Time adds a local clock readout. The Players area offers a normal game votekick action and a confirmed Murder action. In public lobbies, the Murder action is available only when the local player is actually the Impostor and submits through the game's normal `CmdCheckMurder` path, retaining vanilla role, range, cooldown, and server checks. Private/local sessions retain the original PlayersSection permission branches (host RPC; otherwise normal `CmdCheckMurder` on vanilla anti-cheat servers only for impostors; normal murder RPC on servers without the vanilla anti-cheat). `VentAsCrewmate` is also ported for private/local games and preserves the original vent range/obstruction checks. The role/vent/sabotage behavior changes retain their individual game-compatibility checks; this is not a blanket private-lobby restriction on client-side visuals, local diagnostics, or UI features. `UnlockSabotageButton`/`NoSabotageCooldown` add a Players-panel action that calls `ShipStatus.RpcUpdateSystem` directly; unlike Murder/VentAsCrewmate, it is not restricted to private lobbies. The Host area includes a manual host-only lobby-extension request through `LobbyBehaviour.RpcExtendLobbyTimer`. This is a substantial source-derived native rebuild, not full parity with the original C# project. Items without a native handler are disabled in the menu rather than exposed as empty toggles.

AntiCrash is included. The RPC validation layer maps all 18 source-listed check families; the `SetScanner` and `UpdateSystem` parity gaps are documented in `docs/PORT_STATUS.md` and `metadata/rpc_validation_inventory.csv`. The game-data path includes ReadyFlag, SceneChangeFlag, and DespawnFlag checks, bounded message parsing, and reader recycling.

The menu is a Win32-native configuration window with the original category names; it is not the original Unity Canvas menu. SpoofDevice and SpoofVersion settings are persisted in the INI file and configurable in the menu. `NoPhantomAnimation` ports the appear-animation suppression only. `AlwaysShowTaskAnimations` uses a source-documented getter override rather than the original custom RPC writer. Some features are consequently narrower than Hydra's source behavior.


## Bot Watchlist (`botinfo.txt`)

The project includes `botinfo.txt`, seeded with the 1,631 PUID/friend-code pairs from the user-provided `https://augl.net/SpamBots` snapshot. Copy `botinfo.txt` into the Among Us game folder (beside `Among Us.exe`). The DLL reads it at startup; use **Reload list** in the F9 window after editing it outside the game.

The file format is tab-separated: `PUID<TAB>FriendCode<TAB>Optional note`. Lines beginning with `#` are comments. PUIDs are normalized case-insensitively and must be 32 hexadecimal characters. Friend codes are matched case-insensitively as a fallback when the PUID is unavailable. Display names are never used for identity matching. The in-game player list labels matches as `[WATCHLIST MATCH]`.

To add an entry, select the current player and click **Use selected player**, or enter a PUID/friend code manually, add an optional note, then click **Add / update botinfo.txt**. The write uses a temporary file and atomic replacement. You can add PUID-only or friend-code-only records; use `-` as the empty column in the text file.

A match is a community-sourced lead, **not proof** that an account is a bot. The source itself says its list is not comprehensive and may change. The mod does not auto-ban on join. You must select a marked player and click **Moderate matched player**, then confirm the identifiers. If you are the lobby host, the game-thread handler rechecks the match and `CanBan`, then calls Among Us's normal `InnerNetClient.KickPlayer(clientId, true)` path. If you are not the host, it submits one ordinary `VoteBanSystem.CmdAddVote` vote instead; the game's voting rules still apply. No non-host ban bypass is added.

## Hook limitations

The pointer-slot backend is dependency-free but is not an inline detour engine. Inlined calls, direct native call sites, and some virtual/generic dispatch paths may bypass the patched `MethodInfo.methodPointer`. It does not reproduce Harmony ordering or arbitrary multiple-mod hook chaining. Test in private Freeplay first, inspect `hydranative_log.txt`, and do not rely on this for public lobbies without runtime verification.

## Safety scope

The project includes defensive AntiCrash/RPC validation, normal host-authorized moderation, a built-in vote-kick request for non-hosts, and a host-only lobby timer extension request. It does not implement intentional lobby-crash, mass-ban, unauthorized-removal, packet-flooding, repeated remote teleport, or other forced-disruption payloads. Such entries remain visible as unavailable in the catalog with a reason.

## Validation

Run `python tests/validate_project.py`. It uses the bundled `metadata/metadata_validation.json` snapshot to check every Harmony method token, additional hook target, and RPC/SystemTypes enum ordinal. To validate against a full metadata dump instead, pass `--metadata-json path\to\all_types_methods.json`. It also checks catalog counts, project source paths, and dependency policy. The C++ source was syntax-checked with Clang and a mocked Win32 header. It has **not** been built with MSVC or tested inside Among Us because this environment has no Visual Studio/MSVC toolchain or runnable Windows game.
