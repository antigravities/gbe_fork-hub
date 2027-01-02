/* Copyright (C) 2019 Mr Goldberg
   This file is part of the Goldberg Emulator

   The Goldberg Emulator is free software; you can redistribute it and/or
   modify it under the terms of the GNU Lesser General Public
   License as published by the Free Software Foundation; either
   version 3 of the License, or (at your option) any later version.

   The Goldberg Emulator is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
   Lesser General Public License for more details.

   You should have received a copy of the GNU Lesser General Public
   License along with the Goldberg Emulator; if not, see
   <http://www.gnu.org/licenses/>.  */

#include "dll/steam_inventory.h"
#include "dll/classic_hub.h"


bool Steam_Inventory_Requests::result_done() const
{
    return done;
}

uint32 Steam_Inventory_Requests::timestamp() const
{
    return std::chrono::duration_cast<std::chrono::duration<uint32>>(time_created.time_since_epoch()).count();
}



struct Steam_Inventory_Requests* Steam_Inventory::new_inventory_result(bool full_query, const SteamItemInstanceID_t* pInstanceIDs, uint32 unCountInstanceIDs)
{
    static SteamInventoryResult_t result;
    ++result;

    struct Steam_Inventory_Requests request;
    request.inventory_result = result;
    request.full_query = full_query;
    if (pInstanceIDs && unCountInstanceIDs) {
        request.instance_ids.reserve(unCountInstanceIDs);
        std::copy(pInstanceIDs, pInstanceIDs + unCountInstanceIDs, std::back_inserter(request.instance_ids));
    }

    request.time_created = std::chrono::system_clock::now();
    inventory_requests.push_back(request);

    return &(inventory_requests.back());
}

struct Steam_Inventory_Requests* Steam_Inventory::get_inventory_result(SteamInventoryResult_t resultHandle)
{
    auto request = std::find_if(inventory_requests.begin(), inventory_requests.end(), [&resultHandle](struct Steam_Inventory_Requests const& item) { return item.inventory_result == resultHandle; });
    if (inventory_requests.end() == request)
        return NULL;

    return &(*request);
}

void Steam_Inventory::read_items_db()
{
    std::string items_db_path = Local_Storage::get_game_settings_path() + items_user_file;
    PRINT_DEBUG("file path: %s", items_db_path.c_str());
    local_storage->load_json(items_db_path, defined_items);
}

void Steam_Inventory::read_inventory_db()
{
    // If we havn't got any inventory
    if (!local_storage->load_json_file("", items_user_file, user_items))
    {
        // Try to load a default one
        std::string items_db_path = Local_Storage::get_game_settings_path() + items_default_file;
        PRINT_DEBUG("items file path: %s", items_db_path.c_str());
        local_storage->load_json(items_db_path, user_items);
    }
}


// --- real steam inventory through the hub ---

namespace {

// steam sends the ids as strings, they don't fit in a json number
uint64 json_id(const nlohmann::json &j, const char *key)
{
    const auto &v = j.at(key);
    if (v.is_string()) return std::stoull(v.get<std::string>());
    return v.get<uint64>();
}

std::string json_text(const nlohmann::json &v)
{
    return v.is_string() ? v.get<std::string>() : v.dump();
}

Hub_Inventory_Item parse_hub_item(const nlohmann::json &j)
{
    Hub_Inventory_Item item{};
    item.details.m_itemId = json_id(j, "itemid");
    item.details.m_iDefinition = static_cast<SteamItemDef_t>(json_id(j, "itemdefid"));
    item.details.m_unQuantity = static_cast<uint16>(std::min<uint64>(json_id(j, "quantity"), 0xFFFF));

    // "state" is empty for a normal item, else words like "notrade" or "removed"
    const auto state = j.contains("state") ? json_text(j["state"]) : std::string();
    if (state.find("notrade") != std::string::npos) item.details.m_unFlags |= k_ESteamItemNoTrade;
    if (state.find("removed") != std::string::npos) item.details.m_unFlags |= k_ESteamItemRemoved;
    if (state.find("consumed") != std::string::npos) item.details.m_unFlags |= k_ESteamItemConsumed;
    if (!item.details.m_unQuantity) item.details.m_unFlags |= k_ESteamItemRemoved;

    for (auto it = j.begin(); it != j.end(); ++it) item.properties[it.key()] = json_text(it.value());
    return item;
}

// strings the way the steam client hands them out: copy what fits, always terminated, size includes the terminator
bool copy_property(const std::string &value, char *buffer, uint32 *size)
{
    if (!size) return false;
    const uint32 needed = static_cast<uint32>(value.size()) + 1;
    if (!buffer) {
        *size = needed;
        return true;
    }
    if (!*size) return false;
    const uint32 copied = std::min(needed, *size);
    memcpy(buffer, value.c_str(), copied);
    buffer[copied - 1] = '\0';
    *size = copied;
    return true;
}

} // namespace

bool Steam_Inventory::use_hub() const
{
    // unknown counts as yes: the request finds out, and falls back if the hub doesn't do inventories
    return classic_hub::known_support(classic_hub::feature::inventory) != classic_hub::Support::no
        && !settings->get_local_steam_id().BGameServerAccount();
}

void Steam_Inventory::finish_hub_request(struct Steam_Inventory_Requests &request, EResult result)
{
    request.result = result;
    request.time_created = std::chrono::system_clock::now(); // the time the snapshot is from
    request.done = true;

    if (request.full_query && result == k_EResultOK) {
        SteamInventoryFullUpdate_t data{};
        data.m_handle = request.inventory_result;
        callbacks->addCBResult(data.k_iCallback, &data, sizeof(data));
    }

    SteamInventoryResultReady_t data{};
    data.m_handle = request.inventory_result;
    data.m_result = result;
    callbacks->addCBResult(data.k_iCallback, &data, sizeof(data));
}

