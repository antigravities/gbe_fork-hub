/* Calls steam functions that are forwarded to the hub and writes what comes back to relay_test.txt next to the exe.
 *
 * For checking the hub bridge without a game that uses a call. Start it like a game, in place of the game's exe: it loads
 * the steamclient dll the same way steam_api does, and the hub answers for the app id it was started with.
 *
 * usage: relay_test [max friends, default 20] [names of stats to read for each of them...]
 *        relay_test presence [seconds, default 60]
 *            sets a rich presence status, and writes down the friends in this game and every change of theirs
 *        relay_test profiles
 *            steam levels of us and all friends, and which of them have a nickname (only its length and a checksum)
 *        relay_test global [days of history, default 3] [names of stats...]
 *            how many players have each achievement, and stats added up over all players
 *        relay_test workshop [text to search for]
 *            best rated items and the ones that match the text, our subscriptions, and the best item's details, vote and files
 *        relay_test changes ITEM subscribe|unsubscribe|download|up|down|favorite|unfavorite ...
 *            does these one after another ON THE REAL ACCOUNT. After subscribe and download it waits for the installed mod
 *        relay_test prices
 *        relay_test keyboard [text that is already there]
 *            a text prompt, one to cancel, one that closes by itself, then the keyboard
 */
#include <windows.h>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
#include "steam/steam_api.h"

static FILE *out = nullptr;

static void SAY(const char *format, ...)
{
    for (FILE *to : { stdout, out }) {
        if (!to) continue;
        va_list args;
        va_start(args, format);
        vfprintf(to, format, args);
        va_end(args);
        fflush(to);
    }
}

static std::string steamclient_path()
{
#ifdef _WIN64
    const char *value = "SteamClientDll64";
#else
    const char *value = "SteamClientDll";
#endif
    char path[MAX_PATH]{};
    DWORD size = sizeof(path) - 1;
    HKEY key{};
    if (RegOpenKeyExA(HKEY_CURRENT_USER, "Software\\Valve\\Steam\\ActiveProcess", 0, KEY_READ, &key) != ERROR_SUCCESS) return "";
    const auto result = RegQueryValueExA(key, value, nullptr, nullptr, (LPBYTE)path, &size);
    RegCloseKey(key);
    return result == ERROR_SUCCESS ? path : "";
}

static HSteamPipe steam_pipe = 0;
static ISteamUtils *utils = nullptr;
static bool (*get_callback)(HSteamPipe, CallbackMsg_t *) = nullptr;
static void (*free_callback)(HSteamPipe) = nullptr;

static void (*on_callback)(const CallbackMsg_t &) = nullptr;

static void pump()
{
    CallbackMsg_t msg{};
    while (get_callback(steam_pipe, &msg)) {
        if (on_callback) on_callback(msg);
        free_callback(steam_pipe);
    }
}

// false when there was no answer in time
template <typename T>
static bool wait(SteamAPICall_t call, T &result, DWORD timeout_ms = 30000)
{
    const auto start = GetTickCount();
    bool failed = false;
    while (!utils->IsAPICallCompleted(call, &failed)) {
        if (GetTickCount() - start > timeout_ms) return false;
        pump();
        Sleep(20);
    }
    return utils->GetAPICallResult(call, &result, sizeof(result), T::k_iCallback, &failed) && !failed;
}

static ISteamFriends *presence_friends = nullptr;
static DWORD presence_start = 0;

static void say_presence(CSteamID id)
{
    const int keys = presence_friends->GetFriendRichPresenceKeyCount(id);
    SAY("%6.1f s ..%03llu has %d keys", (GetTickCount() - presence_start) / 1000.0, id.ConvertToUint64() % 1000, keys);
    for (int i = 0; i < keys; ++i) {
        const std::string key = presence_friends->GetFriendRichPresenceKeyByIndex(id, i);
        SAY(", %s = '%s'", key.c_str(), presence_friends->GetFriendRichPresence(id, key.c_str()));
    }
    SAY("\n");
}

