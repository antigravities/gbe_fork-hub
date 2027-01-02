#include "dll/hub_workshop.h"

namespace hub_workshop {

static uint64 to_handle(const nlohmann::json &value)
{
    const auto handle = std::strtoull(value.get_ref<const std::string &>().c_str(), nullptr, 10);
    return handle ? handle : k_UGCHandleInvalid; // steam sends 0 for none
}

static Item parse_item(const nlohmann::json &j)
{
    Item item{};
    item.id = j.at("id").get<uint64>();
    item.result = static_cast<EResult>(j.at("result").get<int>());
    item.owner = j.at("owner").get<uint64>();
    item.creator_app = j.at("creatorAppId").get<uint32>();
    item.consumer_app = j.at("consumerAppId").get<uint32>();
    item.file = to_handle(j.at("file"));
    item.preview_file = to_handle(j.at("previewFile"));
    item.file_name = j.at("fileName").get<std::string>();
    item.file_size = j.at("fileSize").get<uint64>();
    item.preview_size = static_cast<uint32>(j.at("previewSize").get<uint64>());
    item.preview_url = j.at("previewUrl").get<std::string>();
    item.url = j.at("url").get<std::string>();
    item.title = j.at("title").get<std::string>();
    item.description = j.at("description").get<std::string>();
    item.created = j.at("created").get<uint32>();
    item.updated = j.at("updated").get<uint32>();
    item.added = j.at("added").get<uint32>();
    item.visibility = j.at("visibility").get<int>();
    item.banned = j.at("banned").get<bool>();
    item.accepted = j.at("accepted").get<bool>();
    item.file_type = j.at("fileType").get<int>();
    item.votes_up = j.at("votesUp").get<uint32>();
    item.votes_down = j.at("votesDown").get<uint32>();
    item.score = j.at("score").get<float>();
    item.child_count = j.at("childCount").get<uint32>();
    item.metadata = j.at("metadata").get<std::string>();
    for (const auto &tag : j.at("tags")) item.tags.emplace_back(tag.at("tag").get<std::string>(), tag.at("name").get<std::string>());
    for (const auto &tag : j.at("kvTags")) item.kv_tags.emplace_back(tag.at("key").get<std::string>(), tag.at("value").get<std::string>());
    for (const auto &child : j.at("children")) item.children.push_back(child.get<uint64>());
    for (const auto &preview : j.at("previews")) {
        item.previews.push_back({ preview.at("url").get<std::string>(), preview.at("fileName").get<std::string>(),
            static_cast<EItemPreviewType>(preview.at("type").get<int>()) });
    }
    for (const auto &stat : j.at("stats")) item.stats.push_back(stat.get<uint64>());
    return item;
}

bool parse(const std::string &body, Answer &answer)
{
    try {
        const auto j = nlohmann::json::parse(body);
        Answer got{};
        got.result = static_cast<EResult>(j.at("result").get<int>());
        got.total = j.at("total").get<uint32>();
        got.next_cursor = j.at("nextCursor").get<std::string>();
        for (const auto &item : j.at("items")) got.items.push_back(parse_item(item));
        answer = std::move(got);
        return true;
    } catch (const std::exception &e) {
        PRINT_DEBUG("not a workshop answer: %s", e.what());
        return false;
    }
}

// The SDK and the service behind it count differently: EPublishedFileQueryType in the web api docs
int query_type(EUGCQuery type)
{
    switch (type) {
    case k_EUGCQuery_RankedByTotalUniqueSubscriptions: return 9;
    case k_EUGCQuery_RankedByTotalVotesAsc: return 10;
    case k_EUGCQuery_RankedByVotesUp: return 11;
    case k_EUGCQuery_RankedByTextSearch: return 12;
    case k_EUGCQuery_RankedByLastUpdatedDate: return 21;
    default: break;
    }
    const int number = static_cast<int>(type);
    return number >= 0 && number <= k_EUGCQuery_RankedByLifetimePlaytimeSessions ? number : -1;
}

// EPublishedFileInfoMatchingFileType in the web api docs
int64 matching_type(EUGCMatchingUGCType type)
{
    switch (type) {
    case k_EUGCMatchingUGCType_Items: return 0;
    case k_EUGCMatchingUGCType_Items_Mtx: return 17;
    case k_EUGCMatchingUGCType_Items_ReadyToUse: return 18;
    case k_EUGCMatchingUGCType_Collections: return 1;
    case k_EUGCMatchingUGCType_Artwork: return 2;
    case k_EUGCMatchingUGCType_Videos: return 3;
    case k_EUGCMatchingUGCType_Screenshots: return 4;
    case k_EUGCMatchingUGCType_AllGuides: return 10;
    case k_EUGCMatchingUGCType_WebGuides: return 11;
    case k_EUGCMatchingUGCType_IntegratedGuides: return 12;
    case k_EUGCMatchingUGCType_UsableInGame: return 13;
    case k_EUGCMatchingUGCType_ControllerBindings: return 15;
    case k_EUGCMatchingUGCType_GameManagedItems: return 20;
    case k_EUGCMatchingUGCType_All: return 0xFFFFFFFF;
    default: return -1;
    }
}

const char *user_list(EUserUGCList list)
{
    switch (list) {
    case k_EUserUGCList_Published: return "myfiles";
    case k_EUserUGCList_Favorited: return "myfavorites";
    case k_EUserUGCList_Subscribed: return "mysubscriptions";
    case k_EUserUGCList_UsedOrPlayed: return "myplayedfiles";
    case k_EUserUGCList_Followed: return "myfollowedfiles";
    default: return nullptr; // the lists of votes: no name that steam takes is known
    }
}

const char *sort_order(EUserUGCListSortOrder order)
{
    switch (order) {
    case k_EUserUGCListSortOrder_TitleAsc: return "alpha";
    case k_EUserUGCListSortOrder_LastUpdatedDesc: return "lastupdated";
    case k_EUserUGCListSortOrder_SubscriptionDateDesc: return "subscriptiondate";
    case k_EUserUGCListSortOrder_VoteScoreDesc: return "score";
    default: return "creationorder"; // newest first, steam has nothing for oldest first
    }
}

int language(const char *name)
{
    static const char *const languages[] = {
        "english", "german", "french", "italian", "koreana", "spanish", "schinese", "tchinese", "russian", "thai", "japanese",
        "portuguese", "polish", "danish", "dutch", "finnish", "norwegian", "swedish", "hungarian", "czech", "romanian", "turkish",
        "brazilian", "bulgarian", "greek", "arabic", "ukrainian", "latam",
    };
    for (int i = 0; name && i < static_cast<int>(std::size(languages)); ++i) {
        if (common_helpers::str_cmp_insensitive(languages[i], name)) return i;
    }
    return 0;
}

void copy_text(char *buffer, size_t size, const std::string &text)
{
    if (!buffer || !size) return;
    size_t length = std::min(text.size(), size - 1);
    if (length < text.size()) {
        while (length && (static_cast<unsigned char>(text[length]) & 0xC0) == 0x80) --length;
    }
    memset(buffer, 0, size);
    memcpy(buffer, text.data(), length);
}

template <typename T>
static void fill_common(const Item &item, T &details)
{
    details.m_eResult = item.result;
    details.m_nPublishedFileId = item.id;
    details.m_eFileType = static_cast<EWorkshopFileType>(item.file_type);
    details.m_nCreatorAppID = item.creator_app;
    details.m_nConsumerAppID = item.consumer_app;
    copy_text(details.m_rgchTitle, sizeof(details.m_rgchTitle), item.title);
    copy_text(details.m_rgchDescription, sizeof(details.m_rgchDescription), item.description);
    details.m_ulSteamIDOwner = item.owner;
    details.m_rtimeCreated = item.created;
    details.m_rtimeUpdated = item.updated;
    details.m_eVisibility = static_cast<ERemoteStoragePublishedFileVisibility>(item.visibility);
    details.m_bBanned = item.banned;
    details.m_bAcceptedForUse = item.accepted;
    std::string tags{};
    details.m_bTagsTruncated = false;
    for (const auto &tag : item.tags) {
        if (tags.size() + tag.first.size() + 2 > sizeof(details.m_rgchTags)) {
            details.m_bTagsTruncated = true;
            break;
        }
        if (!tags.empty()) tags += ',';
        tags += tag.first;
    }
    copy_text(details.m_rgchTags, sizeof(details.m_rgchTags), tags);
    details.m_hFile = item.file;
    details.m_hPreviewFile = item.preview_file;
    copy_text(details.m_pchFileName, sizeof(details.m_pchFileName), item.file_name);
    details.m_nFileSize = static_cast<int32>(std::min<uint64>(item.file_size, INT32_MAX));
    details.m_nPreviewFileSize = static_cast<int32>(item.preview_size);
    copy_text(details.m_rgchURL, sizeof(details.m_rgchURL), item.url);
}

void fill_details(const Item &item, SteamUGCDetails_t *details, bool with_total_size)
{
    if (!details) return;
    fill_common(item, *details);
    details->m_rtimeAddedToUserList = item.added;
    details->m_unVotesUp = item.votes_up;
    details->m_unVotesDown = item.votes_down;
    details->m_flScore = item.score;
    details->m_unNumChildren = item.child_count;
    if (with_total_size) details->m_ulTotalFilesSize = item.file_size;
}

void fill_details(const Item &item, RemoteStorageGetPublishedFileDetailsResult_t &details)
{
    fill_common(item, details);
}

bool parse(const std::string &body, Install &install)
{
    try {
        const auto json = nlohmann::json::parse(body);
        const auto state = json.at("state").get<std::string>();
        if (state == "installed") install.state = Install::State::installed;
        else if (state == "working") install.state = Install::State::working;
        else if (state == "failed") install.state = Install::State::failed;
        else install.state = Install::State::none;
        install.done = json.value("done", uint64{});
        install.total = json.value("total", uint64{});
        if (install.state != Install::State::installed) return true;
        install.path = json.at("path").get<std::string>();
        install.title = json.value("title", std::string{});
        install.file_name = json.value("fileName", std::string{});
        install.size = json.value("size", uint64{});
        install.file_size = json.value("fileSize", uint64{});
        install.updated = json.value("updated", uint32{});
        install.manifest = std::stoull(json.value("manifest", std::string{"0"}));
        return !install.path.empty();
    } catch (...) {
        return false;
    }
}

EResult parse_result(const std::string &body)
{
    try {
        return (EResult)nlohmann::json::parse(body).at("result").get<int>();
    } catch (...) {
        return k_EResultFail;
    }
}

std::string item_path(AppId_t app, PublishedFileId_t id, const char *what)
{
    return "/api/apps/" + std::to_string(app) + "/workshop/" + std::to_string(id) + "/" + what;
}

std::string vote_path(PublishedFileId_t id)
{
    return "/api/workshop/" + std::to_string(id) + "/vote";
}

std::string query_path(AppId_t app)
{
    return "/api/apps/" + std::to_string(app) + "/workshop/query";
}

std::string details_body(PublishedFileId_t id)
{
    return nlohmann::json{ {"kind", "details"}, {"ids", { id }}, {"longDescription", true} }.dump();
}

}