SteamInventoryResult_t Steam_Inventory::hub_request(const std::string &method, const std::string &path, const nlohmann::json &body,
                                                    bool full_query, std::vector<SteamItemInstanceID_t> only_ids, std::function<bool()> without_hub)
{
    auto request = new_inventory_result(full_query, only_ids.data(), static_cast<uint32>(only_ids.size()));
    request->from_hub = true;
    const auto handle = request->inventory_result;
    hub_load_definitions();

    auto alive = hub_alive;
    const auto url = "/api/apps/" + std::to_string(settings->get_local_game_id().AppID()) + "/inventory/" + path;
    // longer than the hub gives steam, so the hub gets to say what became of a call that uses up items
    classic_hub::request_async(classic_hub::feature::inventory, method, url, method == "GET" ? std::string() : body.dump(), 60,
        [this, alive, handle, without_hub](const classic_hub::Reply &reply) {
            std::lock_guard<std::recursive_mutex> lock(global_mutex);
            if (!*alive) return;

            const bool no_inventory = reply.support == classic_hub::Support::no;
            const bool done_locally = no_inventory && without_hub && without_hub();

            // An empty list means "owns nothing" and games throw away saved items over it, so anything short of a
            // complete answer from steam is reported as a failure.
            EResult result = k_EResultFail;
            std::vector<Hub_Inventory_Item> items{};
            if (reply.ok()) {
                try {
                    auto j = nlohmann::json::parse(reply.body);
                    result = static_cast<EResult>(j.at("result").get<int>());
                    for (const auto &e : j.at("items")) items.push_back(parse_hub_item(e));
                    for (const auto &e : j.value("removed", nlohmann::json::array())) {
                        const SteamItemInstanceID_t id = e.is_string() ? std::stoull(e.get<std::string>()) : e.get<uint64>();
                        auto listed = std::find_if(items.begin(), items.end(), [id](const Hub_Inventory_Item &i) { return i.details.m_itemId == id; });
                        if (listed == items.end()) {
                            Hub_Inventory_Item gone{};
                            gone.details.m_itemId = id;
                            auto known = hub_known_items.find(id);
                            if (known != hub_known_items.end()) gone.details.m_iDefinition = known->second.m_iDefinition;
                            items.push_back(gone);
                            listed = items.end() - 1;
                        }
                        listed->details.m_unQuantity = 0;
                        listed->details.m_unFlags |= k_ESteamItemRemoved;
                    }
                } catch (const std::exception &e) {
                    PRINT_DEBUG("hub: bad inventory reply: %s", e.what());
                    result = k_EResultFail;
                    items.clear();
                }
            } else if (!no_inventory && (!reply.status || reply.status >= 500)) {
                result = k_EResultServiceUnavailable;
            }
            if (result == k_EResultOK) {
                for (const auto &i : items) {
                    if (i.details.m_unFlags & k_ESteamItemRemoved) hub_known_items.erase(i.details.m_itemId);
                    else hub_known_items[i.details.m_itemId] = i.details;
                }
            }

            auto r = get_inventory_result(handle);
            if (!r) return; // the game destroyed the handle already
            if (done_locally) {
                r->from_hub = false; // RunCallbacks finishes it
                return;
            }
            if (!r->instance_ids.empty()) {
                items.erase(std::remove_if(items.begin(), items.end(), [r](const Hub_Inventory_Item &i) {
                    return std::find(r->instance_ids.begin(), r->instance_ids.end(), i.details.m_itemId) == r->instance_ids.end();
                }), items.end());
            }
            r->hub_items = std::move(items);
            finish_hub_request(*r, result);
        });
    return handle;
}

void Steam_Inventory::hub_load_definitions()
{
    if (item_definitions_loaded || hub_definitions_loading) return;
    hub_definitions_loading = true;

    auto alive = hub_alive;
    classic_hub::request_async(classic_hub::feature::inventory, "GET",
        "/api/apps/" + std::to_string(settings->get_local_game_id().AppID()) + "/inventory/definitions", "", 60,
        [this, alive](const classic_hub::Reply &reply) {
            // big (alice's desktop adventure has 800 KB), so convert it before taking the lock
            auto definitions = nlohmann::json::object();
            bool complete = false;
            if (reply.ok()) {
                try {
                    auto parsed = nlohmann::json::parse(reply.body);
                    for (auto &def : parsed) {
                        const auto id = std::to_string(json_id(def, "itemdefid"));
                        for (auto &property : def) {
                            if (!property.is_string()) property = property.dump();
                        }
                        definitions[id] = std::move(def); // some games have thousands, don't keep them twice
                    }
                    complete = true;
                } catch (const std::exception &e) {
                    PRINT_DEBUG("hub: bad item definitions: %s", e.what());
                }
            }

            std::lock_guard<std::recursive_mutex> lock(global_mutex);
            if (!*alive) return;
            hub_definitions_loading = false;
            if (reply.support == classic_hub::Support::no) {
                call_definition_update = true; // RunCallbacks loads the local ones
                return;
            }
            if (!complete || item_definitions_loaded) return; // the game asks again

            defined_items = std::move(definitions);
            item_definitions_loaded = true;
            SteamInventoryDefinitionUpdate_t data{};
            callbacks->addCBResult(data.k_iCallback, &data, sizeof(data), 0.05);
        });
}

// steam returns "name" in the user's language when the definition has a "name_<language>"
std::string Steam_Inventory::hub_localized_property(const std::string &property) const
{
    return property + "_" + settings->get_language();
}


void Steam_Inventory::run_every_runcb_cb(void *object)
{
    // PRINT_DEBUG_ENTRY();

    Steam_Inventory *obj = (Steam_Inventory *)object;
    obj->RunCallbacks();
}


Steam_Inventory::Steam_Inventory(class Settings *settings, class SteamCallResults *callback_results, class SteamCallBacks *callbacks, class RunEveryRunCB *run_every_runcb, class Local_Storage *local_storage):
    settings(settings),
    callback_results(callback_results),
    callbacks(callbacks),
    run_every_runcb(run_every_runcb),
    local_storage(local_storage),

    defined_items(nlohmann::json::object()),
    user_items(nlohmann::json::object()),

    inventory_loaded(false),
    call_definition_update(false),
    item_definitions_loaded(false)
{
    this->run_every_runcb->add(&Steam_Inventory::run_every_runcb_cb, this);
    classic_hub::prefetch_support();
}

Steam_Inventory::~Steam_Inventory()
{
    {
        std::lock_guard<std::recursive_mutex> lock(global_mutex);
        *hub_alive = false; // hub calls still in flight must not touch us
    }
    this->run_every_runcb->remove(&Steam_Inventory::run_every_runcb_cb, this);
}


// INVENTORY ASYNC RESULT MANAGEMENT
//
// Asynchronous inventory queries always output a result handle which can be used with
// GetResultStatus, GetResultItems, etc. A SteamInventoryResultReady_t callback will
// be triggered when the asynchronous result becomes ready (or fails).
//

// Find out the status of an asynchronous inventory result handle. Possible values:
//  k_EResultPending - still in progress
//  k_EResultOK - done, result ready
//  k_EResultExpired - done, result ready, maybe out of date (see DeserializeResult)
//  k_EResultInvalidParam - ERROR: invalid API call parameters
//  k_EResultServiceUnavailable - ERROR: service temporarily down, you may retry later
//  k_EResultLimitExceeded - ERROR: operation would exceed per-user inventory limits
//  k_EResultFail - ERROR: unknown / generic error
STEAM_METHOD_DESC(Find out the status of an asynchronous inventory result handle.)
EResult Steam_Inventory::GetResultStatus( SteamInventoryResult_t resultHandle )
{
    PRINT_DEBUG_ENTRY();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    struct Steam_Inventory_Requests *request = get_inventory_result(resultHandle);
    if (!request) return k_EResultInvalidParam;
    if (!request->result_done()) return k_EResultPending;
    return request->result;
}


