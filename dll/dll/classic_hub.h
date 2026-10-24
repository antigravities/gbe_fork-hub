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

namespace classic_hub {

void achievement_unlocked(uint32_t appid, const std::string &name);

// true when the game was started by the classic launcher (hub url + key in the environment)
bool active();

// POSTs json to the hub on a background thread, then calls done(ok, http_status, response_body) on that thread.
// ok means a 2xx came back. Callers must lock whatever they touch inside done.
void post_async(const std::string &path, const std::string &json_body,
                std::function<void(bool ok, long status, const std::string &body)> done);

}

#endif // __INCLUDED_CLASSIC_HUB_H__
