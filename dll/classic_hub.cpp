/* steam hub bridge, see dll/classic_hub.h */

#include "dll/classic_hub.h"
#include "dll/common_includes.h"

#include <curl/curl.h>

#include <chrono>
#include <condition_variable>
#include <map>
#include <set>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <thread>

namespace classic_hub {

namespace {

struct Event {
    std::string path; // relative to the hub url, e.g. /api/achievements/480/ACH_WIN_ONE_GAME
};

std::mutex queue_mutex{};
std::condition_variable queue_cv{};
std::deque<Event> queue{};
bool worker_started = false;

// UTF-8 value of an environment variable. On windows read the wide variable: the launcher sets them as unicode and
// persona names can have any characters, which the ANSI getenv would mangle.
std::string env(const char *name)
{
#if defined(__WINDOWS__) || defined(_WIN32)
    std::wstring wname(name, name + strlen(name));
    const wchar_t *v = _wgetenv(wname.c_str());
    if (!v || !*v) return std::string();
    int len = WideCharToMultiByte(CP_UTF8, 0, v, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) return std::string();
    std::string out((size_t)len - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, v, -1, &out[0], len, nullptr, nullptr);
    return out;
#else
    const char *v = std::getenv(name);
    return v ? std::string(v) : std::string();
#endif
}

const std::string &hub_url()
{
    static const std::string url = [] {
        auto u = env("GBE_CLASSIC_HUB_URL");
        while (!u.empty() && u.back() == '/') u.pop_back();
        return u;
    }();
    return url;
}

const std::string &hub_key()
{
    static const std::string key = env("GBE_CLASSIC_HUB_KEY");
    return key;
}

std::string url_encode(const std::string &s)
{
    static const char hex[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            out += (char)c;
        } else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
    return out;
}

size_t collect_body(char *data, size_t size, size_t nmemb, void *userp)
{
    static_cast<std::string *>(userp)->append(data, size * nmemb);
    return size * nmemb;
}

// one request, response body in response; returns the http status (0 on connection failure)
long send(const std::string &method, const std::string &path, const std::string &json_body, std::string &response, long timeout_secs)
{
    CURL *c = curl_easy_init();
    if (!c) return 0;

    const std::string url = hub_url() + path;
    const std::string key_header = "X-Hub-Key: " + hub_key();
    struct curl_slist *headers = curl_slist_append(nullptr, key_header.c_str());

    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
    if (method != "GET") {
        curl_easy_setopt(c, CURLOPT_POST, 1L);
        curl_easy_setopt(c, CURLOPT_POSTFIELDS, json_body.c_str());
        curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE, (long)json_body.size());
        if (!json_body.empty()) headers = curl_slist_append(headers, "Content-Type: application/json");
    }
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 5L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, timeout_secs);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_NOPROXY, "*"); // the hub is on the LAN or on this device
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, collect_body);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &response);

    long status = 0;
    if (curl_easy_perform(c) == CURLE_OK) {
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    }
    curl_slist_free_all(headers);
    curl_easy_cleanup(c);
    return status;
}

void init_curl()
{
    static std::once_flag once{};
    std::call_once(once, [] { curl_global_init(CURL_GLOBAL_ALL); }); // refcounted, fine if the emu's networking already did it
}

// what classic-steam-hub could do before it had /api/capabilities
const std::set<std::string> legacy_features{
    feature::achievements, feature::leaderboards, feature::personas, feature::webapi_tickets
};

std::mutex features_mutex{};       // guards the two below, never held during a request
std::mutex features_fetch_mutex{}; // one fetch at a time
bool features_known = false;
std::set<std::string> features{};

// asks the hub what it can do if we don't know yet; blocks on the network, so only for background threads.
// Being unreachable isn't remembered: "can't tell" must never turn into "doesn't have it".
Support ask_support(const std::string &feature)
{
    auto known = known_support(feature);
    if (known != Support::unknown) return known;

    std::lock_guard<std::mutex> fetch_lock(features_fetch_mutex);
    known = known_support(feature);
    if (known != Support::unknown) return known;

    init_curl();
    std::string body{};
    long status = send("GET", "/api/capabilities", "", body, 10);
    PRINT_DEBUG("hub capabilities -> %li %s", status, body.c_str());

    std::set<std::string> got{};
    if (status == 200) {
        try {
            const auto reply = nlohmann::json::parse(body);
            for (const auto &f : reply.at("features")) got.insert(f.get<std::string>());
        } catch (...) {
            return Support::unknown;
        }
    } else if (status == 404) {
        got = legacy_features;
    } else {
        return Support::unknown;
    }
    {
        std::lock_guard<std::mutex> lock(features_mutex);
        features = got;
        features_known = true;
    }
    return known_support(feature);
}

