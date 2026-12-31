# The hub bridge

Some Steam features only work with a real account: item drops, trading items in, real leaderboards. With a hub, the
emulator sends those calls to an HTTP server that is logged in to Steam, and hands its answers back to the game.

The code is in `dll/classic_hub.cpp`, and in the parts of `dll/` that call it (`steam_inventory.cpp`,
`steam_user_stats_leaderboard.cpp`, `steam_user_stats_achievements.cpp`, `auth.cpp`, `steam_friends.cpp`).

## Turning it on

Whatever starts the game sets these in its environment. Without the first two, nothing below happens.

| variable | |
|---|---|
| `GBE_CLASSIC_HUB_URL` | address of the hub, e.g. `http://127.0.0.1:1234` |
| `GBE_CLASSIC_HUB_KEY` | sent as the `X-Hub-Key` header with every request |
| `GBE_CLASSIC_PERSONA_NAME`, `GBE_CLASSIC_STEAMID`, `GBE_CLASSIC_AVATAR` | optional, the account's name, SteamID64 and avatar (path to a jpg) |

## What a hub serves

`GET /api/capabilities` returns `{"features": [...]}`. The emulator asks once and keeps its normal emulation for
everything that isn't listed. If the hub can't be reached, that isn't taken as "not supported". A 404 means an older hub
that has everything except `inventory`.

| feature | requests |
|---|---|
| `achievements` | `POST /api/achievements/{app}/{name}` |
| `leaderboards` | `POST /api/apps/{app}/leaderboards/find`, `.../{id}/entries`, `.../{id}/score` |
| `personas` | `POST /api/personas` |
| `webapi-tickets` | `POST /api/apps/{app}/webapi-ticket`, `.../{id}/cancel` |
| `inventory` | see below |

### Inventory

Paths are under `/api/apps/{app}/inventory`. Item ids are strings, they don't fit in a JSON number.

| request | body | ISteamInventory |
|---|---|---|
| `GET /definitions` | | `LoadItemDefinitions` |
| `GET /items` | | `GetAllItems`, `GetItemsByID` |
| `POST /drops/{generator}` | `{}` | `TriggerItemDrop` |
| `POST /exchange` | `{"generate": [{"itemDef", "quantity"}], "destroy": [{"itemId", "quantity"}]}` | `ExchangeItems` |
| `POST /consume` | `{"itemId", "quantity"}` | `ConsumeItem` |
| `POST /transfer` | `{"source", "quantity", "dest"}`, no `dest` = new stack | `TransferItemQuantity` |
| `POST /promo` | `{"itemDefs": []}`, empty = all the account is eligible for | `AddPromoItem(s)`, `GrantPromoItems` |

`/definitions` returns Steam's item definition array. The others return
`{"result": <EResult>, "items": [<Steam's item objects>], "removed": ["<item id>"]}`.

A hub must only answer 200 when Steam answered, and must never report an empty inventory when it couldn't read it: games
delete saved items over that. The emulator reports anything else to the game as a failure. It never retries inventory
calls, because some of them use up items.
