#!/usr/bin/env python3
"""Standard-library validation for HydraNative's checked-in source/metadata."""
from __future__ import annotations
import argparse
import csv
import json
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]

def fail(message: str) -> None:
    print(f"FAIL: {message}")
    raise SystemExit(1)

def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--metadata-json", type=pathlib.Path,
                        help="Optional full metadata dump; defaults to the bundled verification snapshot.")
    args = parser.parse_args()
    metadata_path = args.metadata_json or (ROOT / "metadata/metadata_validation.json")
    if not metadata_path.is_file():
        fail(f"metadata validation file not found: {metadata_path}")

    catalog = (ROOT / "src/ModuleCatalog.cpp").read_text(encoding="utf-8")
    module_rows = re.findall(r'\{"([^\"]+)", "([^\"]+)", (true|false), (true|false), "([^\"]*)"\}', catalog)
    if len(module_rows) != 68:
        fail(f"expected 68 native modules in native catalog, found {len(module_rows)}")
    routine_rows = re.findall(r'\{"([A-Za-z0-9_]+)", (true|false), (true|false), "([^\"]*)"\}', catalog)
    if len(routine_rows) != 13:
        fail(f"expected 13 routine catalog entries, found {len(routine_rows)}")

    inventory = list(csv.DictReader((ROOT / "metadata/module_inventory.csv").open(encoding="utf-8-sig", newline="")))
    active = [r for r in inventory if r.get("source_registration") == "Active"]
    if len(active) != 68:
        fail(f"source module inventory expected 68 active/native-extension modules, found {len(active)}")
    inventory_by_name = {r["module"]: r for r in active}
    for row in module_rows:
        category, name, _enabled_by_default, implemented, note = row
        record = inventory_by_name.get(name)
        if not record:
            fail(f"module catalog entry missing from source inventory: {name}")
        expected_status = "Native handler implemented" if implemented == "true" else "Not ported"
        if record.get("native_port_status") != expected_status or record.get("notes") != note:
            fail(f"module inventory differs from C++ catalog: {name}")
    routine_inventory = list(csv.DictReader((ROOT / "metadata/routine_inventory.csv").open(encoding="utf-8-sig", newline="")))
    if len(routine_inventory) != 13:
        fail(f"source routine inventory expected 13 routines, found {len(routine_inventory)}")

    manifest = (ROOT / "metadata/HydraMethodManifest.hpp").read_text(encoding="utf-8")
    entries = re.findall(r'\{"([^\"]+)", "([^\"]+)", "([^\"]*)", "([^\"]+)", "([^\"]+)", (0x[0-9A-Fa-f]+)u, (\d+)u\}', manifest)
    if len(entries) != 93:
        fail(f"expected 93 Harmony method declaration records, found {len(entries)}")
    tokens = {int(row[5], 16) for row in entries}
    if len(tokens) != 83:
        fail(f"expected 83 unique method tokens, found {len(tokens)}")

    # Check every declaration resolves to exactly one type/method in the supplied metadata summary.
    metadata = json.loads(metadata_path.read_text(encoding="utf-8"))
    by_type = {}
    for typ in metadata:
        by_type[(typ.get("image"), typ.get("namespace", ""), typ.get("name"))] = typ
    for source, image, ns, type_name, method_name, token, parameter_count in entries:
        typ = by_type.get((image, ns, type_name))
        if not typ:
            fail(f"metadata type missing: {image}:{ns}.{type_name}")
        matches = [m for m in typ.get("methods", []) if m.get("name") == method_name and
                   m.get("token") == int(token, 16) and m.get("parameterCount") == int(parameter_count)]
        if len(matches) != 1:
            fail(f"metadata method mismatch: {type_name}::{method_name} token {token}")

    # Validate the hand-generated RPC/SystemTypes ordinals against the ordered enum fields
    # in the supplied global-metadata dump. Enum members are contiguous in this build.
    rpc_header = (ROOT / "metadata/RpcCalls.hpp").read_text(encoding="utf-8")
    enum_specs = (("RpcCall", "RpcCalls"), ("SystemType", "SystemTypes"))
    for cpp_enum, managed_enum in enum_specs:
        match = re.search(r'enum class ' + cpp_enum + r' : std::uint8_t \{(.*?)\};', rpc_header, re.S)
        if not match:
            fail(f"enum declaration missing: {cpp_enum}")
        generated = {name: int(value) for name, value in re.findall(r'([A-Za-z0-9_]+)\s*=\s*(\d+)', match.group(1))}
        matches = [t for t in metadata if t.get("name") == managed_enum]
        if len(matches) != 1:
            fail(f"expected one metadata enum {managed_enum}, found {len(matches)}")
        fields = [f for f in matches[0].get("fields", []) if f != "value__"]
        expected = {name: index for index, name in enumerate(fields)}
        if generated != expected:
            fail(f"{cpp_enum} ordinal map differs from metadata field order")

    # Validate all additional runtime lookup targets (hook, optional hook,
    # event hook, and invoked method) against exact image/type/name/arity.
    extra_path = ROOT / "metadata/native_extra_hooks.csv"
    extra_rows = list(csv.DictReader(extra_path.open(encoding="utf-8-sig", newline="")))
    if not extra_rows:
        fail("native_extra_hooks.csv is empty")
    resolved_extra = 0
    for row in extra_rows:
        typ = by_type.get((row["image"], row["namespace"], row["type"]))
        if not typ:
            fail(f"additional metadata type missing: {row['image']}:{row['namespace']}.{row['type']}")
        candidates = [m for m in typ.get("methods", [])
                      if m.get("name") == row["method"] and
                      m.get("parameterCount") == int(row["parameter_count"])]
        if len(candidates) != 1:
            fail(f"additional method mismatch: {row['type']}::{row['method']}({row['parameter_count']})")
        if row.get("metadata_token"):
            if candidates[0].get("token") != int(row["metadata_token"], 16):
                fail(f"additional metadata token mismatch: {row['type']}::{row['method']}")
        resolved_extra += 1

    rpc_inventory = list(csv.DictReader((ROOT / "metadata/rpc_validation_inventory.csv").open(encoding="utf-8-sig", newline="")))
    expected_rpc = {"AddVote", "CheckName", "ClimbLadder", "CloseDoorsOfType", "CompleteTask", "EnterVent",
                    "Exiled", "ExitVent", "PlayAnimation", "ReportDeadBody", "SetColor", "SetLevel",
                    "SetName", "SetScanner", "SetStartCounter", "SnapTo", "UpdateSystem", "UsePlatform"}
    actual_rpc = {row.get("rpc_check") for row in rpc_inventory}
    if actual_rpc != expected_rpc or len(rpc_inventory) != 18:
        fail("RPC validation inventory must contain exactly the 18 source RPC check families")
    if any(row.get("coverage") not in {"Implemented", "Partial"} for row in rpc_inventory):
        fail("RPC validation inventory contains an unknown coverage status")

    # The native Players UI uses the ordinary game Votekick API; it must never
    # gain a direct-ban or host-authority bypass.
    required_actions = {
        ("PlayerControl", "get_Data", "0", "0x60022cb"),
        ("NetworkedPlayerInfo", "get_PlayerName", "0", "0x6001120"),
        ("VoteBanSystem", "CmdAddVote", "1", "0x6001457"),
        ("LobbyBehaviour", "RpcExtendLobbyTimer", "0", "0x6001fc0"),
        ("InnerNetClient", "KickPlayer", "2", "0x6003c49"),
        ("InnerNetClient", "get_IsGamePublic", "0", "0x6003c2c"),
        ("GameManager", "get_GameHasStarted", "0", "0x60011a4"),
        ("PlayerControl", "RpcMurderPlayer", "2", "0x6002352"),
    }
    present_actions = {(r["type"], r["method"], r["parameter_count"], r.get("metadata_token", "").lower())
                       for r in extra_rows}
    if not required_actions.issubset(present_actions):
        fail("player action methods are not all registered in native_extra_hooks.csv")
    hooks_source = (ROOT / "src/FeatureHooks.cpp").read_text(encoding="utf-8")
    vote_body = re.search(r'void FeatureHooks::ProcessNormalVotekick\(\) \{(.*?)\n\}', hooks_source, re.S)
    if not vote_body or "CmdAddVote" not in vote_body.group(1) or "IsOnlineGame()" not in vote_body.group(1) or "IsInLobby()" not in vote_body.group(1):
        fail("normal Votekick action is missing its source-derived game call or lobby guard")
    if "IsHost()" in vote_body.group(1) or "BanPlayer" in vote_body.group(1) or "KickPlayer" in vote_body.group(1):
        fail("normal Votekick action must not bypass host authority or directly remove players")
    host_kick_body = re.search(r'void FeatureHooks::ProcessHostKick\(\) \{(.*?)\n\}', hooks_source, re.S)
    if not host_kick_body:
        fail("host Kick/Ban handler is missing")
    host_kick_code = host_kick_body.group(1)
    for required in ("IsOnlineGame()", "IsInLobby()", "RefreshPlayerChoices()", "GetPlayerChoices()",
                     "target == players.end()", "CanBan", "GetValueField", "KickPlayer"):
        if required not in host_kick_code:
            fail(f"host Kick/Ban handler is missing safety/permission check: {required}")
    if "clientId == ownId" not in host_kick_code:
        fail("host Kick/Ban handler must reject self-targeting")
    extension_body = re.search(r'void FeatureHooks::ProcessLobbyTimerExtension\(\) \{(.*?)\n\}', hooks_source, re.S)
    if not extension_body or "IsHost()" not in extension_body.group(1) or "RpcExtendLobbyTimer" not in extension_body.group(1):
        fail("host-only lobby timer extension action is missing its permission guard")
    menu_source = (ROOT / "src/NativeMenu.cpp").read_text(encoding="utf-8")
    if "Submit vote" not in menu_source or "Normal in-game votekick" not in menu_source or "QueueNormalVotekick" not in menu_source:
        fail("native Players UI is missing its normal Votekick control")
    if 'L"Kick (host)"' not in menu_source or 'L"Ban (host)"' not in menu_source or "QueueHostKick" not in menu_source:
        fail("native Players UI is missing the host-authorized Kick/Ban controls")
    murder_body = re.search(r'void FeatureHooks::ProcessMurderRequest\(\) \{(.*?)\n\}', hooks_source, re.S)
    if not murder_body:
        fail("Murder handler is missing")
    murder_code = murder_body.group(1)
    for required in ("IsOnlineGame()", "IsPrivateOrLocalGame()", "privateOrLocal", "get_GameHasStarted", "MeetingHud", "RpcMurderPlayer", "CmdCheckMurder", "IsHost()", "IsVanillaAnticheatPresent()"):
        if required not in murder_code:
            fail(f"Murder handler is missing required guard/source path: {required}")
    if "!localIsImpostor" not in murder_code or "if (!privateOrLocal)" not in murder_code or '"CmdCheckMurder"' not in murder_code:
        fail("Public-lobby Murder must require the actual Impostor role and use the normal CmdCheckMurder path")
    if "server authorization" not in murder_code or "CmdCheckMurder" not in murder_code:
        fail("Public-lobby Murder must explicitly preserve server authority")
    vent_body = re.search(r'float __fastcall FeatureHooks::VentCanUse\(.*?\) \{(.*?)\n\}', hooks_source, re.S)
    if not vent_body or "CanVent" not in vent_body.group(1) or "fn(self, playerData, canUse, couldUse, method)" not in vent_body.group(1):
        fail("VentAsCrewmate hook must delegate original vent checks")
    for needle in ('add("HudManager", "Update"', 'add("ShipStatus", "RpcUpdateSystem"', 'add("KillButton", "DoClick"'):
        if needle not in hooks_source:
            fail("crewmate HUD support hook missing from the hook table: " + needle)
    if '"KillButton", "DoClick", fn(&KillButtonDoClick), &originalKillButtonDoClick_, "NoKillChecks", "", 0, -1, nullptr, true' not in hooks_source:
        fail("KillButton.DoClick must be hooked class-only (an inherited ActionButton hook would swallow every button click)")
    hud_body = re.search(r'void FeatureHooks::ApplyHudOverrides\(.*?\) \{(.*?)\n\}', hooks_source, re.S)
    if not hud_body or "ShowHudButton" not in hud_body.group(1) or "IsPrivateOrLocalGame()" in hud_body.group(1):
        fail("NoKillChecks HUD visibility must not be restricted to private / local lobbies")
    kill_body = re.search(r'bool FeatureHooks::DoCrewmateKill\(\) \{(.*?)\n\}', hooks_source, re.S)
    if not kill_body or "IsVanillaAnticheatPresent()" not in kill_body.group(1) or "RpcMurderPlayer" not in kill_body.group(1):
        fail("NoKillChecks must use the normal RPC path and respect vanilla server authority")
    if "CmdCheckMurder" in kill_body.group(1):
        fail("NoKillChecks must not submit a non-host crewmate request through CmdCheckMurder")
    process_sab = re.search(r'void FeatureHooks::ProcessSabotageRequest\(\) \{(.*?)\n\}', hooks_source, re.S)
    if not process_sab or "MapSabotageTarget" not in process_sab.group(1) or "std::int32_t system32" not in process_sab.group(1):
        fail("sabotage requests must be applied directly and pass SystemTypes as an int32, not a single byte")
    role_body = re.search(r'void FeatureHooks::ApplyLocalRole\(.*?\) \{(.*?)\n\}', hooks_source, re.S)
    if not role_body or "IsPrivateOrLocalGame()" not in role_body.group(1):
        fail("local role changes must be limited to practice / local / private games")
    if "Murder selected player" not in menu_source or "QueueMurderRequest" not in menu_source or "MB_YESNO" not in menu_source or "actual Impostor" not in menu_source:
        fail("native Players UI is missing the confirmed, role-gated Murder action")
    vent_row = next((row for row in module_rows if row[1] == "VentAsCrewmate"), None)
    if not vent_row or vent_row[3] != "true":
        fail("VentAsCrewmate must be marked as a native module handler")

    # Radar/replay are read-only, in-memory visuals. They must not inherit a blanket
    # host/private-room gate; capture is enabled wherever local player transforms exist.
    for feature in ("Radar", "Replay"):
        row = next((r for r in module_rows if r[1] == feature), None)
        if not row or row[3] != "true":
            fail(f"{feature} must be registered as a native handler")
    if "SetPrivateOrLocalSession(privateOrLocal)" not in hooks_source or 'if (state_->IsEnabled("Replay")) state_->RecordReplayFrame(GetTickCount64())' not in hooks_source or 'else state_->ClearReplayFrames();' not in hooks_source:
        fail("replay capture must run whenever enabled and clear its history when disabled")
    if "const bool allowLocalTelemetry = (localPlayer != nullptr);" not in hooks_source or "allowLocalTelemetry && ReadWorldPosition" not in hooks_source:
        fail("radar position capture must depend on a live local player, not room privacy or host status")
    if 'const bool enabled = radarEnabled || state_->IsEnabled("Replay") || showTime;' not in menu_source or "WS_EX_TRANSPARENT" not in menu_source:
        fail("radar/replay overlay must be click-through and independent of private-room status")
    if 'state_->SetMeetingActive(MeetingActive());' not in hooks_source or 'state_->IsEnabled("HideRadarDuringMeetings") && state_->IsMeetingActive()' not in menu_source:
        fail("HideRadarDuringMeetings must track active meeting state and hide only the radar layer")
    hide_radar_row = next((r for r in module_rows if r[1] == "HideRadarDuringMeetings"), None)
    if not hide_radar_row or hide_radar_row[3] != "true":
        fail("HideRadarDuringMeetings must be registered as an implemented native module")
    for feature in ("RadarShowGhosts", "RadarDrawPlayerIcons"):
        row = next((r for r in module_rows if r[1] == feature), None)
        if not row or row[3] != "true":
            fail(f"{feature} must be registered as an implemented native module")
    if 'player.isDead && !state_->IsEnabled("RadarShowGhosts")' not in menu_source:
        fail("RadarShowGhosts must filter ghost markers using the local player snapshot")
    if 'state_->IsEnabled("RadarDrawPlayerIcons")' not in menu_source:
        fail("RadarDrawPlayerIcons must switch radar markers to player IDs")
    for feature in ("ClearReplayAfterMeeting", "ReplayDrawPlayerIcons"):
        row = next((r for r in module_rows if r[1] == feature), None)
        if not row or row[3] != "true":
            fail(f"{feature} must be registered as an implemented native module")
    feature_header = (ROOT / "include/HydraFeatures.hpp").read_text(encoding="utf-8")
    if "SetClearReplayAfterMeeting" not in feature_header or "previous && !value && clearReplayAfterMeeting_.load()" not in feature_header:
        fail("ClearReplayAfterMeeting must clear replay history on the meeting-end transition")
    if 'state_->SetClearReplayAfterMeeting(state_->IsEnabled("ClearReplayAfterMeeting"));' not in hooks_source:
        fail("ClearReplayAfterMeeting state must be synchronized on the Unity thread")
    if 'if (state_->IsEnabled("ReplayDrawPlayerIcons") && !frames.empty())' not in menu_source or "player.playerId" not in menu_source:
        fail("ReplayDrawPlayerIcons must render markers from the latest recorded replay frame")
    for feature in ("ReplayLast15Seconds", "ShowTime"):
        row = next((r for r in module_rows if r[1] == feature), None)
        if not row or row[3] != "true":
            fail(f"{feature} must be registered as an implemented native module")
    if 'state_->IsEnabled("ReplayLast15Seconds")' not in menu_source or "15000" not in menu_source:
        fail("ReplayLast15Seconds must filter rendered trails to a fifteen-second window")
    if 'state_->IsEnabled("ShowTime")' not in menu_source or "GetLocalTime(&localTime)" not in menu_source:
        fail("ShowTime must render the local system clock")
    state_source = (ROOT / "src/FeatureState.cpp").read_text(encoding="utf-8")
    if "RecordReplayFrame(GetTickCount64())" not in hooks_source or "timestampMs - replayFrames_.back().timestampMs < 200" not in state_source:
        fail("replay capture must be bounded to a maximum of five frames per second")
    for source_path in list(ROOT.rglob("*.cpp")) + list(ROOT.rglob("*.hpp")):
        source_text = source_path.read_text(encoding="utf-8", errors="replace")
        for forbidden_api in ("URLDownloadToFile", "WinHttpOpen", "InternetOpen", "WSAStartup", "CreateRemoteThread", "WriteProcessMemory", "ShellExecuteW", "CreateProcessW", "RegSetValueExW"):
            if forbidden_api in source_text:
                fail(f"unexpected download/network/exec/persistence API {forbidden_api} in {source_path.relative_to(ROOT)}")

    # Validate the offline bot watchlist: source snapshot format is PUID + friend code.
    botinfo = ROOT / "botinfo.txt"
    if not botinfo.is_file():
        fail("botinfo.txt was not included in the project")
    bot_rows = []
    for line in botinfo.read_text(encoding="utf-8-sig").splitlines():
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        cols = line.split("\t")
        if len(cols) < 2 or not re.fullmatch(r"[0-9a-fA-F]{32}", cols[0]):
            fail(f"malformed botinfo.txt record: {line[:100]}")
        if not re.fullmatch(r"[^\s#]+#[0-9]{4}", cols[1]):
            fail(f"malformed friend code in botinfo.txt: {cols[1]}")
        bot_rows.append((cols[0].lower(), cols[1].lower()))
    if len(bot_rows) != 1631 or len({r[0] for r in bot_rows}) != len(bot_rows):
        fail(f"botinfo.txt expected 1631 unique PUID records, found {len(bot_rows)}")
    if len({r[1] for r in bot_rows}) != len(bot_rows):
        fail("botinfo.txt contains duplicate friend codes in the supplied snapshot")
    networked_player_info = [t for t in metadata if t.get("image") == "Assembly-CSharp.dll" and t.get("name") == "NetworkedPlayerInfo"]
    if len(networked_player_info) != 1 or not {"Puid", "FriendCode"}.issubset(set(networked_player_info[0].get("fields", []))):
        fail("NetworkedPlayerInfo Puid/FriendCode fields were not verified in the supplied metadata")
    bot_source = (ROOT / "src/BotWatchlist.cpp").read_text(encoding="utf-8")
    if "ValidPuid" not in bot_source or "ValidFriendCode" not in bot_source or "MoveFileExW" not in bot_source:
        fail("bot watchlist parser validation or atomic persistence is missing")
    bot_hooks = re.search(r"void FeatureHooks::ProcessWatchlistModeration\(\) \{(.*?)\n\}", hooks_source, re.S)
    if not bot_hooks or "IsHost()" not in bot_hooks.group(1) or "CanBan" not in bot_hooks.group(1) or "KickPlayer" not in bot_hooks.group(1) or "QueueNormalVotekick" not in bot_hooks.group(1):
        fail("watchlist moderation must use host-authorized normal bans and non-host normal votekicks")
    if 'GetObjectField(data, "Puid")' not in hooks_source or 'GetObjectField(data, "FriendCode")' not in hooks_source:
        fail("live player PUID/FriendCode fields are not used for watchlist matching")
    if "AddBotInfoFromMenu" not in menu_source or "ModerateSelectedWatchlistedPlayer" not in menu_source or "Reload list" not in menu_source:
        fail("native menu is missing add/reload/moderate watchlist controls")

    project = (ROOT / "HydraNative.vcxproj").read_text(encoding="utf-8")
    for source in re.findall(r'<ClCompile Include="([^"]+)"', project):
        if not (ROOT / source.replace("\\", "/")).is_file():
            fail(f"project source file missing: {source}")
    if 'include\\BotWatchlist.hpp' not in project or 'botinfo.txt' not in project or 'CopyToOutputDirectory' not in project:
        fail("project file does not include/copy the bot watchlist code/data")
    for forbidden in ("PackageReference", "vcpkg.json", "MinHook", "BepInEx", "HarmonyLib"):
        if forbidden in project:
            fail(f"external/runtime dependency unexpectedly referenced by project: {forbidden}")


    # --- regression checks for bugs found in the manual audit ---------------------------------
    hooks_src = (ROOT / "src/FeatureHooks.cpp").read_text(encoding="utf-8")
    runtime_src = (ROOT / "src/HydraRuntime.cpp").read_text(encoding="utf-8")
    if "api_.field_set_value(instance, field, &value)" in runtime_src:
        fail("SetObjectField must pass the object reference itself, not the address of a local")
    if "runtime_->Invoke(bloop, nullptr" in hooks_src:
        fail("MeetingHud.BloopAVoteIcon is an instance method and must be invoked on the meeting")
    for detour in ("PlayerControlHandleRpc", "PlayerPhysicsHandleRpc", "ShipStatusHandleRpc",
                   "CustomNetworkTransformHandleRpc", "VoteBanSystemHandleRpc"):
        start = hooks_src.index("FeatureHooks::" + detour + "(")
        if "ShouldValidateRpcFrom" not in hooks_src[start:start + 700]:
            fail(f"{detour} must skip anticheat validation in practice mode / for the local player")
    if "void FeatureHooks::SyncHooks()" not in hooks_src or "hookTable_" not in hooks_src:
        fail("hooks must be installed on demand (only while an enabled module needs them)")
    if "SetEnabled(" in hooks_src and "AnyModuleEnabled" not in hooks_src:
        fail("hook table must map every hook to the modules that use it")
    if "static void* __fastcall PlayShhhAnimation" not in (ROOT / "include/HydraFeatures.hpp").read_text(encoding="utf-8"):
        fail("ShhhBehaviour.PlayAnimation is a coroutine; its detour must forward the return value")
    for path in list((ROOT / "src").glob("*")) + list((ROOT / "include").glob("*")):
        if any(b > 127 for b in path.read_bytes()):
            fail(f"non-ASCII byte in {path.name}; MSVC may mis-decode it without /utf-8")

    enabled = sum(1 for row in module_rows if row[3] == "true")
    print(f"PASS: {len(module_rows)} active module catalog entries ({enabled} native handlers enabled)")
    routine_enabled = sum(1 for row in routine_rows if row[2] == "true")
    print(f"PASS: {len(routine_rows)} source routines catalogued ({routine_enabled} native handlers enabled)")
    print(f"PASS: {len(entries)} Harmony declarations / {len(tokens)} unique method tokens")
    print("PASS: RpcCalls and SystemTypes byte ordinals match supplied metadata field order")
    print(f"PASS: {resolved_extra} additional native hook/invocation targets resolve against metadata")
    print(f"PASS: metadata validation source: {metadata_path.name}")
    print("PASS: all 18 RPC check families have explicit native coverage notes")
    print("PASS: Visual Studio project source list is complete")
    print("PASS: no BepInEx/Harmony/MinHook/vcpkg project dependency")
    print("PASS: normal non-host Votekick uses CmdAddVote without a direct-ban bypass")
    print("PASS: lobby timer extension is guarded by host and online-lobby checks")
    print("PASS: public-lobby Murder uses the normal Impostor-only CheckMurder path; private/local permissions remain intact")
    print("PASS: VentAsCrewmate delegates the original vent range/obstruction checks")
    print(f"PASS: botinfo.txt contains {len(bot_rows)} unique PUID/friend-code entries")
    print("PASS: watchlist matching, menu add/reload, host-ban and non-host votekick paths are present")
    print("PASS: audit regressions (field setter, instance invoke, practice-mode anticheat scope, coroutine return, ASCII-only source)")
    return 0

if __name__ == "__main__":
    sys.exit(main())
