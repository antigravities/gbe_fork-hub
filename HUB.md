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
that has `achievements`, `leaderboards`, `personas` and `webapi-tickets`.

| feature | requests |
|---|---|
| `achievements` | `POST /api/achievements/{app}/{name}` |
| `leaderboards` | `POST /api/apps/{app}/leaderboards/find`, `.../{id}/entries`, `.../{id}/score` |
| `personas` | `POST /api/personas` |
| `session-tickets` | `POST /api/apps/{app}/session-ticket`, `.../{id}/cancel` |
| `webapi-tickets` | `POST /api/apps/{app}/webapi-ticket`, `.../{id}/cancel` |
| `encrypted-tickets` | `POST /api/apps/{app}/encrypted-ticket` |
| `inventory` | see below |
| `friends` | `GET /api/friends`, `GET /api/avatars/{steamid}` |

### Tickets

Paths are under `/api/apps/{app}`. Tickets and user data are hex strings.

| request | body | reply | ISteamUser |
|---|---|---|---|
| `POST /session-ticket` | `{}` | `{"id", "ticket"}` | `GetAuthSessionTicket` |
| `POST /webapi-ticket` | `{"identity"}` | `{"id", "ticket"}` | `GetAuthTicketForWebApi` |
| `POST /session-ticket/{id}/cancel`, `POST /webapi-ticket/{id}/cancel` | `{}` | | `CancelAuthTicket` |
| `POST /encrypted-ticket` | `{"userData"}` | `{"result": <EResult>, "ticket"}` | `RequestEncryptedAppTicket` |

`GetAuthSessionTicket` has to give the game its ticket right away, so the game waits for that request, 5 seconds at most.
After that, or if the hub has no ticket, it gets an emulated one. Only the game's own user gets real session tickets,
not a game server it hosts.

Steam only makes about one encrypted ticket a minute for a game. The emulator waits 100 seconds for that reply, so the hub
can try again instead of passing on `LimitExceeded`.

### Friends

`GET /api/friends` returns the account's friends, without open requests or blocked accounts:

`{"friends": [{"steamId", "name", "state": <EPersonaState>, "gameId": "<game id>", "avatar": "<hash>"}]}`

`gameId` is a string because it doesn't fit in a JSON number, `"0"` = not in a game. The emulator reads the list again every
20 seconds and tells the game what changed. A hub that doesn't have the list yet must answer with an error and not with an
empty list. A game that asks for its friends before the first answer waits up to 3 seconds for it, once.

`GET /api/avatars/{steamid}` returns the account's full size picture (jpg or png), 404 if it has none. It has to work for
everyone and not only for friends, because games show pictures on leaderboards too. `me` is the account itself.

Friends found on the LAN still work and come first. Lobbies and invites with the real friends aren't supported.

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
