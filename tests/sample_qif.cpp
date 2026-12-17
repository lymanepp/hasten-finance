// SPDX-License-Identifier: GPL-3.0-or-later
#include "sample_qif.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

using namespace std::chrono;

namespace sample {
namespace {

// The standard library's distributions differ between compilers, so the
// same seed would give different files on Linux and Windows. This doesn't.
class Random {
public:
    explicit Random(std::uint64_t seed) : state_(seed) {}
    std::uint64_t next()
    {
        std::uint64_t z = (state_ += 0x9E3779B97F4A7C15ULL);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        return z ^ (z >> 31);
    }
    // In [0, n).
    int below(int n) { return static_cast<int>(next() % static_cast<std::uint64_t>(n)); }
    std::int64_t between(std::int64_t lo, std::int64_t hi) { return lo + static_cast<std::int64_t>(next() % static_cast<std::uint64_t>(hi - lo + 1)); }
    bool chance(int percent) { return below(100) < percent; }

private:
    std::uint64_t state_;
};

constexpr std::array kAdjectives = {"Corner", "Main Street", "Golden", "Riverside", "Village", "Summit",
                                    "Harbor", "Maple", "Union", "Pioneer", "Lakeside", "Northern",
                                    "Liberty", "Cedar", "Sunrise", "Valley", "Eagle", "Granite",
                                    "Prairie", "Coastal", "Heritage", "Oak", "Metro", "Bright",
                                    "Silver", "Hometown", "Red Barn", "Blue Sky", "Evergreen", "Central"};
constexpr std::array kNouns = {"Grocery", "Cafe", "Hardware", "Pharmacy", "Fuel", "Books", "Bakery",
                               "Dental", "Electric", "Water", "Insurance", "Auto Repair", "Pizza",
                               "Market", "Outfitters", "Florist", "Clinic", "Cinema", "Garden", "Diner"};
constexpr std::array kParents = {"Auto", "Bills", "Clothing", "Dining", "Education", "Entertainment",
                                 "Gifts", "Groceries", "Healthcare", "Home", "Household", "Insurance",
                                 "Kids", "Leisure", "Medical", "Misc", "Personal Care", "Pets",
                                 "Shopping", "Subscriptions", "Taxes", "Travel", "Utilities", "Charity",
                                 "Fees", "Hobbies", "Office", "Garden", "Fitness", "Electronics",
                                 "Books", "Music", "Sports", "Repairs", "Furniture", "Postage",
                                 "Salary", "Interest Inc", "Dividend Inc", "Other Inc"};
constexpr int kIncomeParents = 4; // The last four parents.
constexpr std::array kSubs = {"Fuel", "Service", "Supplies", "Online", "Fees", "Gifts", "Other"};

constexpr int kBanks = 30, kCards = 23, kAssets = 26, kLiabilities = 11, kInvestments = 32;
constexpr int kSecurities = 142, kUnlistedSecurities = 20; // Securities with no symbol have no prices.

const sys_days kFirst = sys_days{1992y / January / 2};
const sys_days kLast = sys_days{2026y / December / 15};
const int kDays = static_cast<int>((kLast - kFirst).count());

struct Line {
    std::string category; // Or empty for a transfer.
    int transfer = -1;
    std::int64_t cents = 0;
    std::string memo;
};

struct Record {
    int day = 0;
    std::string num, payee, memo;
    char cleared = ' ';
    std::vector<Line> lines;
    // Investment records.
    std::string action, security;
    std::int64_t quantity = 0, price = 0, total = 0, commission = 0; // millionths, millionths, cents, cents
};

struct Account {
    std::string name, type;
    bool investment = false;
    std::vector<Record> records;
    std::vector<int> securities; // Investment accounts.
};

std::string money(std::int64_t cents)
{
    char buf[32];
    const std::int64_t a = cents < 0 ? -cents : cents;
    std::snprintf(buf, sizeof buf, "%s%lld.%02lld", cents < 0 ? "-" : "", static_cast<long long>(a / 100),
                  static_cast<long long>(a % 100));
    return buf;
}

std::string millionths(std::int64_t value)
{
    char buf[40];
    std::snprintf(buf, sizeof buf, "%lld.%06lld", static_cast<long long>(value / 1'000'000),
                  static_cast<long long>(value % 1'000'000));
    std::string s = buf;
    while (s.back() == '0')
        s.pop_back();
    if (s.back() == '.')
        s.pop_back();
    return s;
}

std::string qifDate(int day)
{
    const year_month_day d{kFirst + days{day}};
    const int y = static_cast<int>(d.year());
    char buf[24];
    std::snprintf(buf, sizeof buf, "%u/%2u%c%02d", static_cast<unsigned>(d.month()), static_cast<unsigned>(d.day()),
                  y >= 2000 ? '\'' : '/', y % 100);
    return buf;
}

class Generator {
public:
    explicit Generator(int scale) : scale_(scale) {}