static void presence(ISteamFriends *friends, ISteamUser *me, DWORD seconds)
{
    presence_friends = friends;
    presence_start = GetTickCount();
    on_callback = [](const CallbackMsg_t &msg) {
        if (msg.m_iCallback == FriendRichPresenceUpdate_t::k_iCallback) {
            const auto update = (const FriendRichPresenceUpdate_t *)msg.m_pubParam;
            SAY("update for app %u: ", update->m_nAppID);
            say_presence(update->m_steamIDFriend);
        }
    };
    friends->SetRichPresence("status", "relay_test is running");
    friends->SetRichPresence("empty", "");
    friends->SetRichPresence("broken", "\xff\xfe");
    SAY("ours: ");
    say_presence(me->GetSteamID());

    const int count = friends->GetFriendCount(k_EFriendFlagImmediate);
    int here = 0;
    for (int i = 0; i < count; ++i) {
        const auto id = friends->GetFriendByIndex(i, k_EFriendFlagImmediate);
        FriendGameInfo_t game{};
        if (friends->GetFriendGamePlayed(id, &game) && game.m_gameID.AppID() == utils->GetAppID()) {
            ++here;
            say_presence(id);
        }
    }
    SAY("%d friends, %d in this game\n", count, here);
    if (count) {
        const auto asked = friends->GetFriendByIndex(0, k_EFriendFlagImmediate);
        friends->RequestFriendRichPresence(asked);
        SAY("asked for ..%03llu\n", asked.ConvertToUint64() % 1000);
    }
    bool second = false;
    while (GetTickCount() - presence_start < seconds * 1000) {
        pump();
        if (!second && GetTickCount() - presence_start > seconds * 500) {
            second = true;
            friends->ClearRichPresence();
            friends->SetRichPresence("status", "second status");
            SAY("%6.1f s changed our status\n", (GetTickCount() - presence_start) / 1000.0);
        }
        Sleep(50);
    }
}

static void global(ISteamUserStats *stats, int days, const std::vector<std::string> &names)
{
    char name[256]{};
    float percent = -1, again = -1;
    SAY("before asking: most achieved %d, first one's percentage known %d\n", stats->GetMostAchievedAchievementInfo(name, sizeof(name), &percent, nullptr),
        (int)stats->GetAchievementAchievedPercent(stats->GetAchievementName(0), &percent));
    GlobalAchievementPercentagesReady_t ready{};
    bool answered = wait(stats->RequestGlobalAchievementPercentages(), ready);
    SAY("percentages: answered %d, result %d, %u achievements in the game\n", (int)answered, (int)ready.m_eResult, stats->GetNumAchievements());
    bool achieved = false;
    for (int i = stats->GetMostAchievedAchievementInfo(name, sizeof(name), &percent, &achieved); i != -1;
         i = stats->GetNextMostAchievedAchievementInfo(i, name, sizeof(name), &percent, &achieved)) {
        const bool found = stats->GetAchievementAchievedPercent(name, &again);
        SAY("percentage %s = %.1f%s%s\n", name, percent, achieved ? ", ours" : "", found && again == percent ? "" : ", DIFFERENT when asked by name");
    }

    GlobalStatsReceived_t received{};
    answered = wait(stats->RequestGlobalStats(days), received);
    SAY("global stats: answered %d, result %d\n", (int)answered, (int)received.m_eResult);
    for (const auto &stat : names) {
        int64 whole = 0, whole_days[60]{};
        double real = 0, real_days[60]{};
        if (stats->GetGlobalStat(stat.c_str(), &whole)) {
            SAY("total %s = %lld", stat.c_str(), whole);
            const int got = stats->GetGlobalStatHistory(stat.c_str(), whole_days, sizeof(whole_days));
            for (int i = 0; i < got; ++i) SAY(" | %lld", whole_days[i]);
        } else if (stats->GetGlobalStat(stat.c_str(), &real)) {
            SAY("total %s = %.17g", stat.c_str(), real);
            const int got = stats->GetGlobalStatHistory(stat.c_str(), real_days, sizeof(real_days));
            for (int i = 0; i < got; ++i) SAY(" | %.17g", real_days[i]);
        } else {
            SAY("no total of %s", stat.c_str());
        }
        SAY("\n");
    }
}

