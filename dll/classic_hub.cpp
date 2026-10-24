/* classic-steam-hub bridge, see dll/classic_hub.h */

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

size_t discard_body(char *, size_t size, size_t nmemb, void *)
{
    return size * nmemb;
}

size_t collect_body(char *data, size_t size, size_t nmemb, void *userp)
{
    static_cast<std::string *>(userp)->append(data, size * nmemb);
    return size * nmemb;
}

// POST a json body and read the response; returns the http status (0 on connection failure)
long post_json(const std::string &path, const std::string &json_body, std::string &response, long timeout_secs)
{
    CURL *c = curl_easy_init();
    if (!c) return 0;

    const std::string url = hub_url() + path;
    const std::string key_header = "X-Hub-Key: " + hub_key();
    struct curl_slist *headers = curl_slist_append(nullptr, key_header.c_str());
    headers = curl_slist_append(headers, "Content-Type: application/json");

    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
    curl_easy_setopt(c, CURLOPT_POST, 1L);
    curl_easy_setopt(c, CURLOPT_POSTFIELDS, json_body.c_str());
    curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE, (long)json_body.size());
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 3L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, timeout_secs);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_NOPROXY, "*");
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

// POST with an empty body; returns the http status (0 on connection failure)
long post(const std::string &path)
{
    CURL *c = curl_easy_init();
    if (!c) return 0;

    const std::string url = hub_url() + path;
    const std::string key_header = "X-Hub-Key: " + hub_key();
    struct curl_slist *headers = curl_slist_append(nullptr, key_header.c_str());

    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
    curl_easy_setopt(c, CURLOPT_POST, 1L);
    curl_easy_setopt(c, CURLOPT_POSTFIELDS, "");
    curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE, 0L);
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 5L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 15L);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_NOPROXY, "*"); // the hub is on the LAN
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, discard_body);

    long status = 0;
    if (curl_easy_perform(c) == CURLE_OK) {
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    }
    curl_slist_free_all(headers);
    curl_easy_cleanup(c);
    return status;
}

void worker()
{
    curl_global_init(CURL_GLOBAL_ALL); // refcounted, fine if the emu's networking already did it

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
            long status = post(ev.path);
            PRINT_DEBUG("classic hub POST %s -> %li", ev.path.c_str(), status);
            if (status >= 200 && status < 500) break;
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
        curl_global_init(CURL_GLOBAL_ALL);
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

void post_async(const std::string &path, const std::string &json_body,
                std::function<void(bool ok, long status, const std::string &body)> done)
{
    static std::once_flag curl_init{};
    std::call_once(curl_init, [] { curl_global_init(CURL_GLOBAL_ALL); });

    std::thread([path, json_body, done] {
        std::string body{};
        long status = post_json(path, json_body, body, 15);
        PRINT_DEBUG("classic hub POST %s -> %li", path.c_str(), status);
        done(status >= 200 && status < 300, status, body);
    }).detach();
}

namespace {
std::mutex names_mutex{};
std::map<uint64_t, std::string> names{};   // nodes never move or get erased, so c_str() pointers stay valid
std::set<uint64_t> names_in_flight{};
}

void remember_name(uint64_t steamid, const std::string &name)
{
    if (!steamid || name.empty()) return;
    std::lock_guard<std::mutex> lock(names_mutex);
    names.emplace(steamid, name); // keep the first one so pointers handed to the game never dangle
}

const char *known_name(uint64_t steamid)
{
    std::lock_guard<std::mutex> lock(names_mutex);
    auto it = names.find(steamid);
    return it == names.end() ? nullptr : it->second.c_str();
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

    post_async("/api/personas", nlohmann::json{ {"ids", ids} }.dump(), [asked, done](bool ok, long, const std::string &body) {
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