    std::string run()
    {
        makeLists();
        makeAccounts();
        makePrices();
        makeEverydayRecords();
        makeTransfers();
        makeInvestmentRecords();
        return write();
    }

private:
    int scale_;
    Random rnd_{20261216};
    std::vector<std::string> payees_, categories_, tags_, securityNames_, symbols_;
    std::vector<Account> accounts_;
    std::vector<int> banks_, cards_, assets_, liabilities_, investments_;
    // Weekly price of each security from kFirst on, in millionths.
    std::vector<std::vector<std::int64_t>> prices_;
    std::vector<int> priceStart_; // First week with a price line.
    int checkNumber_ = 1001;

    void makeLists()
    {
        for (const char* a : kAdjectives)
            for (const char* n : kNouns)
                payees_.push_back(std::string(a) + " " + n);
        for (std::size_t p = 0; p < kParents.size(); ++p) {
            categories_.push_back(kParents[p]);
            if (p + kIncomeParents < kParents.size())
                for (const char* s : kSubs)
                    categories_.push_back(std::string(kParents[p]) + ":" + s);
        }
        for (int i = 1; i <= 100; ++i)
            tags_.push_back("Tag " + std::to_string(i));
        for (int i = 0; i < kSecurities; ++i) {
            securityNames_.push_back("Sample Fund " + std::to_string(i + 1));
            std::string symbol;
            if (i >= kUnlistedSecurities)
                symbol = {'S', static_cast<char>('A' + i / 26 % 26), static_cast<char>('A' + i % 26), 'X'};
            symbols_.push_back(symbol);
        }
    }

    int add(std::string name, std::string type, bool investment, std::vector<int>& list)
    {
        accounts_.push_back({std::move(name), std::move(type), investment, {}, {}});
        list.push_back(static_cast<int>(accounts_.size() - 1));
        return list.back();
    }

    void makeAccounts()
    {
        for (int i = 0; i < kBanks; ++i)
            add(i == 0 ? "Checking" : i == 1 ? "Joint Savings" : "Bank " + std::to_string(i + 1), "Bank", false, banks_);
        for (int i = 0; i < kCards; ++i)
            add("Card " + std::to_string(i + 1), "CCard", false, cards_);
        for (int i = 0; i < kAssets; ++i)
            add("Asset " + std::to_string(i + 1), "Oth A", false, assets_);
        for (int i = 0; i < kLiabilities; ++i)
            add("Loan " + std::to_string(i + 1), "Oth L", false, liabilities_);
        for (int i = 0; i < kInvestments; ++i) {
            const int a = add("Brokerage " + std::to_string(i + 1), i % 4 == 0 ? "401(k)/403(b)" : "Port", true, investments_);
            for (int k = 0; k < 6; ++k)
                accounts_[static_cast<std::size_t>(a)].securities.push_back(rnd_.below(kSecurities));
        }
    }

    void makePrices()
    {
        const int weeks = kDays / 7 + 1;
        for (int s = 0; s < kSecurities; ++s) {
            std::vector<std::int64_t> path(static_cast<std::size_t>(weeks));
            std::int64_t p = rnd_.between(10, 100) * 1'000'000;
            for (auto& w : path) {
                p = std::max<std::int64_t>(1'000'000, p + p * (rnd_.between(-30, 33)) / 1000);
                w = p / 100 * 100; // Four decimals, as quotes usually have.
            }
            prices_.push_back(std::move(path));
            priceStart_.push_back(rnd_.below(weeks * 4 / 5));
        }
    }

    std::int64_t priceOn(int security, int day) const { return prices_[static_cast<std::size_t>(security)][static_cast<std::size_t>(day / 7)]; }

    int randomDay() { return rnd_.below(kDays + 1); }

    char clearedFor(int day) { return day < kDays - 60 ? 'R' : (rnd_.chance(50) ? 'c' : ' '); }

