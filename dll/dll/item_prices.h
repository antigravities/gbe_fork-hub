/* Reads the "price" and "price_category" properties of steam inventory item definitions.
 * https://partner.steamgames.com/doc/features/inventory/schema#SpecifyPrices */

#ifndef __INCLUDED_ITEM_PRICES_H__
#define __INCLUDED_ITEM_PRICES_H__

#include <cctype>
#include <cstdint>
#include <string>
#include <vector>

namespace item_prices {

struct Price {
    uint64_t current{};
    uint64_t base{}; // without the sale
};

inline std::vector<std::string> split(const std::string &text, char by)
{
    std::vector<std::string> parts(1);
    for (const char c : text) {
        if (c == by) parts.emplace_back();
        else if (!std::isspace((unsigned char)c)) parts.back() += c;
    }
    return parts;
}

// "USD100,EUR080" -> 100 for USD, false when there is no such currency
inline bool find_currency(const std::string &list, const std::string &currency, uint64_t &amount)
{
    for (const auto &price : split(list, ',')) {
        if (price.size() < 4 || price.size() > 15 || price.find_first_not_of("0123456789", 3) != std::string::npos) continue;
        const auto name = price.substr(0, 3);
        const auto value = std::stoull(price.substr(3));
        if (name == currency) {
            amount = value;
            return true;
        }
        // Valve's price categories, VLV100 is $0.99. Their prices in other currencies aren't public.
        if (name == "VLV" && currency == "USD") {
            amount = value && value % 50 == 0 ? value - 1 : value;
            return true;
        }
    }
    return false;
}

// text is "1;USD100,EUR080;20130609T080000Z-20130606T080000ZUSD50,EUR40": a version, the normal prices, then the sales.
// now is a time like the ones in there.
inline bool parse(const std::string &text, const std::string &currency, const std::string &now, Price &price)
{
    constexpr const size_t TIME = 16, RANGE = TIME * 2 + 1;
    const auto parts = split(text, ';');
    if (parts.size() < 2 || parts[0] != "1" || !find_currency(parts[1], currency, price.base)) return false;

    price.current = price.base;
    for (size_t i = 2; i < parts.size(); ++i) {
        if (parts[i].size() <= RANGE || parts[i][TIME] != '-') continue;
        auto from = parts[i].substr(0, TIME), to = parts[i].substr(TIME + 1, TIME);
        if (to < from) from.swap(to); // steam's examples have the end first
        if (now < from || now >= to) continue;
        if (find_currency(parts[i].substr(RANGE), currency, price.current)) break;
    }
    return true;
}

// what to show prices in: dollars if there are any, else the first currency. Empty when there is none.
inline std::string pick_currency(const std::vector<std::string> &texts)
{
    std::string first{};
    for (const auto &text : texts) {
        const auto parts = split(text, ';');
        if (parts.size() < 2 || parts[1].size() < 4) continue;
        uint64_t amount{};
        if (find_currency(parts[1], "USD", amount)) return "USD";
        if (first.empty()) first = parts[1].substr(0, 3);
    }
    return first;
}

}

#endif // __INCLUDED_ITEM_PRICES_H__
