/* steam hub bridge (classic-steam-hub on the win7 classic box, GameNative on android)
 *
 * Whatever starts the game passes the hub address and key in the environment (GBE_CLASSIC_HUB_URL /
 * GBE_CLASSIC_HUB_KEY). Some steam calls are then forwarded to the hub, which makes them on the real Steam account.
 * Everything is sent from a background thread so the game never waits on the network. Without those variables this
 * does nothing.
 */

#ifndef __INCLUDED_CLASSIC_HUB_H__
#define __INCLUDED_CLASSIC_HUB_H__

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace classic_hub {

void achievement_unlocked(uint32_t appid, const std::string &name);

// true when the game was started by the classic launcher (hub url + key in the environment)
bool active();

// the real steam account's persona, passed in by the launcher; empty / 0 when not available.
// used instead of gbe's configured account name / steamid / avatar.
std::string persona_name();
uint64_t persona_steamid();
std::string persona_avatar_path(); // local image file (jpg) the launcher downloaded from the hub

// true when the launcher wants games to think that steam is in big picture mode: some only ask for steam's keyboard then
bool big_picture();

// --- what the hub can do ---
//
// There is more than one hub (classic-steam-hub, the server inside GameNative) and they don't all have everything, so
// the hub is asked once per process (GET /api/capabilities -> {"features": [...]}). Whatever it doesn't have keeps
// using the normal emulation. A hub without that endpoint is an older classic-steam-hub, see legacy_features.
namespace feature {
    constexpr const char achievements[]      = "achievements";
    constexpr const char leaderboards[]      = "leaderboards";
    constexpr const char personas[]          = "personas";
    constexpr const char session_tickets[]   = "session-tickets";
    constexpr const char webapi_tickets[]    = "webapi-tickets";
    constexpr const char encrypted_tickets[] = "encrypted-tickets";
    constexpr const char inventory[]         = "inventory";
    constexpr const char friends[]           = "friends";
    constexpr const char user_stats[]        = "user-stats";      // stats and achievements of other players
    constexpr const char current_players[]   = "current-players"; // how many people play the game right now
    constexpr const char rich_presence[]     = "rich-presence";   // the account's, and its friends'
    constexpr const char steam_levels[]      = "steam-levels";
    constexpr const char nicknames[]         = "nicknames";       // the ones the account gave other players
    constexpr const char achievement_percentages[] = "achievement-percentages"; // how many players have each one
    constexpr const char global_stats[]      = "global-stats";    // stats added up over all players
    constexpr const char workshop[]          = "workshop";        // searching it, item details, and shared files by handle
    constexpr const char workshop_votes[]    = "workshop-votes";  // voting and favorites
    constexpr const char workshop_subscriptions[] = "workshop-subscriptions"; // and the hub installs the mods
    constexpr const char keyboard[]          = "keyboard";        // it can ask the player for a text, or open a keyboard
}

enum class Support { unknown, no, yes }; // unknown = the hub couldn't be asked (yet)

// what we know right now, never touches the network
Support known_support(const std::string &feature);

// asks the hub in the background so known_support has an answer early
void prefetch_support();

struct Reply {
    Support support = Support::unknown; // of the feature the call belongs to; the call is only sent when this is yes
    long status = 0;                    // http status, 0 when the hub couldn't be reached or the call wasn't sent
    std::string body{};
    bool ok() const { return status >= 200 && status < 300; }
};

// Sends a request on a background thread, then calls done(reply) on that thread. GET when method is "GET", else POST.
// Never retries: some calls use up items. Callers must lock whatever they touch inside done.
void request_async(const std::string &feature, const std::string &method, const std::string &path,
                   const std::string &json_body, long timeout_secs, std::function<void(const Reply &reply)> done);

// POSTs json to the hub on a background thread, then calls done(ok, http_status, response_body) on that thread.
// ok means a 2xx came back. Callers must lock whatever they touch inside done.
void post_async(const std::string &feature, const std::string &path, const std::string &json_body,
                std::function<void(bool ok, long status, const std::string &body)> done);

// --- tickets of the real account ---

std::string to_hex(const void *data, size_t size);

// false when it isn't valid hex
bool from_hex(const std::string &hex, std::vector<uint8_t> &out);

struct Ticket {
    uint32_t id = 0;              // the hub's, to cancel it
    std::vector<uint8_t> data{};  // empty = no ticket
};

// reads a {"id", "ticket"} reply, no ticket if it isn't one
Ticket parse_ticket(const Reply &reply);

// Asks for a GetAuthSessionTicket ticket and waits for it, a few seconds at most: the game wants the bytes right away.
// Don't call it with the global lock held if that can be avoided. No ticket when the hub has none to give.
Ticket session_ticket(uint32_t appid);

// tells the hub the game is done with a ticket. feature is session_tickets or webapi_tickets.
void cancel_ticket(const std::string &feature, uint32_t appid, uint32_t id);

// --- persona names of real steam accounts (shared by everything that needs "who is this steamid") ---

// remembers a name learned from the hub (e.g. on a leaderboard row). A newer name replaces it.
void remember_name(uint64_t steamid, const std::string &name);

// the name if we know it, else nullptr. The pointer stays valid for the life of the process.
const char *known_name(uint64_t steamid);

// asks the hub for the names of ids we don't know yet (background thread). done(ids_that_got_a_name) runs on that
// thread once the hub answered; it isn't called if nothing new arrived. Ids already being looked up aren't re-asked.
void request_names(const std::vector<uint64_t> &steamids, std::function<void(const std::vector<uint64_t> &)> done);

}

#endif // __INCLUDED_CLASSIC_HUB_H__
