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
#include <string>

namespace classic_hub {

void achievement_unlocked(uint32_t appid, const std::string &name);

}

#endif // __INCLUDED_CLASSIC_HUB_H__
