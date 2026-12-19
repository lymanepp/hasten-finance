// SPDX-License-Identifier: GPL-3.0-or-later
// SimpleFIN's protocol in the core: reading answers, planning requests,
// checking addresses. Every sample here is made up.
#include "core/simplefin.h"

#include <chrono>
#include <iostream>
#include <string>

using namespace std::chrono;
using core::FeedError;

namespace {
int failures = 0;

#define CHECK(condition) \
    do { if (!(condition)) { std::cerr << __FILE__ << ':' << __LINE__ << ": " #condition "\n"; ++failures; } } while (false)

template <typename F>
bool refuses(F&& action, std::string* message = nullptr)
{
    try {
        action();
    } catch (const FeedError& error) {
        if (message)
            *message = error.what();
        return true;
    }
    return false;
}

core::Date ymd(int y, unsigned m, unsigned d) { return year{y} / month{m} / d; }

const std::string kSample = R"json({
  "errors": ["Connection to Example Bank may need attention", {"code": "gen.auth", "msg": "Sign in again"}],
  "accounts": [
    {"id": "ACT-1", "name": "Everyday Checking (1234)", "currency": "USD",
     "org": {"name": "Example Bank", "domain": "examplebank.test"},
     "balance": "1234.50", "available-balance": "1000.00", "balance-date": 1767312000,
     "transactions": [
       {"id": "T1", "posted": 1767225600, "amount": "-12.34", "description": "COFFEE SHOP #12"},
       {"id": "T2", "posted": 1767312000, "amount": 56.7, "description": "Payroll \u00e9 \ud83d\ude00"},
       {"id": "T3", "posted": 0, "amount": "-9.99", "description": "PENDING THING"},
       {"id": "T4", "posted": 1767312001, "amount": "-1.00", "description": "flagged", "pending": true}
     ]},
    {"id": "ACT-2", "name": "Savings", "org": {"domain": "examplebank.test"}, "balance": "-5", "transactions": []}
  ]
})json";
} // namespace