static unsigned checksum(const char *data, size_t size)
{
    unsigned sum = 2166136261u; // fnv-1a
    for (size_t i = 0; i < size; ++i) sum = (sum ^ (unsigned char)data[i]) * 16777619u;
    return sum;
}

static void say_item(const char *what, const SteamUGCDetails_t &d)
{
    SAY("%s %llu result %d, owner %llu, apps %u %u, votes %u %u, score %.3f, created %u, updated %u, size %d, preview %d, title %zu bytes %08x, "
        "description %zu bytes, tags '%s', file %llu, picture %llu, name '%s'\n",
        what, d.m_nPublishedFileId, (int)d.m_eResult, d.m_ulSteamIDOwner, d.m_nCreatorAppID, d.m_nConsumerAppID, d.m_unVotesUp, d.m_unVotesDown, d.m_flScore,
        d.m_rtimeCreated, d.m_rtimeUpdated, d.m_nFileSize, d.m_nPreviewFileSize, strlen(d.m_rgchTitle), checksum(d.m_rgchTitle, strlen(d.m_rgchTitle)),
        strlen(d.m_rgchDescription), d.m_rgchTags, d.m_hFile, d.m_hPreviewFile, d.m_pchFileName);
}

static std::vector<SteamUGCDetails_t> say_query(ISteamUGC *ugc, const char *what, UGCQueryHandle_t query, std::string *cursor = nullptr)
{
    std::vector<SteamUGCDetails_t> items{};
    SteamUGCQueryCompleted_t done{};
    const auto start = GetTickCount();
    const bool answered = wait(ugc->SendQueryUGCRequest(query), done);
    SAY("query %s: answered %d, result %d, %u of %u after %lu ms\n", what, (int)answered, (int)done.m_eResult, done.m_unNumResultsReturned,
        done.m_unTotalMatchingResults, GetTickCount() - start);
    if (cursor) *cursor = done.m_rgchNextCursor;
    for (uint32 i = 0; i < done.m_unNumResultsReturned; ++i) {
        SteamUGCDetails_t details{};
        if (!ugc->GetQueryUGCResult(query, i, &details)) { SAY("no item %u\n", i); continue; }
        items.push_back(details);
        uint64 subscriptions = 0;
        ugc->GetQueryUGCStatistic(query, i, k_EItemStatistic_NumSubscriptions, &subscriptions);
        char url[1024]{};
        ugc->GetQueryUGCPreviewURL(query, i, url, sizeof(url));
        if (i < 3) SAY("  subscriptions %llu, %u tags, picture url %zu bytes\n", subscriptions, ugc->GetQueryUGCNumTags(query, i), strlen(url));
        say_item(what, details);
    }
    SteamUGCDetails_t past{};
    if (ugc->GetQueryUGCResult(query, done.m_unNumResultsReturned, &past)) SAY("an item past the end\n");
    ugc->ReleaseQueryUGCRequest(query);
    return items;
}

static void say_file(ISteamRemoteStorage *storage, const char *what, UGCHandle_t handle)
{
    RemoteStorageDownloadUGCResult_t done{};
    const auto start = GetTickCount();
    const bool answered = wait(storage->UGCDownload(handle, 0), done, 120000);
    SAY("file %s %llu: answered %d, result %d, app %u, owner %llu, %d bytes, '%s' after %lu ms", what, handle, (int)answered, (int)done.m_eResult, done.m_nAppID,
        done.m_ulSteamIDOwner, done.m_nSizeInBytes, done.m_pchFileName, GetTickCount() - start);
    if (answered && done.m_eResult == k_EResultOK) {
        std::string data(done.m_nSizeInBytes, '\0');
        int got = 0;
        while (got < done.m_nSizeInBytes) { // in pieces, like games do with big ones
            const int part = storage->UGCRead(handle, &data[got], min(100000, done.m_nSizeInBytes - got), got, k_EUGCRead_ContinueReadingUntilFinished);
            if (part <= 0) break;
            got += part;
        }
        SAY(", read %d, checksum %08x, again %d", got, checksum(data.data(), got), storage->UGCRead(handle, &data[0], 1, 0, k_EUGCRead_ContinueReadingUntilFinished));
    }
    SAY("\n");
}