// achievement unlocks, sent in order
void worker()
{
    while (true) {
        Event ev{};
        {
            std::unique_lock<std::mutex> lock(queue_mutex);
            queue_cv.wait(lock, [] { return !queue.empty(); });
            ev = queue.front();
            queue.pop_front();
        }

        // a few retries with backoff for when the hub is restarting or the network blips;
        // 4xx (bad key, unknown app) won't get better by retrying
        for (int attempt = 0; attempt < 5; ++attempt) {
            auto support = ask_support(feature::achievements);
            if (support == Support::no) break;
            if (support == Support::yes) {
                std::string ignored{};
                long status = send("POST", ev.path, "", ignored, 15);
                PRINT_DEBUG("classic hub POST %s -> %li", ev.path.c_str(), status);
                if (status >= 200 && status < 500) break;
            }
            std::this_thread::sleep_for(std::chrono::seconds(2 << attempt));
        }
    }
}

void enqueue(std::string path)
{
    if (hub_url().empty() || hub_key().empty()) return;

    std::lock_guard<std::mutex> lock(queue_mutex);
    if (!worker_started) {
        worker_started = true;
        init_curl();
        std::thread(worker).detach();
    }
    queue.push_back(Event{ std::move(path) });
    queue_cv.notify_one();
}

} // namespace

void achievement_unlocked(uint32_t appid, const std::string &name)
{
    enqueue("/api/achievements/" + std::to_string(appid) + "/" + url_encode(name));
}

bool active()
{
    return !hub_url().empty() && !hub_key().empty();
}

bool big_picture()
{
    static const bool wanted = active() && env("GBE_CLASSIC_HUB_BIG_PICTURE") == "1";
    return wanted;
}

std::string persona_name()
{
    return active() ? env("GBE_CLASSIC_PERSONA_NAME") : std::string();
}

uint64_t persona_steamid()
{
    if (!active()) return 0;
    auto s = env("GBE_CLASSIC_STEAMID");
    return s.empty() ? 0 : (uint64_t)std::strtoull(s.c_str(), nullptr, 10);
}

std::string persona_avatar_path()
{
    return active() ? env("GBE_CLASSIC_AVATAR") : std::string();
}

Support known_support(const std::string &feature)
{
    if (!active()) return Support::no;
    std::lock_guard<std::mutex> lock(features_mutex);
    if (!features_known) return Support::unknown;
    return features.count(feature) ? Support::yes : Support::no;
}

void prefetch_support()
{
    if (!active()) return;
    std::thread([] { ask_support(feature::inventory); }).detach();
}

void request_async(const std::string &feature, const std::string &method, const std::string &path,
                   const std::string &json_body, long timeout_secs, std::function<void(const Reply &reply)> done)
{
    std::thread([feature, method, path, json_body, timeout_secs, done] {
        Reply reply{};
        reply.support = ask_support(feature);
        if (reply.support == Support::yes) {
            init_curl();
            reply.status = send(method, path, json_body, reply.body, timeout_secs);
            PRINT_DEBUG("hub %s %s -> %li", method.c_str(), path.c_str(), reply.status);
        }
        done(reply);
    }).detach();
}

void post_async(const std::string &feature, const std::string &path, const std::string &json_body,
                std::function<void(bool ok, long status, const std::string &body)> done)
{
    request_async(feature, "POST", path, json_body, 15, [done](const Reply &reply) {
        done(reply.ok(), reply.status, reply.body);
    });
}

std::string to_hex(const void *data, size_t size)
{
    static const char digits[] = "0123456789ABCDEF";
    const auto bytes = static_cast<const uint8_t *>(data);
    std::string out{};
    out.reserve(size * 2);
    for (size_t i = 0; i < size; ++i) {
        out += digits[bytes[i] >> 4];
        out += digits[bytes[i] & 15];
    }
    return out;
}

