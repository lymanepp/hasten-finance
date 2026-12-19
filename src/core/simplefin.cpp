// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/simplefin.h"

#include "core/balances.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <map>
#include <memory>
#include <set>
#include <tuple>
#include <stdexcept>

namespace core {
namespace {

using namespace std::chrono;

// A small JSON reader. It exists because amounts must stay exact decimal text
// (a library would turn them into binary floating point) and because each
// transaction's own source text is kept as the item's `raw`.
struct Json {
    enum class Type { Null, Bool, Number, String, Array, Object } type = Type::Null;
    std::string text; // A string's value, or a number's own digits
    bool flag = false;
    std::vector<Json> items;                           // Array elements
    std::vector<std::pair<std::string, Json>> members; // Object members, in order
    std::string_view source;                           // The value as written

    const Json* find(std::string_view key) const
    {
        for (const auto& [name, value] : members)
            if (name == key)
                return &value;
        return nullptr;
    }
};

[[noreturn]] void malformed() { throw FeedError("SimpleFIN's answer could not be read."); }

class Reader {
public:
    explicit Reader(std::string_view text) : text_(text) {}

    Json document()
    {
        skip();
        Json value = parse(0);
        skip();
        if (pos_ != text_.size())
            malformed();
        return value;
    }

private:
    static constexpr int kDepth = 64;
    std::string_view text_;
    std::size_t pos_ = 0;

    void skip()
    {
        while (pos_ < text_.size() && (text_[pos_] == ' ' || text_[pos_] == '\t' || text_[pos_] == '\n' || text_[pos_] == '\r'))
            ++pos_;
    }
    char peek() const { return pos_ < text_.size() ? text_[pos_] : '\0'; }
    bool eat(char c)
    {
        if (peek() != c || pos_ >= text_.size())
            return false;
        ++pos_;
        return true;
    }
    void expect(char c)
    {
        if (!eat(c))
            malformed();
    }
    void literal(std::string_view word)
    {
        if (text_.substr(pos_, word.size()) != word)
            malformed();
        pos_ += word.size();
    }

    Json parse(int depth)
    {
        if (depth > kDepth || pos_ >= text_.size())
            malformed();
        const std::size_t begin = pos_;
        Json value;
        switch (text_[pos_]) {
        case '{': {
            value.type = Json::Type::Object;
            ++pos_;
            skip();
            if (!eat('}')) {
                for (;;) {
                    skip();
                    std::string key = string();
                    skip();
                    expect(':');
                    skip();
                    value.members.emplace_back(std::move(key), parse(depth + 1));
                    skip();
                    if (eat('}'))
                        break;
                    expect(',');
                }
            }
            break;
        }
        case '[': {
            value.type = Json::Type::Array;
            ++pos_;
            skip();
            if (!eat(']')) {
                for (;;) {
                    skip();
                    value.items.push_back(parse(depth + 1));
                    skip();
                    if (eat(']'))
                        break;
                    expect(',');
                }
            }
            break;
        }
        case '"':
            value.type = Json::Type::String;
            value.text = string();
            break;
        case 't':
            literal("true");
            value.type = Json::Type::Bool;
            value.flag = true;
            break;
        case 'f':
            literal("false");
            value.type = Json::Type::Bool;
            break;
        case 'n':
            literal("null");
            break;
        default:
            value.type = Json::Type::Number;
            value.text = number();
        }
        value.source = text_.substr(begin, pos_ - begin);
        return value;
    }

    std::string number()
    {
        const std::size_t begin = pos_;
        eat('-');
        const auto digits = [&] {
            const std::size_t from = pos_;
            while (std::isdigit(static_cast<unsigned char>(peek())))
                ++pos_;
            if (pos_ == from)
                malformed();
        };
        if (peek() == '0')
            ++pos_;
        else
            digits();
        if (eat('.'))
            digits();
        if (peek() == 'e' || peek() == 'E') {
            ++pos_;
            if (peek() == '+' || peek() == '-')
                ++pos_;
            digits();
        }
        return std::string(text_.substr(begin, pos_ - begin));
    }