static void workshop(ISteamUGC *ugc, ISteamRemoteStorage *storage, ISteamUser *me, AppId_t app, const char *search)
{
    std::string cursor{};
    const auto best = say_query(ugc, "best", ugc->CreateQueryAllUGCRequest(k_EUGCQuery_RankedByVote, k_EUGCMatchingUGCType_Items, app, app, 1u));
    say_query(ugc, "new", ugc->CreateQueryAllUGCRequest(k_EUGCQuery_RankedByPublicationDate, k_EUGCMatchingUGCType_Items, app, app, "*"), &cursor);
    if (!cursor.empty()) say_query(ugc, "newer", ugc->CreateQueryAllUGCRequest(k_EUGCQuery_RankedByPublicationDate, k_EUGCMatchingUGCType_Items, app, app, cursor.c_str()));
    if (search) {
        const auto query = ugc->CreateQueryAllUGCRequest(k_EUGCQuery_RankedByTextSearch, k_EUGCMatchingUGCType_Items, app, app, 1u);
        ugc->SetSearchText(query, search);
        say_query(ugc, "search", query);
    }
    say_query(ugc, "subscribed", ugc->CreateQueryUserUGCRequest(me->GetSteamID().GetAccountID(), k_EUserUGCList_Subscribed, k_EUGCMatchingUGCType_Items,
        k_EUserUGCListSortOrder_SubscriptionDateDesc, app, app, 1));
    if (best.empty()) return;

    const auto &first = best[0];
    PublishedFileId_t ids[] = { first.m_nPublishedFileId, 999 };
    say_query(ugc, "certain", ugc->CreateQueryUGCDetailsRequest(ids, 2));
    RemoteStorageGetPublishedFileDetailsResult_t old{};
    const bool answered = wait(storage->GetPublishedFileDetails(first.m_nPublishedFileId, 0), old);
    SAY("old details: answered %d, result %d, file %llu, name '%s', title %08x\n", (int)answered, (int)old.m_eResult, old.m_hFile, old.m_pchFileName,
        checksum(old.m_rgchTitle, strlen(old.m_rgchTitle)));
    GetUserItemVoteResult_t vote{};
    const bool voted = wait(ugc->GetUserItemVote(first.m_nPublishedFileId), vote);
    SAY("vote: answered %d, result %d, up %d, down %d, skipped %d\n", (int)voted, (int)vote.m_eResult, (int)vote.m_bVotedUp, (int)vote.m_bVotedDown, (int)vote.m_bVoteSkipped);
    say_file(storage, "picture", first.m_hPreviewFile);
    say_file(storage, "item", first.m_hFile);
    say_file(storage, "nothing", 123);
}

static bool change_installed = false, change_downloaded = false;