// Copies the contents of a result set into a flat array. The specific
// contents of the result set depend on which query which was used.
STEAM_METHOD_DESC(Copies the contents of a result set into a flat array. The specific contents of the result set depend on which query which was used.)
bool Steam_Inventory::GetResultItems( SteamInventoryResult_t resultHandle,
                            STEAM_OUT_ARRAY_COUNT( punOutItemsArraySize,Output array) SteamItemDetails_t *pOutItemsArray,
                            uint32 *punOutItemsArraySize )
{
    PRINT_DEBUG_ENTRY();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    struct Steam_Inventory_Requests *request = get_inventory_result(resultHandle);
    if (!request) return false;
    if (!request->result_done()) return false;
    if (request->from_hub) {
        if (request->result != k_EResultOK || !punOutItemsArraySize) return false;
        const auto count = static_cast<uint32>(request->hub_items.size());
        if (pOutItemsArray) {
            if (*punOutItemsArraySize < count) return false; // never hand out part of a list as if it was all of it
            for (uint32 i = 0; i < count; ++i) pOutItemsArray[i] = request->hub_items[i].details;
        }
        *punOutItemsArraySize = count;
        return true;
    }
    if (!inventory_loaded) return false;

    if (pOutItemsArray != nullptr)
    {
        SteamItemDetails_t *items_array_base = pOutItemsArray;
        uint32 max_items = *punOutItemsArraySize;

        if (request->full_query) {
            // We end if we reached the end of items or the end of buffer
            for( auto i = user_items.begin(); i != user_items.end() && max_items; ++i, --max_items )
            {
                pOutItemsArray->m_itemId = std::stoi(i.key());
                try {
                    pOutItemsArray->m_iDefinition = i->value("definition", static_cast<int32>(pOutItemsArray->m_itemId));
                    pOutItemsArray->m_unQuantity = i->value("quantity", static_cast<uint16>(1));
                } catch (...) {
                    pOutItemsArray->m_iDefinition = static_cast<int32>(pOutItemsArray->m_itemId);
                    pOutItemsArray->m_unQuantity = 1;
                }
                pOutItemsArray->m_unFlags = k_ESteamItemNoTrade;
                ++pOutItemsArray;
            }
        } else {
            for (auto &itemid : request->instance_ids) {
                if (!max_items) break;
                auto it = user_items.find(std::to_string(itemid));
                if (it != user_items.end()) {
                    pOutItemsArray->m_itemId = itemid;
                    try {
                        pOutItemsArray->m_iDefinition = it->value("definition", static_cast<int32>(pOutItemsArray->m_itemId));
                        pOutItemsArray->m_unQuantity = it->value("quantity", static_cast<uint16>(1));
                    } catch (...) {
                        pOutItemsArray->m_iDefinition = static_cast<int32>(pOutItemsArray->m_itemId);
                        pOutItemsArray->m_unQuantity = 1;
                    }
                    pOutItemsArray->m_unFlags = k_ESteamItemNoTrade;
                    ++pOutItemsArray;
                    --max_items;
                }
            }
        }

        *punOutItemsArraySize = static_cast<uint32>(pOutItemsArray - items_array_base);
    }
    else if (punOutItemsArraySize != nullptr)
    {
        if (request->full_query) {
            *punOutItemsArraySize = static_cast<uint32>(user_items.size());
        } else {
            *punOutItemsArraySize = static_cast<uint32>(std::count_if(request->instance_ids.begin(), request->instance_ids.end(), [this](SteamItemInstanceID_t item_id){ return user_items.find(std::to_string(item_id)) != user_items.end();}));
        }
    }

    PRINT_DEBUG("good");
    return true;
}


// In combination with GetResultItems, you can use GetResultItemProperty to retrieve
// dynamic string properties for a given item returned in the result set.
// 
// Property names are always composed of ASCII letters, numbers, and/or underscores.
//
// Pass a NULL pointer for pchPropertyName to get a comma - separated list of available
// property names.
//
// If pchValueBuffer is NULL, *punValueBufferSize will contain the 
// suggested buffer size. Otherwise it will be the number of bytes actually copied
// to pchValueBuffer. If the results do not fit in the given buffer, partial 
// results may be copied.
bool Steam_Inventory::GetResultItemProperty( SteamInventoryResult_t resultHandle, 
                                    uint32 unItemIndex, 
                                    const char *pchPropertyName,
                                    STEAM_OUT_STRING_COUNT( punValueBufferSizeOut ) char *pchValueBuffer, uint32 *punValueBufferSizeOut )
{
    PRINT_DEBUG("%i [%u] %s", resultHandle, unItemIndex, pchPropertyName ? pchPropertyName : "(list)");
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    //TODO local items don't have properties
    struct Steam_Inventory_Requests *request = get_inventory_result(resultHandle);
    if (!request || !request->result_done() || !request->from_hub || unItemIndex >= request->hub_items.size()) return false;

    const auto &properties = request->hub_items[unItemIndex].properties;
    if (!pchPropertyName) {
        std::string names{};
        for (const auto &p : properties) names += (names.empty() ? "" : ",") + p.first;
        return copy_property(names, pchValueBuffer, punValueBufferSizeOut);
    }
    auto property = properties.find(pchPropertyName);
    if (property == properties.end()) return false;
    return copy_property(property->second, pchValueBuffer, punValueBufferSizeOut);
}


// Returns the server time at which the result was generated. Compare against
// the value of IClientUtils::GetServerRealTime() to determine age.
STEAM_METHOD_DESC(Returns Steam_Inventory::the server time at which the result was generated. Compare against the value of IClientUtils::GetServerRealTime() to determine age.)
uint32 Steam_Inventory::GetResultTimestamp( SteamInventoryResult_t resultHandle )
{
    PRINT_DEBUG_ENTRY();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    struct Steam_Inventory_Requests *request = get_inventory_result(resultHandle);
    if (!request || !request->result_done()) return 0;
    return request->timestamp();
}


// Returns true if the result belongs to the target steam ID, false if the
// result does not. This is important when using DeserializeResult, to verify
// that a remote player is not pretending to have a different user's inventory.
STEAM_METHOD_DESC(Returns true if the result belongs to the target steam ID or false if the result does not. This is important when using DeserializeResult to verify that a remote player is not pretending to have a different users inventory.)
bool Steam_Inventory::CheckResultSteamID( SteamInventoryResult_t resultHandle, CSteamID steamIDExpected )
{
    PRINT_DEBUG_TODO();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    //TODO
    return true;
}


// Destroys a result handle and frees all associated memory.
STEAM_METHOD_DESC(Destroys a result handle and frees all associated memory.)
void Steam_Inventory::DestroyResult( SteamInventoryResult_t resultHandle )
{
    PRINT_DEBUG_ENTRY();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    auto request = std::find_if(inventory_requests.begin(), inventory_requests.end(), [&resultHandle](struct Steam_Inventory_Requests const& item) { return item.inventory_result == resultHandle; });
    if (inventory_requests.end() == request)
        return;

    inventory_requests.erase(request);
}



// INVENTORY ASYNC QUERY
//

