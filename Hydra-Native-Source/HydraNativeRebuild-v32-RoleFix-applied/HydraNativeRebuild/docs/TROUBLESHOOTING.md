# Troubleshooting: finding which hook breaks something

All switches live in HydraNative.ini beside Among Us.exe. Edit it with the game closed.

## 0. Default behaviour
With every module off and Anticheat unchecked, NO hooks are installed: the game runs unpatched.
A hook appears in the log (`Hook installed: ...`) only after you enable a module that needs it, and is
removed again (`Hook removed ...`) when you turn that module off.

## 1. Turn every hook off
    [Hooks]
    Disabled=*

Start practice mode. The menu still opens (F9) and hydranative_log.txt still records a
`TaskDiagnostics:` line, but no game code is patched.
- Problem gone  -> one of the hooks causes it; go to step 2.
- Problem remains -> it is not the hooks (game version/mode/role); send the log.

## 2. Bisect
Disable half of the hooks by name (comma separated, `Type::Method`, case-insensitive), e.g.

    [Hooks]
    Disabled=PlayerControl::HandleRpc,PlayerPhysics::HandleRpc,ShipStatus::HandleRpc,InnerNetClient::HandleGameDataInner

Each skipped hook is logged as `Hook skipped by HydraNative.ini [Hooks] Disabled: ...`.
Keep halving until the problem disappears; the last group you re-enabled holds the culprit.

## 3. Read the log
- `TaskDiagnostics:` shows GameData.TotalTasks / CompletedTasks, how many tasks the local player
  has, whether the local player is an impostor, the network mode (2 = practice) and the map id.
- `Detour firing:` proves a hook is live.
- `shares native code` means a hook was refused on purpose (compiler-folded method).

## 4. Which hooks are really running? (v8)
Every detour now logs `Detour firing: <name>` the first time the game calls it. For a module that "does
nothing", look in hydranative_log.txt for, in order:
1. `Hook installed: Type::Method`      - patched in. Missing? look for `Feature hook unavailable: ... (reason)`.
2. `Detour firing: Name`               - the game really calls the patched code. Installed but never firing
   usually means the game inlined that method into its callers, so a hook cannot see it.

## 5. Log behavior (v9)
hydranative_log.txt starts fresh at every game launch (the previous launch is kept as hydranative_log.txt.old),
identical consecutive lines are collapsed, and a launch cannot write more than 512 KiB. Missing game
methods/fields are reported once as `Method lookup failed ...` / `Field not found: Class.field`; those lines
usually explain a module that does nothing.

## 6. v10 changes
- ShowGhosts / ShowGhostMessages / AutoReportBodies read `NetworkedPlayerInfo.IsDead` as a field (the `get_IsDead` property does not exist in this game build).
- RealtimeVotes cleanup and SpectatePlayer pick `GetComponent(Type)` by parameter type (the call was ambiguous).
- UnlockSabotageButton now works like the original: it keeps the HUD sabotage button visible and its click opens the sabotage map. NoSabotageCooldown hooks `InfectedOverlay.get_CanUseSabotage`.
- The Sabotage section's Trigger button sends `RpcUpdateSystem(Sabotage, <system>)` for real sabotage targets only.
- Murder (Players section) also works in practice mode. There is no HUD kill button: the original Hydra has none.
- Modules section has a Find box that searches every category.

## 7. Crewmate vent / sabotage / kill (v14)
Root causes found in v13 and fixed:
- The menu's Trigger sabotage had been changed from a direct system update (worked) to the vanilla
  `RpcUpdateSystem(Sabotage, <target>)` message, which the game rejects for non-impostors and on cooldown.
  Sabotages are applied directly again (the original Hydra's `Sabotage.SabotageSystem` approach), from the menu,
  from the HUD button's map, and with NoSabotageCooldown.
- `SystemTypes` (a 4-byte enum) was passed as a pointer to a single byte; it is now an int32.
- HUD buttons were forced from a 100 ms timer. The game re-evaluates them every frame, so they are now applied right
  after `HudManager.Update` (hooked while one of VentAsCrewmate / UnlockSabotageButton / NoKillChecks is on), using the
  game's `ToggleVisible` and the role flags `CanVent` / `CanUseKillButton`, and undone when the module is switched off.
- `KillButton.DoClick` / `SabotageButton.DoClick` are hooked only if the class declares them itself; an inherited
  `ActionButton.DoClick` hook would swallow the clicks of every action button.
- Vent and role-changing features remain limited to practice, local and private games. NoKillChecks displays the crewmate kill HUD in any lobby, but the server still enforces murder authority: public vanilla servers reject non-host crewmate kills. The Players-panel Murder action now supports public matches only for the actual Impostor, through the game's normal `CmdCheckMurder` request; it does not authorize crewmate kills.
- New Roles section: Apply role (local) gives the real Impostor kill/vent/sabotage buttons.

Log lines to look for (turn the module on first):
- `Capability probe: ...` one line listing which game members exist (RoleBehaviour.CanVent, CanUseKillButton,
  KillButton.DoClick declared, MapOptions.Modes.Sabotage value, ...). A `NO` here names the missing piece.
- `Detour firing: HudManager::Update` proves the per-frame hook is live; `Detour firing: SabotageButton::DoClick` /
  `KillButton::DoClick` prove a button click reached the mod.
- `Map sabotage applied directly (system N, amount M)` / `Sabotage action sent (system N, amount M)`.
- `Role changed to <role>`.

## 8. v17
- Crewmate hotkeys: Q kill, V vent, X sabotage (game window focused, chat closed).
- HudManager is taken from the Update detour (the static Instance reads null); vents come from ShipStatus.get_AllVents.

## 9. v18
- Vent range read from get_UsableDistance (fallback 0.75). NoKillChecks zeroes PlayerControl.killTimer every frame.
- Sabotage section: Fix all sabotages / Unlock all doors buttons; hotkey Z does both (needs UnlockSabotageButton on).

## 10. v20
- New: Immortality (fake vent 50, blocks own vent ops), VoteImmune (host only, votes against you become Skip), ShowImpostors (orange names; replaces AutoExposeImpostors).

## 10. v25
- Vent: SetButtons(true) every frame while inside a vent; Left/Right/Up arrow keys call Vent.ClickLeft/ClickRight/ClickCenter.
