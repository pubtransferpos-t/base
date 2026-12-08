# Hydra Native security audit - feature parity branch

## Scope

Source-level review of Hydra Native production source/header files at the time this branch was created, plus the new Radar/Replay changes. This is not a malware-scanner verdict and does not substitute for compiled-binary sandbox testing.

## Existing native implementation reviewed

- No download client or HTTP/WinINet client was found in the scanned native sources.
- No process creation/shell execution, remote-process injection, credential API, or registry Run-key persistence was found.
- File I/O is used for the local INI, bounded rotating log, and explicit user-managed bot watchlist file.
- GetAsyncKeyState is used for local hotkey handling.
- LoadLibraryW("dwmapi.dll") is an optional Windows composition API lookup for dark title-bar styling.
- VirtualAlloc, VirtualProtect, and executable memory are used by Hydra's in-process x64 hook trampoline. This is high-risk systems code and needs dedicated disassembly/runtime review; it is not evidence of a remote injector.
- The native runtime resolves IL2CPP exports from the already-loaded GameAssembly.dll.

## New Radar/Replay code

- Reads current player transforms through the already-attached IL2CPP runtime on Unity's game thread.
- Stores at most 300 replay frames in process memory, sampled no faster than 5 Hz. Replay records contain only player IDs and world coordinates; they do not copy PUIDs, friend codes, names, or watchlist notes.
- Radar, Replay, and ESP draw with existing Win32 GDI APIs; all overlays are click-through.
- ESP uses Unity Camera.WorldToScreenPoint and stores screen coordinates only in the local/private player snapshot; no serialized data or remote calls are added.
- Position capture and display require the game to report Freeplay, local game, or private online session. Public sessions clear the replay buffer and do not sample player positions.
- Makes no socket, HTTP, update, telemetry, download, process-launch, persistence, or credential API calls.
- Does not serialize replay positions to disk.

## Required final checks before release

1. Run python tests/validate_project.py.
2. Build Debug and Release x64 with MSVC / Visual Studio.
3. Inspect final DLL imports with dumpbin /imports; confirm there are no unexpected network, shell, persistence, or credential imports.
4. Run the DLL in an isolated Windows VM and monitor outbound connections and child-process creation.
5. Confirm the radar/replay overlay stays hidden in public lobbies and appears only in Freeplay/local/private sessions.
6. Test the replay ring remains bounded at 300 frames and does not retain data after DLL unload.

## Limitations

The GitHub source review does not execute code, inspect every possible runtime behavior, or prove the final binary harmless. MSVC build, live game tests, import inspection and sandbox monitoring remain outstanding.