    std::string category(bool income)
    {
        // Income categories are the last kIncomeParents entries.
        const int n = static_cast<int>(categories_.size());
        std::string c = income ? categories_[static_cast<std::size_t>(n - 1 - rnd_.below(kIncomeParents))]
                               : categories_[static_cast<std::size_t>(rnd_.below(n - kIncomeParents))];
        if (rnd_.chance(10))
            c += "/" + tags_[static_cast<std::size_t>(rnd_.below(static_cast<int>(tags_.size())))];
        return c;
    }

    Record everyday(int day, bool chequing)
    {
        Record r;
        r.day = day;
        r.cleared = clearedFor(day);
        r.payee = payees_[static_cast<std::size_t>(rnd_.below(static_cast<int>(payees_.size())))];
        if (rnd_.chance(15)) {
            const int note = rnd_.below(1000);
            const int noun = rnd_.below(static_cast<int>(kNouns.size()));
            r.memo = "Note " + std::to_string(note) + " " + kNouns[static_cast<std::size_t>(noun)];
        }
        if (chequing && rnd_.chance(20))
            r.num = std::to_string(checkNumber_++);
        const bool income = rnd_.chance(8);
        const int lines = rnd_.chance(20) ? static_cast<int>(rnd_.between(2, 5)) : 1;
        for (int i = 0; i < lines; ++i) {
            const std::int64_t cents = income ? rnd_.between(50'000, 400'000) : -rnd_.between(150, 30'000);
            r.lines.push_back({category(income), -1, cents, lines > 1 && rnd_.chance(30) ? "Part " + std::to_string(i + 1) : ""});
        }
        return r;
    }

    void makeEverydayRecords()
    {
        const auto fill = [&](int account, int count, bool chequing) {
            for (int i = 0; i < count * scale_; ++i)
                accounts_[static_cast<std::size_t>(account)].records.push_back(everyday(randomDay(), chequing));
        };
        const std::array bankCounts = {4300, 5000, 2400};
        for (std::size_t i = 0; i < banks_.size(); ++i)
            fill(banks_[i], i < bankCounts.size() ? bankCounts[i] : 3000 / (kBanks - 3), i == 0);
        const std::array cardCounts = {6800, 6500, 1500};
        for (std::size_t i = 0; i < cards_.size(); ++i)
            fill(cards_[i], i < cardCounts.size() ? cardCounts[i] : 4800 / (kCards - 3), false);
        for (int a : assets_)
            fill(a, 90, false);
        for (int a : liabilities_)
            fill(a, 35, false);

        // A 19-line split, as found in the reference file.
        Record big = everyday(kDays - 400, true);
        big.lines.clear();
        for (int i = 0; i < 19; ++i)
            big.lines.push_back({category(false), -1, -rnd_.between(100, 9'000), "Item " + std::to_string(i + 1)});
        accounts_[static_cast<std::size_t>(banks_[0])].records.push_back(big);
    }

    int bankSide()
    {
        const int r = rnd_.below(10);
        return r < 4 ? banks_[0] : r < 7 ? banks_[1] : banks_[static_cast<std::size_t>(2 + rnd_.below(kBanks - 2))];
    }

    int pick(const std::vector<int>& list, int bigShare)
    {
        // Send `bigShare` percent to the first account in the list.
        return rnd_.chance(bigShare) ? list[0] : list[static_cast<std::size_t>(rnd_.below(static_cast<int>(list.size())))];
    }

    // Moves `cents` from `from` to `to` on `day`, writing both sides.
    void transfer(int from, int to, int day, std::int64_t cents, const std::string& payee)
    {
        const char cleared = clearedFor(day);
        for (const bool out : {true, false}) {
            const int self = out ? from : to, other = out ? to : from;
            Account& account = accounts_[static_cast<std::size_t>(self)];
            Record r;
            r.day = day;
            r.payee = payee;
            r.cleared = cleared;
            if (account.investment) {
                r.action = out ? "XOut" : "XIn";
                r.total = cents;
                r.lines.push_back({"", other, out ? -cents : cents, ""});
            } else {
                r.lines.push_back({"", other, out ? -cents : cents, ""});
            }
            account.records.push_back(std::move(r));
        }
    }

    void makeTransfers()
    {
        // Each random draw is its own statement: the order in which a
        // compiler evaluates function arguments isn't fixed, and the file
        // must be the same everywhere.
        for (int i = 0; i < 7900 * scale_; ++i) {
            const int day = randomDay();
            const int kind = rnd_.below(100);
            int from = 0, to = 0;
            std::int64_t cents = 0;
            const char* payee = "";
            if (kind < 40) {
                from = bankSide();
                to = pick(cards_, 30);
                cents = rnd_.between(2'000, 300'000);
                payee = "Card payment";
            } else if (kind < 63) {
                from = bankSide();
                to = bankSide();
                cents = rnd_.between(1'000, 500'000);
                payee = "Transfer";
            } else if (kind < 83) {
                from = bankSide();
                to = pick(investments_, 25);
                cents = rnd_.between(10'000, 1'000'000);
                payee = "Contribution";
            } else if (kind < 88) {
                from = pick(investments_, 25);
                to = bankSide();
                cents = rnd_.between(10'000, 500'000);
                payee = "Withdrawal";
            } else if (kind < 97) {
                from = bankSide();
                to = pick(liabilities_, 20);
                cents = rnd_.between(20'000, 250'000);
                payee = "Loan payment";
            } else {
                from = bankSide();
                to = pick(assets_, 20);
                cents = rnd_.between(10'000, 2'000'000);
                payee = "Improvement";
            }
            transfer(from, to, day, cents, payee);
        }
        // Remove transfers between an account and itself: they'd read as opening balances.
        for (Account& account : accounts_) {
            const int self = static_cast<int>(&account - accounts_.data());
            std::erase_if(account.records, [&](const Record& r) {
                return r.lines.size() == 1 && r.lines[0].transfer == self && r.payee == "Transfer";
            });
        }
    }

    void makeInvestmentRecords()
    {
        for (std::size_t i = 0; i < investments_.size(); ++i) {
            Account& account = accounts_[static_cast<std::size_t>(investments_[i])];
            const int count = (i == 0 ? 2000 : 4700 / (kInvestments - 1)) * scale_;
            std::vector<int> daysList;
            for (int k = 0; k < count; ++k)
                daysList.push_back(randomDay());
            std::sort(daysList.begin(), daysList.end());
            std::map<int, std::int64_t> held; // millionths
            for (const int day : daysList) {
                const int s = account.securities[static_cast<std::size_t>(rnd_.below(static_cast<int>(account.securities.size())))];
                Record r;
                r.day = day;
                r.cleared = clearedFor(day);
                r.security = securityNames_[static_cast<std::size_t>(s)];
                r.price = priceOn(s, day);
                const int kind = rnd_.below(1000);
                if (kind < 2 && held[s] > 0) {
                    r.action = "StkSplit";
                    r.quantity = 20'000'000; // Quicken writes the ratio times ten: 2 for 1.
                    held[s] *= 2;
                } else if (kind < 330) {
                    r.action = "Buy";
                    r.quantity = rnd_.between(1'000, 100'000) * 1000;
                    r.commission = rnd_.chance(30) ? rnd_.between(0, 1'995) : 0;
                    r.total = (r.quantity / 1000) * (r.price / 100) / 10'000 + r.commission;
                    held[s] += r.quantity;
                } else if (kind < 450 && held[s] > 2'000'000) {
                    r.action = "Sell";
                    r.quantity = held[s] / 2 / 1000 * 1000;
                    r.commission = rnd_.chance(30) ? rnd_.between(0, 1'995) : 0;
                    r.total = (r.quantity / 1000) * (r.price / 100) / 10'000 - r.commission;
                    held[s] -= r.quantity;
                } else if (kind < 700) {
                    r.action = "ReinvDiv";
                    r.quantity = rnd_.between(100, 20'000) * 1000;
                    r.total = (r.quantity / 1000) * (r.price / 100) / 10'000;
                    held[s] += r.quantity;
                } else if (kind < 900) {
                    r.action = "Div";
                    r.price = 0;
                    r.total = rnd_.between(100, 50'000);
                } else if (kind < 970) {
                    r.action = "IntInc";
                    r.security.clear();
                    r.price = 0;
                    r.total = rnd_.between(10, 5'000);
                } else {
                    r.action = "ShrsIn";
                    r.quantity = rnd_.between(1'000, 50'000) * 1000;
                    held[s] += r.quantity;
                }
                account.records.push_back(std::move(r));
            }
        }
    }

    std::string target(const Line& line) const
    {
        return line.transfer >= 0 ? "[" + accounts_[static_cast<std::size_t>(line.transfer)].name + "]" : line.category;
    }

    std::string write()
    {
        std::string out;
        out.reserve(static_cast<std::size_t>(scale_) * 9'000'000 + 6'000'000);
        const auto put = [&](const std::string& line) {
            out += line;
            out += "\r\n";
        };
        put("!Type:Tag");
        for (const auto& t : tags_) {
            put("N" + t);
            put("^");
        }
        put("!Type:Cat");
        const int expenseCount = static_cast<int>(categories_.size()) - kIncomeParents;
        for (int i = 0; i < static_cast<int>(categories_.size()); ++i) {
            put("N" + categories_[static_cast<std::size_t>(i)]);
            put(i < expenseCount ? "E" : "I");
            put("^");
        }
        put("!Option:AutoSwitch");
        put("!Account");
        for (const Account& a : accounts_) {
            put("N" + a.name);
            put("T" + a.type);
            put("^");
        }
        put("!Clear:AutoSwitch");
        put("!Type:Security");
        for (int s = 0; s < kSecurities; ++s) {
            put("N" + securityNames_[static_cast<std::size_t>(s)]);
            if (!symbols_[static_cast<std::size_t>(s)].empty())
                put("S" + symbols_[static_cast<std::size_t>(s)]);
            put("TMutual Fund");
            put("^");
        }
        put("!Option:AutoSwitch");
        for (Account& a : accounts_) {
            std::stable_sort(a.records.begin(), a.records.end(), [](const Record& x, const Record& y) { return x.day < y.day; });
            put("!Account");
            put("N" + a.name);
            put(a.investment ? "TInvst" : "T" + a.type);
            put("^");
            put(a.investment ? "!Type:Invst" : "!Type:" + a.type);
            for (const Record& r : a.records) {
                put("D" + qifDate(r.day));
                if (a.investment) {
                    put("N" + r.action);
                    if (!r.security.empty())
                        put("Y" + r.security);
                    if (r.price)
                        put("I" + millionths(r.price));
                    if (r.quantity)
                        put("Q" + millionths(r.quantity));
                    if (r.total) {
                        put("T" + money(r.total));
                        put("U" + money(r.total));
                    }
                    if (r.commission)
                        put("O" + money(r.commission));
                    if (r.cleared != ' ')
                        put(std::string("C") + (r.cleared == 'R' ? "R" : "c"));
                    if (!r.payee.empty())
                        put("P" + r.payee);
                    if (!r.lines.empty()) {
                        put("L" + target(r.lines[0]));
                        put("$" + money(r.total));
                    }
                    put("^");
                    continue;
                }
                std::int64_t total = 0;
                for (const Line& l : r.lines)
                    total += l.cents;
                put("T" + money(total));
                put("U" + money(total));
                if (r.cleared != ' ')
                    put(std::string("C") + (r.cleared == 'R' ? "R" : "*"));
                if (!r.num.empty())
                    put("N" + r.num);
                put("P" + r.payee);
                if (!r.memo.empty())
                    put("M" + r.memo);
                if (r.lines.size() == 1) {
                    put("L" + target(r.lines[0]));
                } else {
                    put("L--Split--");
                    for (const Line& l : r.lines) {
                        put("S" + target(l));
                        if (!l.memo.empty())
                            put("E" + l.memo);
                        put("$" + money(l.cents));
                    }
                }
                put("^");
            }
        }
        put("!Type:Memorized");
        for (int i = 0; i < 500; ++i) {
            put("KP");
            put("P" + payees_[static_cast<std::size_t>(i) % payees_.size()] + (i >= static_cast<int>(payees_.size()) ? " " + std::to_string(i) : ""));
            put("T-" + money(rnd_.between(100, 20'000)));
            put("L" + category(false));
            put("^");
        }
        put("!Type:Prices");
        for (int s = kUnlistedSecurities; s < kSecurities; ++s) {
            const auto& path = prices_[static_cast<std::size_t>(s)];
            for (std::size_t w = static_cast<std::size_t>(priceStart_[static_cast<std::size_t>(s)]); w < path.size(); ++w) {
                put("\"" + symbols_[static_cast<std::size_t>(s)] + "\"," + millionths(path[w]) + ",\"" + qifDate(static_cast<int>(w) * 7) + "\"");
                put("^");
            }
        }
        return out;
    }
};

} // namespace

std::string generateQif(int scale)
{
    return Generator(scale).run();
}

} // namespace sample