// Captures the entire state of the current user's Steam inventory.
// You must call DestroyResult on this handle when you are done with it.
// Returns false and sets *pResultHandle to zero if inventory is unavailable.
// Note: calls to this function are subject to rate limits and may return
// cached results if called too frequently. It is suggested that you call
// this function only when you are about to display the user's full inventory,
// or if you expect that the inventory may have changed.
STEAM_METHOD_DESC(Captures the entire state of the current users Steam inventory.)
bool Steam_Inventory::GetAllItems( SteamInventoryResult_t *pResultHandle )
{
    PRINT_DEBUG_ENTRY();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    if (use_hub()) {
        auto handle = hub_request("GET", "items", {}, true, {}, [] { return true; });
        if (pResultHandle) *pResultHandle = handle;
        return true;
    }
    struct Steam_Inventory_Requests* request = new_inventory_result();

    if (pResultHandle != nullptr)
        *pResultHandle = request->inventory_result;

    return true;
}



// Captures the state of a subset of the current user's Steam inventory,
// identified by an array of item instance IDs. The results from this call
// can be serialized and passed to other players to "prove" that the current
// user owns specific items, without exposing the user's entire inventory.
// For example, you could call GetItemsByID with the IDs of the user's
// currently equipped cosmetic items and serialize this to a buffer, and
// then transmit this buffer to other players upon joining a game.
STEAM_METHOD_DESC(Captures the state of a subset of the current users Steam inventory identified by an array of item instance IDs.)
bool Steam_Inventory::GetItemsByID( SteamInventoryResult_t *pResultHandle, STEAM_ARRAY_COUNT( unCountInstanceIDs ) const SteamItemInstanceID_t *pInstanceIDs, uint32 unCountInstanceIDs )
{
    PRINT_DEBUG_ENTRY();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    if (pResultHandle && use_hub() && pInstanceIDs && unCountInstanceIDs) {
        *pResultHandle = hub_request("GET", "items", {}, false, { pInstanceIDs, pInstanceIDs + unCountInstanceIDs }, [] { return true; });
        return true;
    }
    if (pResultHandle) {
        struct Steam_Inventory_Requests *request = new_inventory_result(false, pInstanceIDs, unCountInstanceIDs);
        *pResultHandle = request->inventory_result;
        return true;
    }

    return false;
}



// RESULT SERIALIZATION AND AUTHENTICATION
//
// Serialized result sets contain a short signature which can't be forged
// or replayed across different game sessions. A result set can be serialized
// on the local client, transmitted to other players via your game networking,
// and deserialized by the remote players. This is a secure way of preventing
// hackers from lying about posessing rare/high-value items.

// Serializes a result set with signature bytes to an output buffer. Pass
// NULL as an output buffer to get the required size via punOutBufferSize.
// The size of a serialized result depends on the number items which are being
// serialized. When securely transmitting items to other players, it is
// recommended to use "GetItemsByID" first to create a minimal result set.
// Results have a built-in timestamp which will be considered "expired" after
// an hour has elapsed. See DeserializeResult for expiration handling.
bool Steam_Inventory::SerializeResult( SteamInventoryResult_t resultHandle, STEAM_OUT_BUFFER_COUNT(punOutBufferSize) void *pOutBuffer, uint32 *punOutBufferSize )
{
    PRINT_DEBUG("%i", resultHandle);
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    //TODO
    struct Steam_Inventory_Requests *request = get_inventory_result(resultHandle);
    if (!request) return false;
    if (!request->result_done()) return false;

    uint8 buffer[8 + 128] = {};
    memset(buffer, 0x5F, sizeof(buffer));

    if (!punOutBufferSize) return false;
    PRINT_DEBUG("  Size %u", *punOutBufferSize);
    if (!pOutBuffer) {
        *punOutBufferSize = sizeof(buffer);
        return true;
    }

    if (*punOutBufferSize < sizeof(buffer)) {
        *punOutBufferSize = sizeof(buffer);
        return false; //??
    }

    memcpy(pOutBuffer, buffer, sizeof(buffer));
    *punOutBufferSize = sizeof(buffer);
    return true;
}


// Deserializes a result set and verifies the signature bytes. Returns false
// if bRequireFullOnlineVerify is set but Steam is running in Offline mode.
// Otherwise returns true and then delivers error codes via GetResultStatus.
//
// The bRESERVED_MUST_BE_FALSE flag is reserved for future use and should not
// be set to true by your game at this time.
//
// DeserializeResult has a potential soft-failure mode where the handle status
// is set to k_EResultExpired. GetResultItems() still succeeds in this mode.
// The "expired" result could indicate that the data may be out of date - not
// just due to timed expiration (one hour), but also because one of the items
// in the result set may have been traded or consumed since the result set was
// generated. You could compare the timestamp from GetResultTimestamp() to
// ISteamUtils::GetServerRealTime() to determine how old the data is. You could
// simply ignore the "expired" result code and continue as normal, or you
// could challenge the player with expired data to send an updated result set.
bool Steam_Inventory::DeserializeResult( SteamInventoryResult_t *pOutResultHandle, STEAM_BUFFER_COUNT(punOutBufferSize) const void *pBuffer, uint32 unBufferSize, bool bRESERVED_MUST_BE_FALSE)
{
    PRINT_DEBUG_ENTRY();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    //TODO
    if (pOutResultHandle) {
        struct Steam_Inventory_Requests *request = new_inventory_result(false);
        *pOutResultHandle = request->inventory_result;
        return true;
    }

    return false;
}



// INVENTORY ASYNC MODIFICATION
//

// GenerateItems() creates one or more items and then generates a SteamInventoryCallback_t
// notification with a matching nCallbackContext parameter. This API is only intended
// for prototyping - it is only usable by Steam accounts that belong to the publisher group 
// for your game.
// If punArrayQuantity is not NULL, it should be the same length as pArrayItems and should
// describe the quantity of each item to generate.
bool Steam_Inventory::GenerateItems( SteamInventoryResult_t *pResultHandle, STEAM_ARRAY_COUNT(unArrayLength) const SteamItemDef_t *pArrayItemDefs, STEAM_ARRAY_COUNT(unArrayLength) const uint32 *punArrayQuantity, uint32 unArrayLength )
{
    PRINT_DEBUG_ENTRY();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    return false;
}


// GrantPromoItems() checks the list of promotional items for which the user may be eligible
// and grants the items (one time only).  On success, the result set will include items which
// were granted, if any. If no items were granted because the user isn't eligible for any
// promotions, this is still considered a success.
STEAM_METHOD_DESC(GrantPromoItems() Steam_Inventory::checks the list of promotional items for which the user may be eligible and grants the items (one time only).)
bool Steam_Inventory::GrantPromoItems( SteamInventoryResult_t *pResultHandle )
{
    PRINT_DEBUG_ENTRY();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    if (use_hub()) {
        // no list = everything the user is eligible for
        auto handle = hub_request("POST", "promo", { {"itemDefs", nlohmann::json::array()} }, false, {}, [] { return true; });
        if (pResultHandle) *pResultHandle = handle;
        return true;
    }
    struct Steam_Inventory_Requests* request = new_inventory_result(false);

    if (pResultHandle != nullptr)
        *pResultHandle = request->inventory_result;
    return true;
}


