# Build and validation report

## Checks completed in the development environment

- `python tests/validate_project.py`: passed against the bundled metadata validation snapshot.
- `python tests/validate_project.py --metadata-json <full-dump.json>`: passed against the full metadata dump supplied with the game archive.
- Clang C++17 syntax-only parse: passed for every `src/*.cpp` translation unit using a temporary mocked Win32 header set. This checks C++ syntax and declarations, not Windows ABI correctness or linking.
- Visual Studio project XML parse: passed.
- Project/catalog consistency: module source catalog, CSV inventory, 93 Harmony declarations, 83 distinct method tokens, 16 additional native method targets, 18 RPC check inventory entries, and enum ordinals are cross-checked by the Python validator.
- Dependency inspection: no BepInEx, Harmony, .NET, NuGet, vcpkg, MinHook, or third-party runtime DLL is referenced by the Visual Studio project.

## Checks not completed

- No MSVC/Visual Studio build was run in this environment.
- No Windows DLL was linked.
- No Among Us process was launched and no hook was exercised in-game.
- Hook chaining with unrelated mods and direct/inlined IL2CPP call paths has not been runtime-verified.

## Reproduce static checks

From this folder:

```powershell
python tests\validate_project.py
```

To use a full metadata dump instead of the bundled 42-type validation subset:

```powershell
python tests\validate_project.py --metadata-json path\to\all_types_methods.json
```

Build the Windows DLL using Visual Studio 2022, `Release | x64`, then test one enabled module at a time in private Freeplay.


## Additional player actions

`tests/validate_project.py` also checks the live-player display, normal Votekick, private-lobby Murder action, crewmate vent permission, and host-only timer-extension action paths against the supplied metadata snapshot. These are source-level and metadata checks; they do not replace a live lobby test. The Murder action is additionally guarded to private online lobbies and mirrors the original host/server permission branches; `VentAsCrewmate` delegates range and obstruction checks to the original `Vent.CanUse` method.