    static void append(std::string& out, unsigned long code)
    {
        if (code < 0x80) {
            out += static_cast<char>(code);
        } else if (code < 0x800) {
            out += static_cast<char>(0xC0 | (code >> 6));
            out += static_cast<char>(0x80 | (code & 0x3F));
        } else if (code < 0x10000) {
            out += static_cast<char>(0xE0 | (code >> 12));
            out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (code & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (code >> 18));
            out += static_cast<char>(0x80 | ((code >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (code & 0x3F));
        }
    }

    unsigned long hex4()
    {
        if (pos_ + 4 > text_.size())
            malformed();
        unsigned long code = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = text_[pos_++];
            code <<= 4;
            if (c >= '0' && c <= '9')
                code |= static_cast<unsigned long>(c - '0');
            else if (c >= 'a' && c <= 'f')
                code |= static_cast<unsigned long>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F')
                code |= static_cast<unsigned long>(c - 'A' + 10);
            else
                malformed();
        }
        return code;
    }

    std::string string()
    {
        expect('"');
        std::string out;
        for (;;) {
            if (pos_ >= text_.size())
                malformed();
            const unsigned char c = static_cast<unsigned char>(text_[pos_++]);
            if (c == '"')
                return out;
            if (c < 0x20)
                malformed();
            if (c != '\\') {
                out += static_cast<char>(c);
                continue;
            }
            if (pos_ >= text_.size())
                malformed();
            switch (text_[pos_++]) {
            case '"': out += '"'; break;
            case '\\': out += '\\'; break;
            case '/': out += '/'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'n': out += '\n'; break;
            case 'r': out += '\r'; break;
            case 't': out += '\t'; break;
            case 'u': {
                unsigned long code = hex4();
                if (code >= 0xD800 && code < 0xDC00) { // A surrogate pair
                    if (text_.substr(pos_, 2) != "\\u")
                        malformed();
                    pos_ += 2;
                    const unsigned long low = hex4();
                    if (low < 0xDC00 || low > 0xDFFF)
                        malformed();
                    code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
                } else if (code >= 0xDC00 && code <= 0xDFFF) {
                    malformed();
                }
                append(out, code);
                break;
            }
            default:
                malformed();
            }
        }
    }
};

// A value that is a string, or a number written out; anything else is wrong.
std::string scalarText(const Json& value)
{
    if (value.type != Json::Type::String && value.type != Json::Type::Number)
        malformed();
    return value.text;
}

std::int64_t wholeNumber(const Json& value)
{
    const std::string text = scalarText(value);
    if (text.empty() || text.size() > 15 || !std::all_of(text.begin(), text.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)); }))
        malformed();
    return std::stoll(text);
}

Money amountOf(const Json& value)
{
    const auto money = Money::parse(scalarText(value));
    if (!money)
        throw FeedError("SimpleFIN sent an amount that is not a number of dollars and cents.");
    return *money;
}

std::string stringOf(const Json* value)
{
    if (!value || value->type == Json::Type::Null)
        return {};
    if (value->type != Json::Type::String)
        malformed();
    return value->text;
}

const std::vector<Json>& arrayOf(const Json* value)
{
    static const std::vector<Json> none;
    if (!value || value->type == Json::Type::Null)
        return none;
    if (value->type != Json::Type::Array)
        malformed();
    return value->items;
}

std::string baseDecode(std::string_view text)
{
    std::string out;
    unsigned buffer = 0;
    int bits = 0;
    std::size_t padding = 0;
    for (const char c : text) {
        int value;
        if (c >= 'A' && c <= 'Z')
            value = c - 'A';
        else if (c >= 'a' && c <= 'z')
            value = c - 'a' + 26;
        else if (c >= '0' && c <= '9')
            value = c - '0' + 52;
        else if (c == '+')
            value = 62;
        else if (c == '/')
            value = 63;
        else if (c == '=') {
            ++padding;
            continue;
        } else
            throw FeedError("That isn't a SimpleFIN setup token.");
        if (padding)
            throw FeedError("That isn't a SimpleFIN setup token.");
        buffer = (buffer << 6) | static_cast<unsigned>(value);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out += static_cast<char>((buffer >> bits) & 0xFF);
        }
    }
    return out;
}

