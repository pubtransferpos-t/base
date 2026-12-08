# Manual audit notes

Bugs found by reading every source file, and what was done about each.

| # | Where | Problem | Fix |
|---|-------|---------|-----|
| 1 | HydraRuntime.cpp `SetObjectField` | Passed `&value` to `il2cpp_field_set_value`; for reference-type fields the object itself is expected, so a stack address was stored in a game object (memory corruption when SpoofDevice was on). | Pass the object reference. |
| 2 | FeatureHooks.cpp `RenderOneRealtimeVote` | `MeetingHud.BloopAVoteIcon` is an instance method but was invoked with no instance, so RealtimeVotes could never work. | Invoke on the meeting object. |
| 3 | FeatureHooks.cpp RPC detours | Anticheat validation ran in practice (FreePlay) mode and on the local player's own messages; a wrongly rejected message is silently dropped. | New `ShouldValidateRpcFrom()`: skipped in FreePlay and for the local player. |
| 4 | FeatureHooks.cpp `PlayShhhAnimation` | Void detour for a coroutine-returning method; the return value was lost. | Detour now returns and forwards `void*`. |
| 5 | FeatureHooks.cpp `ApplySpectatePlayer` | Re-targeted the game camera at startup and on every new game even with SpectatePlayer off. | Does nothing unless the module is, or was, active. |
| 6 | FeatureHooks.cpp `PerformVentOp` | Compared full 64-bit registers for a 32-bit enum argument (upper bits are undefined in the x64 ABI). | Compare the low 32 bits. |
| 7 | HydraRuntime.cpp hooks | Pointer swapping never intercepted IL2CPP's direct calls. | Real inline detours with relocated prologues (see X64Hook.hpp). |
| 8 | Hook install | Compiler-folded identical methods share one function; hooking one hooks all. | Refuse to hook code shared with other methods. |
| 9 | Source encoding | Non-ASCII dashes/quotes mis-decoded by MSVC without /utf-8. | ASCII-only source + `/utf-8`. |
| 10 | Logger | hydranative_log.txt grew without limit across sessions. | Rotated to `.old` past 1 MiB at startup. |
| 11 | Hook policy | Every hook was installed at startup even with all modules off, so the mod changed game behavior (practice mode ended up with no tasks). | Hooks are installed only while a module that uses them is enabled and removed when it is turned off (`SyncHooks`, `hookTable_`). Anticheat validation became its own opt-in switch (General section / `[Settings] Anticheat=1`). |
| 12 | Fullbright | `SetFullbright(false)` forced the shadow layer on every 100 ms. | Only applied when the setting changes. |
| 13 | Sabotage (v13 regression) | Trigger sabotage was changed to the vanilla Sabotage message that hosts reject for non-impostors. | Direct system update restored (MapSabotageTarget). |
| 14 | RpcUpdateSystem call | SystemTypes enum passed as a pointer to one byte. | Passed as int32. |
| 15 | HUD buttons | Forced from a 100 ms timer; the game re-evaluates them every frame. | HudManager.Update hook + ToggleVisible + role flags. |
| 16 | KillButton hook | Lookup could resolve to inherited ActionButton.DoClick and hook every action button. | Class-only lookup. |
| 17 | Vent button | v13 hid the impostor/engineer vent button every tick when CanVent was unreadable. | Only acts on buttons it switched on itself. |