// AddPromoItem() / AddPromoItems() are restricted versions of GrantPromoItems(). Instead of
// scanning for all eligible promotional items, the check is restricted to a single item
// definition or set of item definitions. This can be useful if your game has custom UI for
// showing a specific promo item to the user.
bool Steam_Inventory::AddPromoItem( SteamInventoryResult_t *pResultHandle, SteamItemDef_t itemDef )
{
    PRINT_DEBUG_ENTRY();
    //TODO
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    if (use_hub()) {
        auto handle = hub_request("POST", "promo", { {"itemDefs", { itemDef }} }, false, {}, [] { return true; });
        if (pResultHandle) *pResultHandle = handle;
        return true;
    }
    struct Steam_Inventory_Requests* request = new_inventory_result(false);

    if (pResultHandle != nullptr)
        *pResultHandle = request->inventory_result;
    return true;
}

bool Steam_Inventory::AddPromoItems( SteamInventoryResult_t *pResultHandle, STEAM_ARRAY_COUNT(unArrayLength) const SteamItemDef_t *pArrayItemDefs, uint32 unArrayLength )
{
    PRINT_DEBUG_ENTRY();
    //TODO
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    if (use_hub()) {
        if (!pArrayItemDefs || !unArrayLength) return false; // an empty list would mean "all of them" to the hub
        nlohmann::json defs = std::vector<SteamItemDef_t>(pArrayItemDefs, pArrayItemDefs + unArrayLength);
        auto handle = hub_request("POST", "promo", { {"itemDefs", defs} }, false, {}, [] { return true; });
        if (pResultHandle) *pResultHandle = handle;
        return true;
    }
    struct Steam_Inventory_Requests* request = new_inventory_result(false);

    if (pResultHandle != nullptr)
        *pResultHandle = request->inventory_result;
    return true;
}


bool Steam_Inventory::consume_local_item(SteamItemInstanceID_t itemConsume, uint32 unQuantity)
{
    auto it = user_items.find(std::to_string(itemConsume));
    if (it != user_items.end()) {
        try
        {
            uint32 current = it->get<int>();
            PRINT_DEBUG("previous %u", current);
            if (current < unQuantity) unQuantity = current;
            uint32 result = current - unQuantity;
            if (result == 0) {
                user_items.erase(it);
            } else {
                *it = result;
            }
        }
        catch (...) {}

    } else {
        return false;
    }
    return true;
}

// ConsumeItem() removes items from the inventory, permanently. They cannot be recovered.
// Not for the faint of heart - if your game implements item removal at all, a high-friction
// UI confirmation process is highly recommended.
STEAM_METHOD_DESC(ConsumeItem() removes items from the inventory permanently.)
bool Steam_Inventory::ConsumeItem( SteamInventoryResult_t *pResultHandle, SteamItemInstanceID_t itemConsume, uint32 unQuantity )
{
    PRINT_DEBUG("%llu %u", itemConsume, unQuantity);
    std::lock_guard<std::recursive_mutex> lock(global_mutex);

    if (use_hub()) {
        if (!unQuantity) return false;
        auto handle = hub_request("POST", "consume", { {"itemId", std::to_string(itemConsume)}, {"quantity", unQuantity} }, false, {},
            [this, itemConsume, unQuantity] { return consume_local_item(itemConsume, unQuantity); });
        if (pResultHandle) *pResultHandle = handle;
        return true;
    }
    if (!consume_local_item(itemConsume, unQuantity)) return false;

    struct Steam_Inventory_Requests* request = new_inventory_result(false, &itemConsume, 1);

    if (pResultHandle != nullptr)
        *pResultHandle = request->inventory_result;

    return true;
}


// ExchangeItems() is an atomic combination of item generation and consumption. 
// It can be used to implement crafting recipes or transmutations, or items which unpack 
// themselves into other items (e.g., a chest). 
// Exchange recipes are defined in the ItemDef, and explicitly list the required item 
// types and resulting generated type. 
// Exchange recipes are evaluated atomically by the Inventory Service; if the supplied
// components do not match the recipe, or do not contain sufficient quantity, the 
// exchange will fail.
bool Steam_Inventory::ExchangeItems( SteamInventoryResult_t *pResultHandle,
                            STEAM_ARRAY_COUNT(unArrayGenerateLength) const SteamItemDef_t *pArrayGenerate, STEAM_ARRAY_COUNT(unArrayGenerateLength) const uint32 *punArrayGenerateQuantity, uint32 unArrayGenerateLength,
                            STEAM_ARRAY_COUNT(unArrayDestroyLength) const SteamItemInstanceID_t *pArrayDestroy, STEAM_ARRAY_COUNT(unArrayDestroyLength) const uint32 *punArrayDestroyQuantity, uint32 unArrayDestroyLength )
{
    PRINT_DEBUG("make %u kinds out of %u items", unArrayGenerateLength, unArrayDestroyLength);
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    if (use_hub()) {
        if (!pArrayGenerate || !unArrayGenerateLength || (unArrayDestroyLength && !pArrayDestroy)) return false;
        auto generate = nlohmann::json::array();
        auto destroy = nlohmann::json::array();
        for (uint32 i = 0; i < unArrayGenerateLength; ++i) {
            generate.push_back({ {"itemDef", pArrayGenerate[i]}, {"quantity", punArrayGenerateQuantity ? punArrayGenerateQuantity[i] : 1} });
        }
        for (uint32 i = 0; i < unArrayDestroyLength; ++i) {
            destroy.push_back({ {"itemId", std::to_string(pArrayDestroy[i])}, {"quantity", punArrayDestroyQuantity ? punArrayDestroyQuantity[i] : 1} });
        }
        auto handle = hub_request("POST", "exchange", { {"generate", generate}, {"destroy", destroy} }, false, {}, nullptr);
        if (pResultHandle) *pResultHandle = handle;
        return true;
    }
    return false;
}



// TransferItemQuantity() is intended for use with items which are "stackable" (can have
// quantity greater than one). It can be used to split a stack into two, or to transfer
// quantity from one stack into another stack of identical items. To split one stack into
// two, pass k_SteamItemInstanceIDInvalid for itemIdDest and a new item will be generated.
bool Steam_Inventory::TransferItemQuantity( SteamInventoryResult_t *pResultHandle, SteamItemInstanceID_t itemIdSource, uint32 unQuantity, SteamItemInstanceID_t itemIdDest )
{
    PRINT_DEBUG("%u of %llu to %llu", unQuantity, itemIdSource, itemIdDest);
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    if (use_hub()) {
        if (!unQuantity) return false;
        nlohmann::json body{ {"source", std::to_string(itemIdSource)}, {"quantity", unQuantity} };
        // no destination = split off a new stack
        if (itemIdDest != k_SteamItemInstanceIDInvalid) body["dest"] = std::to_string(itemIdDest);
        auto handle = hub_request("POST", "transfer", body, false, {}, nullptr);
        if (pResultHandle) *pResultHandle = handle;
        return true;
    }
    return false;
}



// TIMED DROPS AND PLAYTIME CREDIT
//

// Deprecated. Calling this method is not required for proper playtime accounting.
STEAM_METHOD_DESC( Deprecated method. Playtime accounting is performed on the Steam servers. )
void Steam_Inventory::SendItemDropHeartbeat()
{
    PRINT_DEBUG_TODO();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
}