static void changes(ISteamUGC *ugc, AppId_t app, PublishedFileId_t item, int count, char **what)
{
    on_callback = [](const CallbackMsg_t &msg) {
        switch (msg.m_iCallback) {
        case ItemInstalled_t::k_iCallback: {
            const auto data = (const ItemInstalled_t *)msg.m_pubParam;
            SAY("  callback: installed %llu, app %u, manifest %llu\n", data->m_nPublishedFileId, data->m_unAppID, data->m_unManifestID);
            change_installed = true;
            break;
        }
        case DownloadItemResult_t::k_iCallback: {
            const auto data = (const DownloadItemResult_t *)msg.m_pubParam;
            SAY("  callback: downloaded %llu, result %d\n", data->m_nPublishedFileId, (int)data->m_eResult);
            change_downloaded = true;
            break;
        }
        case UserSubscribedItemsListChanged_t::k_iCallback: SAY("  callback: list of subscriptions changed\n"); break;
        case RemoteStoragePublishedFileSubscribed_t::k_iCallback: SAY("  callback: subscribed\n"); break;
        case RemoteStoragePublishedFileUnsubscribed_t::k_iCallback: SAY("  callback: unsubscribed\n"); break;
        }
    };
    const auto say_state = [&] {
        SAY("  state %u, %u subscribed\n", ugc->GetItemState(item), ugc->GetNumSubscribedItems());
    };
    say_state();
    for (int i = 0; i < count; ++i) {
        const std::string step = what[i];
        bool answered = false;
        int result = 0;
        change_installed = change_downloaded = false;
        if (step == "subscribe") {
            RemoteStorageSubscribePublishedFileResult_t data{};
            answered = wait(ugc->SubscribeItem(item), data);
            result = data.m_eResult;
        } else if (step == "unsubscribe") {
            RemoteStorageUnsubscribePublishedFileResult_t data{};
            answered = wait(ugc->UnsubscribeItem(item), data);
            result = data.m_eResult;
        } else if (step == "up" || step == "down") {
            SetUserItemVoteResult_t data{};
            answered = wait(ugc->SetUserItemVote(item, step == "up"), data);
            result = data.m_eResult;
            GetUserItemVoteResult_t vote{};
            const bool voted = wait(ugc->GetUserItemVote(item), vote);
            SAY("  vote now: answered %d, up %d, down %d\n", (int)voted, (int)vote.m_bVotedUp, (int)vote.m_bVotedDown);
        } else if (step == "favorite" || step == "unfavorite") {
            UserFavoriteItemsListChanged_t data{};
            answered = wait(step == "favorite" ? ugc->AddItemToFavorites(app, item) : ugc->RemoveItemFromFavorites(app, item), data);
            result = data.m_eResult;
        } else if (step == "download") {
            answered = ugc->DownloadItem(item, true);
            result = answered;
        } else continue;
        SAY("%s: answered %d, result %d\n", step.c_str(), (int)answered, result);
        if (answered && result == 1 && (step == "subscribe" || step == "download")) {
            const auto start = GetTickCount();
            uint32 last = ~0u;
            while (!(step == "download" ? change_downloaded : change_installed) && GetTickCount() - start < 120000) {
                pump();
                const auto state = ugc->GetItemState(item);
                if (state != last) {
                    uint64 done = 0, total = 0;
                    const bool known = ugc->GetItemDownloadInfo(item, &done, &total);
                    SAY("  after %lu ms: state %u, progress %d %llu of %llu\n", GetTickCount() - start, state, (int)known, done, total);
                    last = state;
                }
                Sleep(20);
            }
            char folder[MAX_PATH]{};
            uint64 size = 0;
            uint32 updated = 0;
            const bool there = ugc->GetItemInstallInfo(item, &size, folder, sizeof(folder), &updated);
            SAY("  install info after %lu ms: %d, %llu bytes, updated %u, '%s'\n", GetTickCount() - start, (int)there, size, updated, folder);
            WIN32_FIND_DATAA file{};
            const auto find = there ? FindFirstFileA((std::string(folder) + "\\*").c_str(), &file) : INVALID_HANDLE_VALUE;
            if (find != INVALID_HANDLE_VALUE) {
                do SAY("  file '%s' %lu bytes\n", file.cFileName, file.nFileSizeLow); while (FindNextFileA(find, &file));
                FindClose(find);
            }
        }
        const auto start = GetTickCount();
        while (GetTickCount() - start < 1000) { pump(); Sleep(20); }
        say_state();
    }
}

static void prices(ISteamInventory *inventory)
{
    const auto start = GetTickCount();
    SteamInventoryRequestPricesResult_t data{};
    const bool answered = wait(inventory->RequestPrices(), data, 100000);
    SAY("prices: answered %d after %lu ms, result %d, currency '%s', %u items\n", (int)answered, GetTickCount() - start, (int)data.m_result, data.m_rgchCurrency, inventory->GetNumItemsWithPrices());
    std::vector<SteamItemDef_t> ids(inventory->GetNumItemsWithPrices());
    std::vector<uint64> now(ids.size()), normal(ids.size());
    if (ids.empty() || !inventory->GetItemsWithPrices(ids.data(), now.data(), normal.data(), (uint32)ids.size())) return;
    for (size_t i = 0; i < ids.size(); ++i) {
        char name[128]{};
        uint32 size = sizeof(name);
        inventory->GetItemDefinitionProperty(ids[i], "name", name, &size);
        uint64 one = 0, one_normal = 0;
        const bool known = inventory->GetItemPrice(ids[i], &one, &one_normal);
        SAY("  %d '%s' %llu, normally %llu%s\n", ids[i], name, now[i], normal[i], known && one == now[i] && one_normal == normal[i] ? "" : ", GetItemPrice is different");
    }
    uint64 one = 0;
    SAY("  nothing: %d\n", (int)inventory->GetItemPrice(1, &one, &one));
}

