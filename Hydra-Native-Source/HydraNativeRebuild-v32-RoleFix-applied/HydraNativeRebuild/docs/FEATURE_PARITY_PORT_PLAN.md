# Feature parity port plan

Status: audit and planning baseline; this document does not claim that missing features have been ported.

## Source projects

- Hydra-Native: primary implementation and build target.
- Hydra C#: behavior and UI reference.
- SickoMenu: additional feature and architecture reference.

## Porting rules

1. Keep native Hydra's existing runtime, IL2CPP metadata resolver, hook backend, UI, and state model unless a measured incompatibility requires a change.
2. Prefer small native C++ modules with explicit ownership and teardown.
3. Keep all runtime configuration, assets, logs, and caches local.
4. Do not add runtime downloaders, remote update checks, telemetry, cloud configuration, or outbound network clients.
5. Audit each imported source file and every new dependency before integration.
6. Do not copy bundled libraries wholesale; first establish whether they are required and review their licenses and security posture.
7. Mark a feature implemented only when its UI, state, runtime behavior, cleanup, and validation are all present.
8. Do not apply blanket host/private-lobby gates. Client-side read-only features should work wherever their local data is available; server-authoritative actions must use the game’s real permission checks.

## Feature families to reconcile

- Menu/UI: layout, themes, notifications, keybinds, configuration, console.
- Player information: player list, local history, watchlists, lobby/session metadata.
- Visuals: ESP-style overlays, radar, replay visualization, zoom and camera utilities.
- Debugging: logging, profiling, runtime diagnostics.
- Gameplay helpers: task and role information, local utilities, and per-action permission-aware gameplay integrations.
- Event handling: lifecycle events, player/role changes, votes and sabotage state.
- Runtime integration: IL2CPP bindings, RPC metadata, hook lifecycle, version compatibility.

## Port status

Every feature must be reconciled against the native module catalog and both reference projects before being marked complete. Unsupported, unsafe, or incompatible behavior must be recorded with a reason rather than represented by a nonfunctional placeholder.

## Validation gates

- Project validator passes.
- Visual Studio build succeeds for the supported configuration(s).
- New modules have deterministic initialization and teardown.
- Offline runtime audit finds no new outbound network paths.
- Static security scan and manual review are completed.
- Final report lists implemented, deferred, incompatible, and unverified features separately.