// Playtime credit must be consumed and turned into item drops by your game. Only item
// definitions which are marked as "playtime item generators" can be spawned. The call
// will return an empty result set if there is not enough playtime credit for a drop.
// Your game should call TriggerItemDrop at an appropriate time for the user to receive
// new items, such as between rounds or while the player is dead. Note that players who
// hack their clients could modify the value of "dropListDefinition", so do not use it
// to directly control rarity.
// See your Steamworks configuration to set playtime drop rates for individual itemdefs.
// The client library will suppress too-frequent calls to this method.
STEAM_METHOD_DESC(Playtime credit must be consumed and turned into item drops by your game.)
bool Steam_Inventory::TriggerItemDrop( SteamInventoryResult_t *pResultHandle, SteamItemDef_t dropListDefinition )
{
    PRINT_DEBUG("%p %i", pResultHandle, dropListDefinition);
    //TODO: if gameserver return false
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    if (use_hub()) {
        auto handle = hub_request("POST", "drops/" + std::to_string(dropListDefinition), nlohmann::json::object(), false, {}, [] { return true; });
        if (pResultHandle) *pResultHandle = handle;
        return true;
    }
    struct Steam_Inventory_Requests* request = new_inventory_result(false);

    if (pResultHandle != nullptr)
        *pResultHandle = request->inventory_result;
    return true;
}



// Deprecated. This method is not supported.
bool Steam_Inventory::TradeItems( SteamInventoryResult_t *pResultHandle, CSteamID steamIDTradePartner,
                            STEAM_ARRAY_COUNT(nArrayGiveLength) const SteamItemInstanceID_t *pArrayGive, STEAM_ARRAY_COUNT(nArrayGiveLength) const uint32 *pArrayGiveQuantity, uint32 nArrayGiveLength,
                            STEAM_ARRAY_COUNT(nArrayGetLength) const SteamItemInstanceID_t *pArrayGet, STEAM_ARRAY_COUNT(nArrayGetLength) const uint32 *pArrayGetQuantity, uint32 nArrayGetLength )
{
    PRINT_DEBUG_TODO();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    return false;
}



// ITEM DEFINITIONS
//
// Item definitions are a mapping of "definition IDs" (integers between 1 and 1000000)
// to a set of string properties. Some of these properties are required to display items
// on the Steam community web site. Other properties can be defined by applications.
// Use of these functions is optional; there is no reason to call LoadItemDefinitions
// if your game hardcodes the numeric definition IDs (eg, purple face mask = 20, blue
// weapon mod = 55) and does not allow for adding new item types without a client patch.
//

// LoadItemDefinitions triggers the automatic load and refresh of item definitions.
// Every time new item definitions are available (eg, from the dynamic addition of new
// item types while players are still in-game), a SteamInventoryDefinitionUpdate_t
// callback will be fired.
STEAM_METHOD_DESC(LoadItemDefinitions triggers the automatic load and refresh of item definitions.)
bool Steam_Inventory::LoadItemDefinitions()
{
    PRINT_DEBUG_ENTRY();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    if (use_hub()) {
        hub_load_definitions();
        return true;
    }

    if (!item_definitions_loaded)  {
        call_definition_update = true;
    }

    //real steam launches a SteamInventoryResultReady_t which is why I create a new inventory result
    new_inventory_result(false);
    return true;
}


// GetItemDefinitionIDs returns the set of all defined item definition IDs (which are
// defined via Steamworks configuration, and not necessarily contiguous integers).
// If pItemDefIDs is null, the call will return true and *punItemDefIDsArraySize will
// contain the total size necessary for a subsequent call. Otherwise, the call will
// return false if and only if there is not enough space in the output array.
bool Steam_Inventory::GetItemDefinitionIDs(
            STEAM_OUT_ARRAY_COUNT(punItemDefIDsArraySize,List of item definition IDs) SteamItemDef_t *pItemDefIDs,
            STEAM_DESC(Size of array is passed in and actual size used is returned in this param) uint32 *punItemDefIDsArraySize )
{
    PRINT_DEBUG("%p", pItemDefIDs);
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    if (!punItemDefIDsArraySize)
        return false;

    PRINT_DEBUG("  array_size %u", *punItemDefIDsArraySize);

    if (!item_definitions_loaded)
        return false;

    if (pItemDefIDs == nullptr || *punItemDefIDsArraySize == 0)
    {
        *punItemDefIDsArraySize = static_cast<uint32>(defined_items.size());
        return true;
    }

    if (*punItemDefIDsArraySize < static_cast<uint32>(defined_items.size()))
        return false;

    for (auto i = defined_items.begin(); i != defined_items.end(); ++i)
        *pItemDefIDs++ = std::stoi(i.key());

    return true;
}


// GetItemDefinitionProperty returns a string property from a given item definition.
// Note that some properties (for example, "name") may be localized and will depend
// on the current Steam language settings (see ISteamApps::GetCurrentGameLanguage).
// Property names are always composed of ASCII letters, numbers, and/or underscores.
// Pass a NULL pointer for pchPropertyName to get a comma - separated list of available
// property names. If pchValueBuffer is NULL, *punValueBufferSize will contain the 
// suggested buffer size. Otherwise it will be the number of bytes actually copied
// to pchValueBuffer. If the results do not fit in the given buffer, partial 
// results may be copied.
bool Steam_Inventory::GetItemDefinitionProperty( SteamItemDef_t iDefinition, const char *pchPropertyName,
    STEAM_OUT_STRING_COUNT(punValueBufferSizeOut) char *pchValueBuffer, uint32 *punValueBufferSizeOut )
{
    PRINT_DEBUG("%i %s", iDefinition, pchPropertyName);
    std::lock_guard<std::recursive_mutex> lock(global_mutex);

    auto item = defined_items.find(std::to_string(iDefinition));
    if (item != defined_items.end())
    {
        if (pchPropertyName != nullptr)
        {
            // Should I check for punValueBufferSizeOut == nullptr ?
            // Try to get the property
            auto attr = item.value().find(pchPropertyName);
            if (use_hub()) {
                auto localized = item.value().find(hub_localized_property(pchPropertyName));
                if (localized != item.value().end()) attr = localized;
            }
            if (attr != item.value().end())
            {
                std::string val;
                try
                {
                    val = attr.value().get<std::string>();
                }
                catch (...)
                {
                    pchPropertyName = "";
                    *punValueBufferSizeOut = 0;
                    PRINT_DEBUG("  Error, item: %d, attr: %s is not a string!", iDefinition, pchPropertyName);
                    return true;
                }
                if (pchValueBuffer != nullptr)
                {
                    // copy what we can
                    strncpy(pchValueBuffer, val.c_str(), *punValueBufferSizeOut);
                    *punValueBufferSizeOut = std::min(static_cast<uint32>(val.length() + 1), *punValueBufferSizeOut);
                }
                else
                {
                    // Set punValueBufferSizeOut to the property size
                    *punValueBufferSizeOut = static_cast<uint32>(val.length()) + 1;
                }

                if (pchValueBuffer != nullptr)
                {
                    // Make sure we have a null terminator
                    pchValueBuffer[*punValueBufferSizeOut-1] = '\0';
                }
            }
            // Property not found
            else
            {
                *punValueBufferSizeOut = 0;
                PRINT_DEBUG("  Attr %s not found for item %d", pchPropertyName, iDefinition);
                return false;
            }
        }
        else // Pass a NULL pointer for pchPropertyName to get a comma - separated list of available property names.
        {
            // If pchValueBuffer is NULL, *punValueBufferSize will contain the suggested buffer size
            if (pchValueBuffer == nullptr)
            {
                // Should I check for punValueBufferSizeOut == nullptr ?
                *punValueBufferSizeOut = 0;
                for (auto i = item.value().begin(); i != item.value().end(); ++i)
                    *punValueBufferSizeOut += static_cast<uint32>(i.key().length()) + 1; // Size of key + comma, and the last is not a comma but null char
            }
            else
            {
                // strncat always add the null terminator, so remove 1 to the string length
                uint32_t len = *punValueBufferSizeOut-1;
                *punValueBufferSizeOut = 0;
                memset(pchValueBuffer, 0, len);
                for( auto i = item.value().begin(); i != item.value().end() && len > 0; ++i )
                {
                    strncat(pchValueBuffer, i.key().c_str(), len);
                    // Count how many chars we copied
                    // Either the string length or the buffer size if its too small
                    uint32 x = std::min(len, static_cast<uint32>(i.key().length()));
                    *punValueBufferSizeOut += x;
                    len -= x;

                    if (len && std::distance(i, item.value().end()) != 1) // If this is not the last item, add a comma
                        strncat(pchValueBuffer, ",", len--);

                    // Always add 1, its a comma or the null terminator
                    ++*punValueBufferSizeOut;
                }
            }
        }

        return true;
    }

    return false;
}