static int keyboard_closed = 0;

static void keyboard(const char *text)
{
    on_callback = [](const CallbackMsg_t &msg) {
        if (msg.m_iCallback == FloatingGamepadTextInputDismissed_t::k_iCallback) {
            SAY("  callback: keyboard closed\n");
            ++keyboard_closed;
        }
        if (msg.m_iCallback != GamepadTextInputDismissed_t::k_iCallback) return;
        const auto data = (const GamepadTextInputDismissed_t *)msg.m_pubParam;
        SAY("  callback: submitted %d, %u bytes, app %u\n", (int)data->m_bSubmitted, data->m_unSubmittedText, data->m_unAppID);
        ++keyboard_closed;
        const auto length = utils->GetEnteredGamepadTextLength();
        std::vector<char> got(length);
        const bool ok = utils->GetEnteredGamepadTextInput(got.data(), length);
        SAY("  text: %d, %u bytes, '%s'\n", (int)ok, length, ok ? got.data() : "");
    };
    const auto wait_closed = [](DWORD timeout_ms) {
        const auto start = GetTickCount();
        while (!keyboard_closed && GetTickCount() - start < timeout_ms) { pump(); Sleep(20); }
        SAY("  closed %d after %lu ms\n", keyboard_closed, GetTickCount() - start);
        keyboard_closed = 0;
        const auto pause = GetTickCount();
        while (GetTickCount() - pause < 1500) { pump(); Sleep(20); }
    };
    auto start = GetTickCount();
    while (GetTickCount() - start < 2000) { pump(); Sleep(20); } // the hub is asked what it can do first
    SAY("big picture: %d\n", (int)utils->IsSteamInBigPictureMode());
    SAY("text: %d\n", (int)utils->ShowGamepadTextInput(k_EGamepadTextInputModeNormal, k_EGamepadTextInputLineModeSingleLine, "Type something, then OK", 20, text));
    wait_closed(90000);
    SAY("text that is cancelled: %d\n", (int)utils->ShowGamepadTextInput(k_EGamepadTextInputModeNormal, k_EGamepadTextInputLineModeMultipleLines, "Press cancel", 0, ""));
    wait_closed(60000);
    SAY("text that the game closes: %d\n", (int)utils->ShowGamepadTextInput(k_EGamepadTextInputModePassword, k_EGamepadTextInputLineModeSingleLine, "This closes by itself", 10, "secret"));
    start = GetTickCount();
    while (GetTickCount() - start < 4000) { pump(); Sleep(20); }
    utils->DismissGamepadTextInput();
    wait_closed(5000);
    SAY("keyboard: %d\n", (int)utils->ShowFloatingGamepadTextInput(k_EFloatingGamepadTextInputModeModeSingleLine, 0, 0, 100, 50));
    SAY("again: %d, text at the same time: %d\n", (int)utils->ShowFloatingGamepadTextInput(k_EFloatingGamepadTextInputModeModeSingleLine, 0, 0, 100, 50),
        (int)utils->ShowGamepadTextInput(k_EGamepadTextInputModeNormal, k_EGamepadTextInputLineModeSingleLine, "not now", 0, ""));
    wait_closed(60000);
}

static std::vector<std::pair<CSteamID, int>> level_updates{};

