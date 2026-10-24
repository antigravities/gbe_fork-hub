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

## Steamworks games (`steam_api.dll` / `steam_api64.dll`)

Not tested yet. Standard gbe_fork usage applies: replace the game's `steam_api.dll` with
`release/regular/x86/steam_api.dll` (32-bit games) or `steam_api64.dll` with `release/regular/x64/steam_api64.dll`
(64-bit games), and add `steam_settings/steam_appid.txt` next to it.