// Request the list of "eligible" promo items that can be manually granted to the given
// user.  These are promo items of type "manual" that won't be granted automatically.
// An example usage of this is an item that becomes available every week.
STEAM_CALL_RESULT( SteamInventoryEligiblePromoItemDefIDs_t )
SteamAPICall_t Steam_Inventory::RequestEligiblePromoItemDefinitionsIDs( CSteamID steamID )
{
    PRINT_DEBUG_TODO();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    return 0;
}


// After handling a SteamInventoryEligiblePromoItemDefIDs_t call result, use this
// function to pull out the list of item definition ids that the user can be
// manually granted via the AddPromoItems() call.
bool Steam_Inventory::GetEligiblePromoItemDefinitionIDs(
    CSteamID steamID,
    STEAM_OUT_ARRAY_COUNT(punItemDefIDsArraySize,List of item definition IDs) SteamItemDef_t *pItemDefIDs,
    STEAM_DESC(Size of array is passed in and actual size used is returned in this param) uint32 *punItemDefIDsArraySize )
{
    PRINT_DEBUG_TODO();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    return false;
}


// Starts the purchase process for the given item definitions.  The callback SteamInventoryStartPurchaseResult_t
// will be posted if Steam was able to initialize the transaction.
// 
// Once the purchase has been authorized and completed by the user, the callback SteamInventoryResultReady_t 
// will be posted.
STEAM_CALL_RESULT( SteamInventoryStartPurchaseResult_t )
SteamAPICall_t Steam_Inventory::StartPurchase( STEAM_ARRAY_COUNT(unArrayLength) const SteamItemDef_t *pArrayItemDefs, STEAM_ARRAY_COUNT(unArrayLength) const uint32 *punArrayQuantity, uint32 unArrayLength )
{
    PRINT_DEBUG("%u", unArrayLength);
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    // nothing is ever bought, but the game gets to know that instead of waiting
    SteamInventoryStartPurchaseResult_t data{};
    data.m_result = k_EResultFail;
    auto ret = callback_results->addCallResult(data.k_iCallback, &data, sizeof(data));
    callbacks->addCBResult(data.k_iCallback, &data, sizeof(data));
    return ret;
}


// Request current prices for all applicable item definitions
STEAM_CALL_RESULT( SteamInventoryRequestPricesResult_t )
SteamAPICall_t Steam_Inventory::RequestPrices()
{
    PRINT_DEBUG_ENTRY();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    if (!item_definitions_loaded) {
        if (use_hub()) hub_load_definitions();
        else call_definition_update = true;
    }
    price_requests.push_back({ callback_results->reserveCallResult(), std::chrono::steady_clock::now() });
    return price_requests.back().api;
}

bool Steam_Inventory::read_price(const std::string &id, const std::string &currency, const std::string &now, item_prices::Price &price, int depth) const
{
    const auto def = defined_items.find(id);
    if (def == defined_items.end() || !def->is_object()) return false;
    const auto property = [&def](const char *name) {
        const auto it = def->find(name);
        return it != def->end() && it->is_string() ? it->get<std::string>() : std::string{};
    };
    const auto text = property("price_category").empty() ? property("price") : property("price_category");
    if (!item_prices::parse(text, currency, now, price)) return false;
    if (property("type") != "bundle" || property("use_bundle_price") == "true" || depth > 3) return true;

    // "101x1;102x5", its own price only says that it's for sale
    item_prices::Price sum{};
    for (const auto &part : item_prices::split(property("bundle"), ';')) {
        const auto x = part.find('x');
        item_prices::Price one{};
        if (!read_price(part.substr(0, x), currency, now, one, depth + 1)) return true;
        uint64 count = 1;
        if (x != std::string::npos) {
            try { count = std::stoul(part.substr(x + 1)); } catch (...) { return true; }
        }
        sum.current += one.current * count;
        sum.base += one.base * count;
    }
    price = sum;
    return true;
}

std::string Steam_Inventory::read_prices()
{
    std::vector<std::string> texts{};
    for (const auto &def : defined_items) {
        for (const auto name : { "price_category", "price" }) {
            const auto it = def.is_object() ? def.find(name) : def.end();
            if (it != def.end() && it->is_string()) texts.push_back(it->get<std::string>());
        }
    }
    const auto currency = item_prices::pick_currency(texts);

    char now[32]{};
    const auto time = std::time(nullptr);
    std::strftime(now, sizeof(now), "%Y%m%dT%H%M%SZ", std::gmtime(&time));

    prices.clear();
    for (auto def = defined_items.begin(); def != defined_items.end(); ++def) {
        item_prices::Price price{};
        if (!read_price(def.key(), currency, now, price)) continue;
        try { prices[std::stoi(def.key())] = price; } catch (...) {}
    }
    PRINT_DEBUG("%zu prices in '%s'", prices.size(), currency.c_str());
    return currency.empty() ? "USD" : currency;
}