int main()
{
    // Reading an answer.
    {
        const auto batch = core::parseSimpleFin(kSample);
        CHECK(!batch.accountListComplete); // Provider notices make absence unconfirmed.
        CHECK(batch.provider == "simplefin");
        CHECK(batch.messages.size() == 2 && batch.messages[1] == "Sign in again");
        CHECK(batch.accounts.size() == 2);
        const auto& a = batch.accounts[0];
        CHECK(a.externalId == "ACT-1" && a.institution == "Example Bank" && a.name == "Everyday Checking (1234)");
        CHECK(a.balance && a.balance->cents() == 123450 && a.balanceDate == "2026-01-02");
        CHECK(a.items.size() == 2); // The pending ones are skipped
        CHECK(a.items[0].amount.cents() == -1234 && a.items[0].posted == "2026-01-01");
        CHECK(a.items[1].amount.cents() == 5670 && a.items[1].description == "Payroll \xC3\xA9 \xF0\x9F\x98\x80");
        // raw is the transaction's own text and nothing around it.
        CHECK(a.items[0].raw == R"({"id": "T1", "posted": 1767225600, "amount": "-12.34", "description": "COFFEE SHOP #12"})");
        CHECK(a.items[0].raw.find("Everyday") == std::string::npos && a.items[0].raw.find("1234.50") == std::string::npos);
        CHECK(batch.accounts[1].institution == "examplebank.test" && batch.accounts[1].balance->cents() == -500);
        CHECK(batch.accounts[1].balanceDate.empty());
    }
    // An answer with nothing in it is fine.
    CHECK(refuses([] { core::parseSimpleFin("{}"); }));
    const auto emptyList = core::parseSimpleFin("  {\"accounts\": [], \"errors\": []} ");
    CHECK(emptyList.accounts.empty() && emptyList.accountListComplete);
    CHECK(core::parseSimpleFin(R"({"accounts": [{"id":"ordinary"}]})").accountListComplete);
    CHECK(!core::parseSimpleFin(R"({"accounts": [{"id":"foreign","currency":"CAD"}]})").accountListComplete);
    CHECK(!core::parseSimpleFin(R"({"accounts": [], "errors": ["partial response"]})").accountListComplete);

    // Malformed input is refused with a message that quotes nothing.
    for (const char* bad : {"", "[]", "{", "{\"accounts\": 5}", "{\"accounts\": [1]}", "{\"accounts\": [{}]}",
                            "{\"accounts\": [{\"id\": \"a\", \"transactions\": [{\"id\": \"t\", \"posted\": \"x\", \"amount\": \"1\"}]}]}",
                            "{\"accounts\": [{\"id\": \"a\", \"transactions\": [{\"id\": \"t\", \"posted\": 5, \"amount\": \"1.234\"}]}]}",
                            "{\"accounts\": [{\"id\": \"a\", \"transactions\": [{\"id\": \"t\", \"posted\": -5, \"amount\": \"1\"}]}]}",
                            "{\"accounts\": [{\"id\": \"a\", \"transactions\": [{\"posted\": 5, \"amount\": \"1\"}]}]}",
                            "{\"accounts\": [{\"id\": \"a\", \"transactions\": [{\"id\": \"t\", \"posted\": 5}]}]}",
                            "{\"accounts\": [{\"id\": \"a\", \"balance\": \"abc\"}]}",
                            "{} trailing", "{\"a\": \"\\x\"}", "{\"a\": \"line\nbreak\"}", "{\"a\": 01}", "{\"a\": tru}"}) {
        std::string message;
        CHECK(refuses([&] { core::parseSimpleFin(bad); }, &message));
        CHECK(message.find("{") == std::string::npos);
    }
    {
        std::string deep(200, '[');
        CHECK(refuses([&] { core::parseSimpleFin(deep); }));
    }
    // The same account twice is refused whole, and the message has no ID in it.
    {
        std::string message;
        CHECK(refuses([&] { core::parseSimpleFin(R"({"accounts": [{"id": "SECRET-ID"}, {"id": "SECRET-ID"}]})"); }, &message));
        CHECK(message.find("SECRET-ID") == std::string::npos);
    }
    // Amount signs and shapes.
    {
        const auto b = core::parseSimpleFin(R"({"accounts": [{"id": "a", "transactions": [
            {"id": "1", "posted": 86400, "amount": "-0.05"}, {"id": "2", "posted": 86400, "amount": "+3"},
            {"id": "3", "posted": 86400, "amount": "1,000.00"}, {"id": "4", "posted": 86400, "amount": -7}]}]})");
        const auto& i = b.accounts[0].items;
        CHECK(i.size() == 4 && i[0].amount.cents() == -5 && i[2].amount.cents() == 100000 && i[3].amount.cents() == -700);
    }

    // Dates are UTC calendar days: the last second before a day and the first of it.
    CHECK(core::dateFromUnix(0) == "1970-01-01");
    CHECK(core::dateFromUnix(86399) == "1970-01-01");
    CHECK(core::dateFromUnix(86400) == "1970-01-02");
    CHECK(core::dateFromUnix(1767225599) == "2025-12-31"); // 2025-12-31 23:59:59 UTC
    CHECK(core::dateFromUnix(1767225600) == "2026-01-01"); // midnight
    CHECK(core::dateFromUnix(1709164800 + 86399) == "2024-02-29");
    CHECK(refuses([] { core::dateFromUnix(-1); }));
    CHECK(refuses([] { core::dateFromUnix(253402300800); }));

    // Windows: at most 45 days each, at most 90 days back, oldest first, no gaps.
    {
        const auto w = core::fetchWindows(ymd(2026, 1, 1), ymd(2026, 3, 31)); // 90 days: exactly two
        CHECK(w.size() == 2 && w[0].first == ymd(2026, 1, 1) && w[0].last == ymd(2026, 2, 14) &&
              w[1].first == ymd(2026, 2, 15) && w[1].last == ymd(2026, 3, 31));
        const auto longer = core::fetchWindows(ymd(2020, 1, 1), ymd(2026, 3, 31)); // Cut to the last 90 days
        CHECK(longer.size() == 2 && longer[0].first == ymd(2026, 1, 1));
        const auto one = core::fetchWindows(ymd(2026, 3, 31), ymd(2026, 3, 31));
        CHECK(one.size() == 1 && one[0].first == one[0].last);
        CHECK(core::fetchWindows(ymd(2026, 4, 1), ymd(2026, 3, 31)).empty());
        const auto forty5 = core::fetchWindows(ymd(2026, 2, 15), ymd(2026, 3, 31)); // 45 days: one
        CHECK(forty5.size() == 1);
        const auto forty6 = core::fetchWindows(ymd(2026, 2, 14), ymd(2026, 3, 31));
        CHECK(forty6.size() == 2 && forty6[1].first == forty6[1].last);
        const auto bad = core::fetchWindows(core::Date{}, ymd(2026, 3, 31)); // year 0, month 0: not ok()
        CHECK(bad.empty());
        for (const auto& window : longer)
            CHECK((sys_days{window.last} - sys_days{window.first}).count() <= 44);
        const auto range = core::requestRange({ymd(2026, 1, 1), ymd(2026, 1, 1)});
        CHECK(range.start == 1767225600 && range.end == 1767312000);
        // Midnight to midnight, so a posting at 00:00 UTC on the last day is inside.
        CHECK(core::dateFromUnix(range.end - 1) == "2026-01-01" && core::dateFromUnix(range.end) == "2026-01-02");
    }

    // Merging windows: one account, items once, newest details.
    {
        core::FeedBatch a{"simplefin", {{"x", "Old name", {{"1", "2026-01-01", core::Money::fromCents(1), "d", "r"}}, "Bank", core::Money::fromCents(5), "2026-01-01"}}, {"note"}};
        core::FeedBatch b{"simplefin", {{"x", "New name", {{"1", "2026-01-01", core::Money::fromCents(1), "d", "r"}, {"2", "2026-02-01", core::Money::fromCents(2), "d", "r"}}, "Bank", core::Money::fromCents(9), "2026-02-01"}, {"y", "Other", {}}}, {"note", "more"}};
        const auto m = core::mergeBatches({a, b});
        CHECK(m.accounts.size() == 2 && m.accounts[0].items.size() == 2 && m.accounts[0].name == "New name" &&
              m.accounts[0].balance->cents() == 9 && m.messages.size() == 2);
        a.accountListComplete = b.accountListComplete = true;
        CHECK(core::mergeBatches({a, b}).accountListComplete);
        b.accountListComplete = false;
        CHECK(!core::mergeBatches({a, b}).accountListComplete);
    }

    // Access URLs: HTTPS on SimpleFIN only, credentials split off.
    {
        const auto url = core::parseAccessUrl("https://us%40er:p%3Aw@beta-bridge.simplefin.org/simplefin/");
        CHECK(url.base == "https://beta-bridge.simplefin.org/simplefin" && url.user == "us@er" && url.password == "p:w");
        CHECK(core::parseAccessUrl("HTTPS://u:p@SimpleFIN.org:443/x").base == "https://simplefin.org:443/x");
        for (const char* bad : {"http://u:p@bridge.simplefin.org/x", "https://u:p@evilsimplefin.org/x", "https://u:p@simplefin.org.evil.test/x",
                                "https://u:p@bridge.simplefin.org@evil.test/x", "https://u:p@evil.test/simplefin.org", "https://bridge.simplefin.org/x",
                                "https://u@bridge.simplefin.org/x", "https://u:p@bridge.simplefin.org:8443/x", "https://u:p@bridge.simplefin.org/x?y=1",
                                "https://u:p@bridge.simplefin.org/../x", "ftp://u:p@bridge.simplefin.org/x", "", "https://", "https://u:p@bridge.simplefin.org/x y"}) {
            std::string message;
            CHECK(refuses([&] { core::parseAccessUrl(bad); }, &message));
            CHECK(message.find("u:p") == std::string::npos && message.find("evil") == std::string::npos);
        }
    }
    // Setup tokens: Base64 of a claim address.
    {
        // "https://beta-bridge.simplefin.org/simplefin/claim/DEMO"
        const std::string token = "aHR0cHM6Ly9iZXRhLWJyaWRnZS5zaW1wbGVmaW4ub3JnL3NpbXBsZWZpbi9jbGFpbS9ERU1P";
        CHECK(core::claimUrlFromToken(token) == "https://beta-bridge.simplefin.org/simplefin/claim/DEMO");
        CHECK(core::claimUrlFromToken("  " + token + "\n") == "https://beta-bridge.simplefin.org/simplefin/claim/DEMO");
        CHECK(refuses([] { core::claimUrlFromToken(""); }));
        CHECK(refuses([] { core::claimUrlFromToken("not base64!"); }));
        CHECK(refuses([] { core::claimUrlFromToken("aHR0cDovL2V2aWwudGVzdC9jbGFpbQ=="); })); // http://evil.test/claim
        CHECK(refuses([] { core::claimUrlFromToken("aHR0cHM6Ly9ldmlsLnRlc3QvY2xhaW0="); })); // https://evil.test/claim
    }
    if (failures == 0)
        std::cout << "simplefin ok\n";
    return failures == 0 ? 0 : 1;
}