bool from_hex(const std::string &hex, std::vector<uint8_t> &out)
{
    auto digit = [](char c) {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    out.clear();
    if (hex.size() % 2) return false;
    for (size_t i = 0; i < hex.size(); i += 2) {
        int high = digit(hex[i]), low = digit(hex[i + 1]);
        if (high < 0 || low < 0) {
            out.clear();
            return false;
        }
        out.push_back((uint8_t)(high << 4 | low));
    }
    return true;
}

Ticket parse_ticket(const Reply &reply)
{
    Ticket ticket{};
    if (!reply.ok()) return ticket;
    try {
        const auto j = nlohmann::json::parse(reply.body);
        ticket.id = j.value("id", 0u);
        from_hex(j.at("ticket").get<std::string>(), ticket.data);
    } catch (...) {
        ticket.data.clear();
    }
    return ticket;
}

namespace {
// webapi_tickets -> webapi-ticket, session_tickets -> session-ticket
std::string ticket_path(const std::string &feature, uint32_t appid)
{
    return "/api/apps/" + std::to_string(appid) + "/" + feature.substr(0, feature.size() - 1);
}
}

Ticket session_ticket(uint32_t appid)
{
    if (known_support(feature::session_tickets) == Support::no) return {};

    struct Wait {
        std::mutex mutex{};
        std::condition_variable cv{};
        bool done = false;
        bool abandoned = false;
        Ticket ticket{};
    };
    auto wait = std::make_shared<Wait>();
    request_async(feature::session_tickets, "POST", ticket_path(feature::session_tickets, appid), "{}", 15, [wait, appid](const Reply &reply) {
        auto ticket = parse_ticket(reply);
        std::lock_guard<std::mutex> lock(wait->mutex);
        if (wait->abandoned) {
            // the game already got another one
            if (!ticket.data.empty()) cancel_ticket(feature::session_tickets, appid, ticket.id);
            return;
        }
        wait->ticket = std::move(ticket);
        wait->done = true;
        wait->cv.notify_all();
    });

    std::unique_lock<std::mutex> lock(wait->mutex);
    if (!wait->cv.wait_for(lock, std::chrono::seconds(5), [&wait] { return wait->done; })) {
        PRINT_DEBUG("hub: no session ticket in time");
        wait->abandoned = true;
        return {};
    }
    return wait->ticket;
}

void cancel_ticket(const std::string &feature, uint32_t appid, uint32_t id)
{
    post_async(feature, ticket_path(feature, appid) + "/" + std::to_string(id) + "/cancel", "{}", [](bool, long, const std::string &) {});
}

namespace {
std::mutex names_mutex{};
std::set<std::string> name_pool{};          // nothing gets erased, so pointers handed to the game never dangle
std::map<uint64_t, const char *> names{};   // into name_pool
std::set<uint64_t> names_in_flight{};
}

void remember_name(uint64_t steamid, const std::string &name)
{
    if (!steamid || name.empty()) return;
    std::lock_guard<std::mutex> lock(names_mutex);
    names[steamid] = name_pool.insert(name).first->c_str();
}

const char *known_name(uint64_t steamid)
{
    std::lock_guard<std::mutex> lock(names_mutex);
    auto it = names.find(steamid);
    return it == names.end() ? nullptr : it->second;
}

void request_names(const std::vector<uint64_t> &steamids, std::function<void(const std::vector<uint64_t> &)> done)
{
    if (!active()) return;

    nlohmann::json ids = nlohmann::json::array();
    std::vector<uint64_t> asked{};
    {
        std::lock_guard<std::mutex> lock(names_mutex);
        for (auto id : steamids) {
            if (!id || names.count(id) || names_in_flight.count(id)) continue;
            names_in_flight.insert(id);
            ids.push_back(id);
            asked.push_back(id);
        }
    }
    if (asked.empty()) return;

    post_async(feature::personas, "/api/personas", nlohmann::json{ {"ids", ids} }.dump(), [asked, done](bool ok, long, const std::string &body) {
        std::vector<uint64_t> got{};
        if (ok) {
            try {
                for (const auto &e : nlohmann::json::parse(body)) {
                    uint64_t id = e.value("steamId", (uint64_t)0);
                    std::string name = e.value("name", std::string());
                    if (!id || name.empty()) continue;
                    remember_name(id, name);
                    got.push_back(id);
                }
            } catch (...) {}
        }
        {
            std::lock_guard<std::mutex> lock(names_mutex);
            for (auto id : asked) names_in_flight.erase(id);
        }
        if (!got.empty() && done) done(got);
    });
}

} // namespace classic_hub
