/* Workshop items and shared files as the steam hub sends them, for ISteamUGC and ISteamRemoteStorage (see classic_hub.h) */

#ifndef __INCLUDED_HUB_WORKSHOP_H__
#define __INCLUDED_HUB_WORKSHOP_H__

#include "base.h"

namespace hub_workshop {

struct Preview {
    std::string url{}; // the id for a video or a 3d model
    std::string file_name{};
    EItemPreviewType type{};
};

struct Item {
    PublishedFileId_t id{};
    EResult result = k_EResultFail;
    uint64 owner{};
    AppId_t creator_app{}, consumer_app{};
    UGCHandle_t file{}, preview_file{};
    std::string file_name{}, preview_url{}, url{}, title{}, description{}, metadata{};
    uint64 file_size{};
    uint32 preview_size{}, created{}, updated{}, added{}, votes_up{}, votes_down{}, child_count{};
    float score{};
    int visibility{}, file_type{};
    bool banned{}, accepted{};
    std::vector<std::pair<std::string, std::string>> tags{}; // tag, name to show
    std::vector<std::pair<std::string, std::string>> kv_tags{};
    std::vector<PublishedFileId_t> children{};
    std::vector<Preview> previews{};
    std::vector<uint64> stats{}; // by EItemStatistic
};

struct Answer {
    EResult result = k_EResultFail;
    uint32 total{};
    std::string next_cursor{};
    std::vector<Item> items{};
};

// false when it isn't one
bool parse(const std::string &body, Answer &answer);

// how far the hub is with installing a mod
struct Install {
    enum class State { none, working, installed, failed } state = State::none; // none = there is nothing to install
    uint64 done{}, total{};
    // the rest is for an installed one
    std::string path{}, title{}, file_name{};
    uint64 size{}, file_size{}, manifest{};
    uint32 updated{};
};

bool parse(const std::string &body, Install &install);

// steam's answer to a change, k_EResultFail when there is none
EResult parse_result(const std::string &body);

// what is "subscribe", "unsubscribe", "download", "install" or "favorite"
std::string item_path(AppId_t app, PublishedFileId_t id, const char *what);
std::string vote_path(PublishedFileId_t id);

// steam's numbers and names for what the SDK has, negative / nullptr when there is none
int query_type(EUGCQuery type);
int64 matching_type(EUGCMatchingUGCType type);
const char *user_list(EUserUGCList list);
const char *sort_order(EUserUGCListSortOrder order);
int language(const char *name);

// fills a buffer of this size, cut off between characters
void copy_text(char *buffer, size_t size, const std::string &text);

// with_total_size: m_ulTotalFilesSize is in the struct, since SDK 1.60
void fill_details(const Item &item, SteamUGCDetails_t *details, bool with_total_size);
void fill_details(const Item &item, RemoteStorageGetPublishedFileDetailsResult_t &details);

std::string query_path(AppId_t app);
// the body for asking about one item
std::string details_body(PublishedFileId_t id);

}

#endif // __INCLUDED_HUB_WORKSHOP_H__
