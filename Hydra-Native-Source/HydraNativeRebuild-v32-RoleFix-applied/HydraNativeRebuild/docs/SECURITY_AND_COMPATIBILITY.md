# Security and compatibility notes

## Defensive handlers

AntiCrash marks the game not fully loaded at `AmongUsClient.CoStartGame`, marks it loaded at `GameManager.StartGame`, and suppresses `PlayerControl.ReportDeadBody` during the initialization interval. Incoming RPC inspection preserves the `MessageReader` position before forwarding valid messages. Game-data checks reject duplicate/unknown `ReadyFlag` clients, unknown or Tutorial `SceneChangeFlag` messages, invalid tags and oversized/negative parent-message lengths.

`DespawnFlag` is checked through the closed `InnerNetClient.allObjects` dictionary indexer (`get_Item(netId)`), avoiding an open-generic `FindObjectByNetId<InnerNetObject>` invocation. The check follows the source conditions: unknown NetIds and `NetworkedPlayerInfo` despawns are allowed; local-host despawns of other objects are rejected; for vanilla-server mode, locally owned objects and non-`LobbyBehavior` objects are rejected. This lookup and ownership path is statically mapped but has not been exercised in a live game.

## Privilege and trust

A native mod DLL executes with the same Windows account privileges as Among Us. Only install DLLs built from source you trust. The loader's alphabetical DLL order does not guarantee deterministic initialization order because each mod's `ModStart` runs on its own thread.

## Hook mechanism limitations

The project replaces the `methodPointer` field at the start of an IL2CPP `MethodInfo`. This layout was inferred from the supplied runtime ABI and must be rechecked after game/runtime updates. It may not intercept direct/inlined native call paths, generic shared bodies, or virtual dispatch that bypasses the `MethodInfo` pointer. It does not reproduce Harmony prefix/postfix ordering, and two independent mods hooking the same method may not chain correctly.

## Required verification

1. Build Release x64 with Visual Studio 2022.
2. Confirm hook installation messages in `hydranative_log.txt`.
3. Run in private Freeplay first.
4. Test each enabled module independently; verify both enable and disable behavior.
5. After every Among Us update, regenerate metadata and confirm method tokens/signatures before using the DLL.


## Defensive networking implementation notes

- `metadata/RpcCalls.hpp` records the byte ordinals in the exact field order exported by the supplied `global-metadata.dat`. The project does not guess RPC ids from memory; the validation script compares the enum names and ordinals against the supplied dump.
- `InnerNetClient.HandleGameDataInner` validates ReadyFlag, SceneChangeFlag, and DespawnFlag. It restores the reader position after peeking and calls `MessageReader.Recycle` when a frame is rejected.
- Despawn lookup uses the already-closed `InnerNetClient.allObjects` dictionary by net id, avoiding open-generic invocation of `FindObjectByNetId<T>`.
- `ShipStatus.HandleRpc(UpdateSystem)` validates the player net object and system key before applying system-specific checks. The HudOverride system subtype remains a parity gap.


## Native player actions added in this revision

- The player list is read on the Unity thread from `PlayerControl.AllPlayerControls`; the menu thread only reads a copied snapshot. The selected entry stores `OwnerId` as the client ID and displays the player's name.
- The Votekick button queues a client ID and the Unity-thread tick invokes the exact metadata-resolved `VoteBanSystem.CmdAddVote(int)` method. This is the same normal in-game API used by the supplied Hydra player UI. It submits a vote only; it does not issue a direct ban, manipulate vote counts, or bypass host/server authority.
- The lobby extension button queues an action and the Unity-thread tick invokes `LobbyBehaviour.RpcExtendLobbyTimer()` only when the local client is host and an online lobby is present. The method remains subject to the game's own extension availability and server checks. The native action is manual rather than the original source's automatic timer-expiry interception.


## Bot watchlist handling

The optional `botinfo.txt` is a local user-editable community report list, not a verified identity database. Matches are shown to the user and never trigger automatic moderation. The user must confirm a matched player; hosts then call the game's ordinary host-authorized ban API, while non-hosts can only submit an ordinary votekick. The list is shipped as a convenience snapshot and should be reviewed/updated by the user; false positives are possible.
