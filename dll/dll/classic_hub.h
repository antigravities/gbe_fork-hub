/* classic-steam-hub bridge (win7 classic box)
 *
 * When the game was started by the classic launcher, the launcher passes the hub address and key in the
 * environment (GBE_CLASSIC_HUB_URL / GBE_CLASSIC_HUB_KEY). Achievement unlocks are then forwarded to the hub,
 * which mirrors them to the real Steam account. Everything is sent from a background thread so the game never
 * waits on the network. Without those variables this does nothing.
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

// POSTs json to the hub on a background thread, then calls done(ok, http_status, response_body) on that thread.
// ok means a 2xx came back. Callers must lock whatever they touch inside done.
void post_async(const std::string &path, const std::string &json_body,
                std::function<void(bool ok, long status, const std::string &body)> done);

// --- persona names of real steam accounts (shared by everything that needs "who is this steamid") ---

// remembers a name learned from the hub (e.g. on a leaderboard row). First name wins; returned pointers stay valid.
void remember_name(uint64_t steamid, const std::string &name);

// the name if we know it, else nullptr. The pointer stays valid for the life of the process.
const char *known_name(uint64_t steamid);

// asks the hub for the names of ids we don't know yet (background thread). done(ids_that_got_a_name) runs on that
// thread once the hub answered; it isn't called if nothing new arrived. Ids already being looked up aren't re-asked.
void request_names(const std::vector<uint64_t> &steamids, std::function<void(const std::vector<uint64_t> &)> done);

}

#endif // __INCLUDED_CLASSIC_HUB_H__