void Steam_Inventory::finish_price_requests()
{
    if (price_requests.empty()) return;
    const bool loading = hub_definitions_loading || call_definition_update;
    const auto waited = std::chrono::steady_clock::now() - price_requests.front().time;
    if (!item_definitions_loaded && loading && waited < std::chrono::seconds(90)) return;

    SteamInventoryRequestPricesResult_t data{};
    data.m_result = item_definitions_loaded ? k_EResultOK : k_EResultFail;
    const auto currency = item_definitions_loaded ? read_prices() : std::string{"USD"};
    currency.copy(data.m_rgchCurrency, sizeof(data.m_rgchCurrency) - 1);
    for (const auto &request : price_requests) {
        callback_results->addCallResult(request.api, data.k_iCallback, &data, sizeof(data));
        callbacks->addCBResult(data.k_iCallback, &data, sizeof(data));
    }
    price_requests.clear();
}


// Returns the number of items with prices.  Need to call RequestPrices() first.
uint32 Steam_Inventory::GetNumItemsWithPrices()
{
    PRINT_DEBUG("%zu", prices.size());
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    return static_cast<uint32>(prices.size());
}

bool Steam_Inventory::GetItemsWithPrices( STEAM_ARRAY_COUNT(unArrayLength) STEAM_OUT_ARRAY_COUNT(pArrayItemDefs, Items with prices) SteamItemDef_t *pArrayItemDefs,
									 STEAM_ARRAY_COUNT(unArrayLength) STEAM_OUT_ARRAY_COUNT(pPrices, List of prices for the given item defs) uint64 *pCurrentPrices,
									 STEAM_ARRAY_COUNT(unArrayLength) STEAM_OUT_ARRAY_COUNT(pPrices, List of prices for the given item defs) uint64 *pBasePrices,
									 uint32 unArrayLength )
{
    PRINT_DEBUG("%u", unArrayLength);
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    if (prices.empty()) return false;
    uint32 i = 0;
    for (const auto &[id, price] : prices) {
        if (i >= unArrayLength) break;
        if (pArrayItemDefs) pArrayItemDefs[i] = id;
        if (pCurrentPrices) pCurrentPrices[i] = price.current;
        if (pBasePrices) pBasePrices[i] = price.base;
        ++i;
    }
    return true;
}

// Returns item definition ids and their prices in the user's local currency.
// Need to call RequestPrices() first.
bool Steam_Inventory::GetItemsWithPrices( STEAM_ARRAY_COUNT(unArrayLength) STEAM_OUT_ARRAY_COUNT(pArrayItemDefs, Items with prices) SteamItemDef_t *pArrayItemDefs,
                                    STEAM_ARRAY_COUNT(unArrayLength) STEAM_OUT_ARRAY_COUNT(pPrices, List of prices for the given item defs) uint64 *pPrices,
                                    uint32 unArrayLength )
{
    PRINT_DEBUG("old");
    return GetItemsWithPrices(pArrayItemDefs, pPrices, NULL, unArrayLength);
}

bool Steam_Inventory::GetItemPrice( SteamItemDef_t iDefinition, uint64 *pCurrentPrice, uint64 *pBasePrice )
{
    PRINT_DEBUG("%i", iDefinition);
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    const auto it = prices.find(iDefinition);
    if (it == prices.end()) return false;
    if (pCurrentPrice) *pCurrentPrice = it->second.current;
    if (pBasePrice) *pBasePrice = it->second.base;
    return true;
}

// Retrieves the price for the item definition id
// Returns false if there is no price stored for the item definition.
bool Steam_Inventory::GetItemPrice( SteamItemDef_t iDefinition, uint64 *pPrice )
{
    PRINT_DEBUG("old %i", iDefinition);
    return GetItemPrice(iDefinition, pPrice, NULL);
}


// Create a request to update properties on items
SteamInventoryUpdateHandle_t Steam_Inventory::StartUpdateProperties()
{
    PRINT_DEBUG_TODO();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    return 0;
}

// Remove the property on the item
bool Steam_Inventory::RemoveProperty( SteamInventoryUpdateHandle_t handle, SteamItemInstanceID_t nItemID, const char *pchPropertyName )
{
    PRINT_DEBUG_TODO();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    return false;
}

// Accessor methods to set properties on items
bool Steam_Inventory::SetProperty( SteamInventoryUpdateHandle_t handle, SteamItemInstanceID_t nItemID, const char *pchPropertyName, const char *pchPropertyValue )
{
    PRINT_DEBUG_TODO();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    return false;
}

bool Steam_Inventory::SetProperty( SteamInventoryUpdateHandle_t handle, SteamItemInstanceID_t nItemID, const char *pchPropertyName, bool bValue )
{
    PRINT_DEBUG_TODO();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    return false;
}

bool Steam_Inventory::SetProperty( SteamInventoryUpdateHandle_t handle, SteamItemInstanceID_t nItemID, const char *pchPropertyName, int64 nValue )
{
    PRINT_DEBUG_TODO();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    return false;
}

bool Steam_Inventory::SetProperty( SteamInventoryUpdateHandle_t handle, SteamItemInstanceID_t nItemID, const char *pchPropertyName, float flValue )
{
    PRINT_DEBUG_TODO();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    return false;
}

// Submit the update request by handle
bool Steam_Inventory::SubmitUpdateProperties( SteamInventoryUpdateHandle_t handle, SteamInventoryResult_t * pResultHandle )
{
    PRINT_DEBUG_TODO();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    return false;
}

bool Steam_Inventory::InspectItem( SteamInventoryResult_t *pResultHandle, const char *pchItemToken )
{
    PRINT_DEBUG_TODO();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    return false;
}


void Steam_Inventory::RunCallbacks()
{
    // requests the hub answers don't need the local files
    const bool local_requests = std::any_of(inventory_requests.begin(), inventory_requests.end(),
        [](const Steam_Inventory_Requests &r) { return !r.from_hub; });

    if (call_definition_update || local_requests) {
        if (!item_definitions_loaded) {
            read_items_db();
            item_definitions_loaded = true;

            //only gets called once
            //also gets called when getting items
            SteamInventoryDefinitionUpdate_t data = {};
            callbacks->addCBResult(data.k_iCallback, &data, sizeof(data), 0.05);
        }

        call_definition_update = false;
    }

    finish_price_requests();

    if (local_requests && !inventory_loaded) {
        read_inventory_db();
        inventory_loaded = true;
    }

    if (inventory_loaded)
    {
        std::chrono::system_clock::time_point now = std::chrono::system_clock::now();
        for (auto& r : inventory_requests) {
            if (!r.from_hub && !r.done && std::chrono::duration_cast<std::chrono::duration<double>>(now - r.time_created).count() > r.timeout) {
                if (r.full_query) {
                    // SteamInventoryFullUpdate_t callbacks are triggered when GetAllItems
                    // successfully returns a result which is newer / fresher than the last
                    // known result.
                    struct SteamInventoryFullUpdate_t data;
                    data.m_handle = r.inventory_result;
                    callbacks->addCBResult(data.k_iCallback, &data, sizeof(data));
                }

                {
                    struct SteamInventoryResultReady_t data;
                    data.m_handle = r.inventory_result;
                    data.m_result = k_EResultOK;
                    callbacks->addCBResult(data.k_iCallback, &data, sizeof(data));
                }

                r.done = true;
            }
        }
    }
}