static void profiles(ISteamFriends *friends, ISteamUser *me)
{
    presence_friends = friends;
    on_callback = [](const CallbackMsg_t &msg) {
        if (msg.m_iCallback != PersonaStateChange_t::k_iCallback) return;
        const auto change = (const PersonaStateChange_t *)msg.m_pubParam;
        if (change->m_nChangeFlags & k_EPersonaChangeSteamLevel) {
            level_updates.emplace_back(CSteamID(change->m_ulSteamID), presence_friends->GetFriendSteamLevel(CSteamID(change->m_ulSteamID)));
        }
    };
    auto start = GetTickCount();
    const int ours = me->GetPlayerSteamLevel();
    SAY("our level: %d after %lu ms, as a friend: %d\n", ours, GetTickCount() - start, friends->GetFriendSteamLevel(me->GetSteamID()));

    const int count = friends->GetFriendCount(k_EFriendFlagImmediate);
    int known = 0;
    for (int i = 0; i < count; ++i) known += friends->GetFriendSteamLevel(friends->GetFriendByIndex(i, k_EFriendFlagImmediate)) != 0;
    SAY("%d friends, %d levels known right away\n", count, known);
    start = GetTickCount();
    while ((int)level_updates.size() < count && GetTickCount() - start < 20000) {
        pump();
        Sleep(20);
    }
    SAY("%zu level callbacks after %lu ms\n", level_updates.size(), GetTickCount() - start);

    for (int i = 0; i < count; ++i) {
        const auto id = friends->GetFriendByIndex(i, k_EFriendFlagImmediate);
        const auto nickname = friends->GetPlayerNickname(id);
        unsigned sum = 2166136261u; // fnv-1a
        for (const char *c = nickname ? nickname : ""; *c; ++c) sum = (sum ^ (unsigned char)*c) * 16777619u;
        SAY("..%03llu level %d", id.ConvertToUint64() % 1000, friends->GetFriendSteamLevel(id));
        if (nickname) SAY(", nickname %zu bytes %08x", strlen(nickname), sum);
        SAY("\n");
    }
}

