# Feature parity audit baseline

This is an audit snapshot, not a claim of completed feature parity. The source tree must be re-audited before every release.

## Native catalog snapshot

- Catalogued modules: 68
- Marked implemented in the native catalog: 58
- Marked not implemented: 10

### Native catalog entries not marked implemented

| Category | Module | Existing catalog note |
|---|---|---|
| Host | FlipSkeld | Not ported: depends on map asset swapping plus custom net-object despawn/spawn. |
| Host | TempBanAll | Excluded: exploits the temporary-ban/ban-point system to mass-penalize other players. |
| Misc | Whisper | Not ported: requires target-specific Hazel GameData serialization and local chat bubble lifecycle. |
| Protections | BypassShapeshiftRatelimits | Not ported: bypasses game/server shapeshift rate limits. |
| Roles | FakeShapeshiftBubble | Not ported: emits a spoofed sequence of network color/shapeshift operations. |
| Troll | Blackout | Excluded: despawns network objects to prevent other players from completing the game intro. |
| Troll | CrashLobby | Excluded: intentional lobby-crash payload. |
| Troll | DisableCameras | Not ported: forces Comms state for other players to disable their cameras. |
| Troll | DisableSabotages | Not ported: sends repeated invalid sabotage updates to interfere with normal gameplay. |
| Troll | DisableVents | Not ported: forcibly boots other players from vents. |

Some entries are deliberately excluded in the existing catalog because they disrupt other players, bypass server-side limits, or rely on destructive network behavior. Preserve those exclusions; do not convert them into features merely to inflate parity.

## SickoMenu feature families requiring source-level reconciliation

- Settings: general, spoofing, customization, keybinds
- Game: general, chat, utilities, anti-cheat, history
- Self: visuals, utilities, roles, randomizers, anti-exploit, text editor
- Radar
- Replay
- ESP
- Players: player, trolling, info
- Tasks
- Sabotage
- Doors
- Host: utilities, settings, moderation
- Debug (debug builds only)

Each family must be mapped to concrete source files, dependencies, and native equivalents. A heading in FEATURES.md is not proof that a feature is implemented or safe to port.

## Hydra C# reference

The C# README is a high-level feature and installation guide. Its feature descriptions must be expanded into a source-level inventory before parity can be assessed. Do not infer implementation details from README prose alone.

## Implementation status vocabulary

- **Present**: native implementation and UI/state wiring exist.
- **Partial**: some behavior exists but the source behavior or lifecycle is incomplete.
- **Missing**: no native implementation found.
- **Incompatible**: depends on unavailable APIs, a different runtime, or unsupported game version.
- **Excluded**: destructive, abusive, or unsafe behavior intentionally not ported.
- **Unverified**: source not yet traced or build/runtime validation not performed.

## Release gates

A feature is not **Present** until its implementation, UI/state wiring, initialization, teardown, failure handling, and relevant tests are reviewed. Build and runtime claims must cite actual build/test results.