bool onSimpleFin(const std::string& host)
{
    static const std::string domain = "simplefin.org";
    return host == domain || (host.size() > domain.size() + 1 && host.compare(host.size() - domain.size() - 1, std::string::npos, "." + domain) == 0);
}

std::string percentDecode(std::string_view text)
{
    std::string out;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '%' && i + 2 < text.size() && std::isxdigit(static_cast<unsigned char>(text[i + 1])) &&
            std::isxdigit(static_cast<unsigned char>(text[i + 2]))) {
            out += static_cast<char>(std::stoi(std::string(text.substr(i + 1, 2)), nullptr, 16));
            i += 2;
        } else {
            out += text[i];
        }
    }
    return out;
}

// The pieces of an https address. Throws FeedError without quoting it.
struct Pieces {
    std::string userinfo, host, port, path;
};

Pieces split(std::string_view url)
{
    const FeedError refused("That doesn't point at SimpleFIN's servers, so it wasn't used.");
    constexpr std::string_view scheme = "https://";
    if (url.size() <= scheme.size())
        throw refused;
    std::string head(url.substr(0, scheme.size()));
    std::transform(head.begin(), head.end(), head.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (head != scheme)
        throw refused;
    url.remove_prefix(scheme.size());
    if (url.find_first_of("?#\\ \t\r\n") != std::string_view::npos)
        throw refused;
    const auto slash = url.find('/');
    std::string_view authority = url.substr(0, slash);
    Pieces pieces;
    pieces.path = slash == std::string_view::npos ? "" : std::string(url.substr(slash));
    if (const auto at = authority.rfind('@'); at != std::string_view::npos) {
        pieces.userinfo = std::string(authority.substr(0, at));
        authority.remove_prefix(at + 1);
    }
    if (const auto colon = authority.find(':'); colon != std::string_view::npos) {
        pieces.port = std::string(authority.substr(colon + 1));
        authority = authority.substr(0, colon);
        if (pieces.port != "443")
            throw refused;
    }
    pieces.host = std::string(authority);
    std::transform(pieces.host.begin(), pieces.host.end(), pieces.host.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (!onSimpleFin(pieces.host))
        throw refused;
    // The path never holds a way back out of SimpleFIN's own space.
    if (pieces.path.find("..") != std::string::npos || pieces.path.find('%') != std::string::npos)
        throw refused;
    return pieces;
}

sys_days days(Date date) { return sys_days{date}; }

} // namespace

std::string dateFromUnix(std::int64_t seconds)
{
    constexpr std::int64_t kLatest = 253402300799; // 9999-12-31 23:59:59 UTC
    if (seconds < 0 || seconds > kLatest)
        throw FeedError("SimpleFIN sent a date that is out of range.");
    const sys_days day = floor<std::chrono::days>(sys_seconds{std::chrono::seconds{seconds}});
    return isoDate(year_month_day{day});
}

FeedBatch parseSimpleFin(std::string_view json)
{
    const Json root = Reader(json).document();
    if (root.type != Json::Type::Object)
        malformed();
    FeedBatch batch;
    batch.provider = kSimpleFinProvider;
    for (const auto& message : arrayOf(root.find("errors"))) {
        // Plain text, or (in newer versions) an object with a "msg".
        if (message.type == Json::Type::String)
            batch.messages.push_back(message.text);
        else if (message.type == Json::Type::Object)
            batch.messages.push_back(stringOf(message.find("msg")));
        else
            malformed();
    }
    std::set<std::string> seen;
    const auto* accounts = root.find("accounts");
    if (!accounts || accounts->type != Json::Type::Array)
        throw FeedError("SimpleFIN did not send an accounts list.");
    for (const auto& entry : arrayOf(accounts)) {
        if (entry.type != Json::Type::Object)
            malformed();
        FeedAccount account;
        account.externalId = stringOf(entry.find("id"));
        if (account.externalId.empty())
            throw FeedError("SimpleFIN sent an account without an ID.");
        if (!seen.insert(account.externalId).second)
            throw FeedError("SimpleFIN sent the same account ID twice, so nothing was used.");
        account.name = stringOf(entry.find("name"));
        const auto& transactions = arrayOf(entry.find("transactions"));
        for (const auto& transaction : transactions)
            if (const auto* pending = transaction.find("pending"); pending && pending->type != Json::Type::Bool)
                throw FeedError("SimpleFIN sent a pending flag that was not true or false.");
        if (const auto* currency = entry.find("currency"); currency && stringOf(currency) != "USD") {
            batch.messages.push_back("Skipped " + (account.name.empty() ? account.externalId : account.name)
                                     + " because its currency is not USD.");
            continue;
        }
        if (const Json* org = entry.find("org"); org && org->type == Json::Type::Object) {
            account.institution = stringOf(org->find("name"));
            if (account.institution.empty())
                account.institution = stringOf(org->find("domain"));
        }
        if (const Json* balance = entry.find("balance"); balance && balance->type != Json::Type::Null)
            account.balance = amountOf(*balance);
        if (const Json* when = entry.find("balance-date"); when && when->type != Json::Type::Null && wholeNumber(*when) != 0)
            account.balanceDate = dateFromUnix(wholeNumber(*when));
        for (const auto& transaction : transactions) {
            if (transaction.type != Json::Type::Object)
                malformed();
            const Json* posted = transaction.find("posted");
            if (!posted)
                malformed();
            const std::int64_t when = wholeNumber(*posted);
            const Json* pending = transaction.find("pending");
            if (when == 0 || (pending && pending->flag))
                continue; // Pending: never imported, whatever else it says.
            PostedItem item;
            item.transactionId = stringOf(transaction.find("id"));
            if (item.transactionId.empty())
                throw FeedError("SimpleFIN sent a transaction without an ID.");
            item.posted = dateFromUnix(when);
            const Json* amount = transaction.find("amount");
            if (!amount)
                malformed();
            item.amount = amountOf(*amount);
            item.description = stringOf(transaction.find("description"));
            item.raw = std::string(transaction.source); // The transaction only, nothing around it
            account.items.push_back(std::move(item));
        }
        batch.accounts.push_back(std::move(account));
    }
    batch.accountListComplete = batch.messages.empty();
    return batch;
}

std::string simpleFinConnectionId(const std::string& random)
{
    if (random.empty() || !std::all_of(random.begin(), random.end(), [](unsigned char c) { return std::isalnum(c) || c == '-'; }))
        throw std::invalid_argument("A connection ID needs a random part of letters, digits and hyphens.");
    return std::string(kSimpleFinProvider) + ":" + random;
}

FeedBatch parseSimpleFinResponses(const std::vector<std::string>& responses, const std::string& connection)
{
    std::vector<FeedBatch> batches;
    for (const auto& response : responses)
        batches.push_back(parseSimpleFin(response));
    FeedBatch merged = mergeBatches(std::move(batches));
    merged.provider = connection;
    return merged;
}

std::vector<FetchWindow> fetchWindows(Date from, Date until)
{
    std::vector<FetchWindow> windows;
    if (!from.ok() || !until.ok() || days(until) < days(from))
        return windows;
    sys_days start = std::max(days(from), days(until) - std::chrono::days{kSimpleFinReachDays - 1});
    const sys_days end = days(until);
    while (start <= end) {
        const sys_days stop = std::min(start + std::chrono::days{kSimpleFinWindowDays - 1}, end);
        windows.push_back({year_month_day{start}, year_month_day{stop}});
        start = stop + std::chrono::days{1};
    }
    return windows;
}

UnixRange requestRange(const FetchWindow& window)
{
    const auto seconds = [](sys_days day) { return static_cast<std::int64_t>(duration_cast<std::chrono::seconds>(day.time_since_epoch()).count()); };
    return {seconds(days(window.first)), seconds(days(window.last) + std::chrono::days{1})};
}

FeedBatch mergeBatches(std::vector<FeedBatch> batches)
{
    FeedBatch merged;
    std::map<std::string, std::size_t> index;
    using Version = std::tuple<std::string, std::string, std::int64_t, std::string>;
    std::map<std::string, std::set<Version>> known;
    bool first = true;
    for (auto& batch : batches) {
        if (first) {
            merged.accountListComplete = batch.accountListComplete;
            first = false;
        } else {
            merged.accountListComplete = merged.accountListComplete && batch.accountListComplete;
        }
        if (merged.provider.empty())
            merged.provider = batch.provider;
        for (auto& message : batch.messages)
            if (std::find(merged.messages.begin(), merged.messages.end(), message) == merged.messages.end())
                merged.messages.push_back(message);
        for (auto& account : batch.accounts) {
            auto [at, added] = index.try_emplace(account.externalId, merged.accounts.size());
            if (added) {
                merged.accounts.push_back(account);
                merged.accounts.back().items.clear();
            } else { // Later windows are newer: their details win.
                auto& kept = merged.accounts[at->second];
                kept.name = account.name;
                kept.institution = account.institution;
                kept.balance = account.balance;
                kept.balanceDate = account.balanceDate;
            }
            auto& ids = known[account.externalId];
            for (auto& item : account.items)
                if (ids.emplace(item.transactionId, item.posted, item.amount.cents(), item.description).second)
                    merged.accounts[at->second].items.push_back(std::move(item));
        }
    }
    return merged;
}

FeedBatch fetchWindowed(Date from, Date until, const std::function<FeedBatch(const FetchWindow&)>& fetch)
{
    std::vector<FeedBatch> batches;
    for (const auto& window : fetchWindows(from, until))
        batches.push_back(fetch(window));
    FeedBatch merged = mergeBatches(std::move(batches));
    if (merged.provider.empty())
        merged.provider = kSimpleFinProvider;
    return merged;
}

AccessUrl parseAccessUrl(std::string_view url)
{
    const Pieces pieces = split(url);
    const auto colon = pieces.userinfo.find(':');
    if (pieces.userinfo.empty() || colon == std::string::npos || colon == 0 || colon + 1 == pieces.userinfo.size())
        throw FeedError("The stored SimpleFIN access isn't an access URL.");
    AccessUrl result;
    result.user = percentDecode(std::string_view(pieces.userinfo).substr(0, colon));
    result.password = percentDecode(std::string_view(pieces.userinfo).substr(colon + 1));
    std::string path = pieces.path;
    while (!path.empty() && path.back() == '/')
        path.pop_back();
    result.base = "https://" + pieces.host + (pieces.port.empty() ? "" : ":" + pieces.port) + path;
    return result;
}

void checkAccessUrl(std::string_view url) { (void)parseAccessUrl(url); }

std::string claimUrlFromToken(std::string_view token)
{
    while (!token.empty() && std::isspace(static_cast<unsigned char>(token.front())))
        token.remove_prefix(1);
    while (!token.empty() && std::isspace(static_cast<unsigned char>(token.back())))
        token.remove_suffix(1);
    if (token.empty() || token.size() > 2048)
        throw FeedError("That isn't a SimpleFIN setup token.");
    const std::string url = baseDecode(token);
    if (!std::all_of(url.begin(), url.end(), [](unsigned char c) { return c > 0x20 && c < 0x7F; }))
        throw FeedError("That isn't a SimpleFIN setup token.");
    (void)split(url); // Throws unless it's HTTPS on simplefin.org
    return url;
}

} // namespace core