int main(int argc, char **argv)
{
    char exe[MAX_PATH]{};
    GetModuleFileNameA(nullptr, exe, sizeof(exe) - 1);
    std::string folder(exe);
    folder.erase(folder.find_last_of("\\/") + 1);
    out = fopen((folder + "relay_test.txt").c_str(), "w");

    const auto path = steamclient_path();
    const auto dll = path.empty() ? nullptr : LoadLibraryExA(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    SAY("steamclient: %s %s\n", path.c_str(), dll ? "loaded" : "NOT LOADED");
    for (int i = 1; i < argc; ++i) SAY("argument '%s'\n", argv[i]);
    // some launchers put options of the game in front of ours
    for (int i = 2; i < argc; ++i) {
        if (strcmp(argv[i], "presence") && strcmp(argv[i], "profiles") && strcmp(argv[i], "global") && strcmp(argv[i], "workshop") && strcmp(argv[i], "changes") && strcmp(argv[i], "prices") && strcmp(argv[i], "keyboard")) continue;
        argv += i - 1;
        argc -= i - 1;
        break;
    }
    if (!dll) return 1;

    const auto create = (void *(*)(const char *, int *))GetProcAddress(dll, "CreateInterface");
    get_callback = (decltype(get_callback))GetProcAddress(dll, "Steam_BGetCallback");
    free_callback = (decltype(free_callback))GetProcAddress(dll, "Steam_FreeLastCallback");
    const auto client = create ? (ISteamClient *)create(STEAMCLIENT_INTERFACE_VERSION, nullptr) : nullptr;
    if (!client || !get_callback || !free_callback) { SAY("not a usable steamclient\n"); return 1; }

    steam_pipe = client->CreateSteamPipe();
    const auto user = client->ConnectToGlobalUser(steam_pipe);
    utils = client->GetISteamUtils(steam_pipe, STEAMUTILS_INTERFACE_VERSION);
    const auto friends = client->GetISteamFriends(user, steam_pipe, STEAMFRIENDS_INTERFACE_VERSION);
    const auto stats = client->GetISteamUserStats(user, steam_pipe, STEAMUSERSTATS_INTERFACE_VERSION);
    if (!utils || !friends || !stats) { SAY("missing interfaces\n"); return 1; }
    SAY("app %u\n", utils->GetAppID());

    if (argc > 1 && !strcmp(argv[1], "presence")) {
        const auto me = client->GetISteamUser(user, steam_pipe, STEAMUSER_INTERFACE_VERSION);
        presence(friends, me, argc > 2 ? atoi(argv[2]) : 60);
        SAY("done\n");
        return 0;
    }

    if (argc > 1 && !strcmp(argv[1], "profiles")) {
        profiles(friends, client->GetISteamUser(user, steam_pipe, STEAMUSER_INTERFACE_VERSION));
        SAY("done\n");
        return 0;
    }

    if (argc > 1 && !strcmp(argv[1], "global")) {
        global(stats, argc > 2 ? atoi(argv[2]) : 3, argc > 3 ? std::vector<std::string>(argv + 3, argv + argc) : std::vector<std::string>{});
        SAY("done\n");
        return 0;
    }

    if (argc > 1 && !strcmp(argv[1], "workshop")) {
        workshop(client->GetISteamUGC(user, steam_pipe, STEAMUGC_INTERFACE_VERSION), client->GetISteamRemoteStorage(user, steam_pipe, STEAMREMOTESTORAGE_INTERFACE_VERSION),
            client->GetISteamUser(user, steam_pipe, STEAMUSER_INTERFACE_VERSION), utils->GetAppID(), argc > 2 ? argv[2] : nullptr);
        SAY("done\n");
        return 0;
    }

    if (argc > 1 && !strcmp(argv[1], "keyboard")) {
        keyboard(argc > 2 ? argv[2] : "H\xC3\xA4schen");
        SAY("done\n");
        return 0;
    }

    if (argc > 1 && !strcmp(argv[1], "prices")) {
        prices(client->GetISteamInventory(user, steam_pipe, STEAMINVENTORY_INTERFACE_VERSION));
        SAY("done\n");
        return 0;
    }

    if (argc > 3 && !strcmp(argv[1], "changes")) {
        changes(client->GetISteamUGC(user, steam_pipe, STEAMUGC_INTERFACE_VERSION), utils->GetAppID(), strtoull(argv[2], nullptr, 10), argc - 3, argv + 3);
        SAY("done\n");
        return 0;
    }

    NumberOfCurrentPlayers_t players{};
    const bool counted = wait(stats->GetNumberOfCurrentPlayers(), players);
    SAY("players right now: answered %d, success %d, %d\n", (int)counted, (int)players.m_bSuccess, (int)players.m_cPlayers);

    const auto achievements = stats->GetNumAchievements();
    SAY("the game has %u achievements\n", achievements);

    struct Request { CSteamID id; SteamAPICall_t call; };
    std::vector<Request> requests{};
    const int count = friends->GetFriendCount(k_EFriendFlagImmediate);
    const int limit = argc > 1 ? atoi(argv[1]) : 20;
    for (int i = 0; i < count && i < limit; ++i) {
        const auto id = friends->GetFriendByIndex(i, k_EFriendFlagImmediate);
        requests.push_back({ id, stats->RequestUserStats(id) }); // all at once, like games do for a friends list
    }
    SAY("%d friends, asked for %zu\n", count, requests.size());

    for (const auto &request : requests) {
        UserStatsReceived_t received{};
        const bool answered = wait(request.call, received, 120000);
        unsigned unlocked = 0, readable = 0;
        uint32 latest = 0;
        for (uint32 i = 0; i < achievements; ++i) {
            bool achieved = false;
            uint32 time = 0;
            if (!stats->GetUserAchievementAndUnlockTime(request.id, stats->GetAchievementName(i), &achieved, &time)) continue;
            ++readable;
            unlocked += achieved;
            if (time > latest) latest = time;
        }
        SAY("..%03llu answered %d, result %d, same user %d, achievements %u unlocked of %u readable, latest %u",
            request.id.ConvertToUint64() % 1000, (int)answered, (int)received.m_eResult, (int)(received.m_steamIDUser == request.id),
            unlocked, readable, latest);
        for (int i = 2; i < argc; ++i) {
            int32 whole = 0;
            float real = 0;
            if (stats->GetUserStat(request.id, argv[i], &whole)) SAY(", %s = %d", argv[i], whole);
            else if (stats->GetUserStat(request.id, argv[i], &real)) SAY(", %s = %g", argv[i], real);
            else SAY(", no %s", argv[i]);
        }
        SAY("\n");
    }
    SAY("done\n");
    return 0;
}
