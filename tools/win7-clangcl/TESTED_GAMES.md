# Games tested with the win7 clang-cl build

## Peggle Deluxe (32-bit, old `Steam.dll` API) — works

Tested by antigravities on Windows 7, 2026-10-24.

Peggle doesn't use steamworks (`steam_api.dll`). It loads the pre-steamworks `Steam.dll`, so it needs gbe_fork's
`steam_old_lib` shim plus a steamclient.

Put these next to the game's exe (back up any originals first):

| file in game folder | take it from |
|---|---|
| `Steam.dll` | `release/steam_old_lib/Steam.dll` |
| `steamclient.dll` | `release/steamclient_experimental/steamclient.dll` |
| `steam_settings/steam_appid.txt` | a text file containing the game's appid (number from its Steam store url) |

Don't add a `steam_api.dll`; Peggle never loads it.

### Gotcha: use the full steamclient, not the stub

`post_build/README.steam_old_lib.md` says to use `steam_api.dll` + `steamclient.dll` "from the experimental build".
`release/experimental/x86/steamclient.dll` is a ~kernel32-only **stub** whose `CreateInterface` forwards to
`steam_api.dll`'s `SteamInternal_CreateInterface`. That returns NULL until a user is logged in
(`dll/dll.cpp`, `if (!IsUserLogIn() && !IsServerInit()) return NULL`), but `Steam.dll`'s `SteamStartup`
(`steam_old_lib/steam_old_lib.cpp`) needs `SteamClient017` *before* it can call `ConnectToGlobalUser`, which is what
logs the user in. So with the stub, the game shows:

```
Failed to startup Steam: SteamAPI_Init_Internal failed
```

`release/steamclient_experimental/steamclient.dll` is the full emu built as a steamclient. Its `CreateInterface`
(`dll/dll.cpp`) calls `create_client_interface` directly with no login check, so `SteamStartup` succeeds.

This is upstream gbe_fork behavior, not something the win7 build changed.

### Other old `Steam.dll` games

The same three files should be the starting point. gbe_fork's own docs say the `Steam.dll` shim is incomplete
("bypass initial/basic checks"), so some games may still fail. If one does, build the debug variant
(`build-emu.sh x86 lib_steam_old_debug_x86`); it writes `STEAM_OLD_LOG_*.log` next to `Steam.dll`.

## Hotline Miami (32-bit, steamworks `steam_api.dll`) — works

Tested by antigravities on Windows 7, 2026-10-24. Also confirms `generate_interfaces_x86.exe` from this build runs on win7.

The folder ships `steam_api.dll`, `Steam.dll`, `steamclient.dll` and `Steamworks.dll` (GameMaker's steam wrapper,
Dec 2012). Only `steam_api.dll` is replaced:

1. back up the original `steam_api.dll`
2. run `release/tools/generate_interfaces/generate_interfaces_x86.exe <original steam_api.dll>` (or drag the dll
   onto the exe); it writes `steam_interfaces.txt`
3. replace `steam_api.dll` with `release/regular/x86/steam_api.dll`
4. `steam_settings/steam_interfaces.txt` (from step 2) and `steam_settings/steam_appid.txt` (appid) next to it
5. leave `Steamworks.dll`, `Steam.dll` and `steamclient.dll` alone

Without `steam_interfaces.txt` the game crashes right after its setup window, in `Steamworks.dll`, with exception
`0xc0000409` (stack buffer overrun). The emu hands out the newest interface versions, the 2012 SDK code calls them
with the old vtable layout, and the stack gets corrupted. **Always generate `steam_interfaces.txt` from the original
dll** (gbe_fork's docs say the same).

The machine also needed redistributables Steam normally installs on first launch (unrelated to the emu):
- `msvcr100.dll`: Visual C++ 2010 redistributable, **x86** for 32-bit games
- `xinput1_3.dll`: DirectX End-User Runtime (June 2010)

Check the game folder for `_CommonRedist/` or `installscript.vdf` to see what a game expects.

## Cuphead (64-bit, Unity, `steam_api64.dll`) — works

Tested by antigravities on Windows 7, 2026-10-24. First confirmed 64-bit game, so the x64 build works on win7.

Same steps as Hotline Miami but with the x64 files: `generate_interfaces_x64.exe` on the original
`steam_api64.dll`, replace it in place (it lives under `Cuphead_Data/Plugins/`) with
`release/regular/x64/steam_api64.dll`, and put `steam_settings/` next to that dll.

Gotcha: the intro movie loops forever. The emu reports **all DLCs as owned by default** (`unlock_all=1`), so the game
tries to load DLC content that isn't installed. Fix with `steam_settings/configs.app.ini`:

```ini
[app::dlcs]
unlock_all=0
# list DLCs you actually own as appid=name, e.g.
# 1117850=The Delicious Last Course
```

This applies to any game that has DLC you don't have installed. See `post_build/steam_settings.EXAMPLE/configs.app.EXAMPLE.ini`.

## General steamworks setup

Replace the game's `steam_api.dll` with `release/regular/x86/steam_api.dll` (32-bit) or `steam_api64.dll` with
`release/regular/x64/steam_api64.dll` (64-bit), generate `steam_interfaces.txt` from the original dll, and put it plus
`steam_appid.txt` in `steam_settings/` next to the dll.
If the game has DLC you don't own, set `unlock_all=0` (see Cuphead).
