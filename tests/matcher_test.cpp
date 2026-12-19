// SPDX-License-Identifier: GPL-3.0-or-later
// Renaming rules and the matcher (docs/PLAN.md, phase 4 step 4). All data is
// generated; names and amounts are made up.
#include "core/database.h"
#include "core/matcher.h"
#include "core/rename.h"
#include "core/schema.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <iostream>
#include <string>

namespace {

int failures = 0;

void check(bool ok, const std::string& what)
{
    if (!ok) {
        ++failures;
        std::cerr << "FAILED: " << what << "\n";
    }
}

// Day offsets from 2020-01-01, as YYYY-MM-DD.
std::string day(int offset)
{
    const std::chrono::sys_days d = std::chrono::sys_days{std::chrono::year{2020} / 1 / 1} + std::chrono::days{offset};
    const std::chrono::year_month_day ymd{d};
    char buffer[16];
    std::snprintf(buffer, sizeof buffer, "%04d-%02u-%02u", static_cast<int>(ymd.year()),
                  static_cast<unsigned>(ymd.month()), static_cast<unsigned>(ymd.day()));
    return buffer;
}

struct Fixture {
    core::Database db{":memory:"};
    int nextItem = 1;
    Fixture()
    {
        core::openSchema(db);
        db.exec("INSERT INTO account(id,name,kind) VALUES (1,'Checking','bank'),(2,'Savings','bank')");
    }
    std::int64_t txn(int account, int date, long cents, const std::string& payee, int cleared = 0, int voided = 0)
    {
        auto insert = db.prepare("INSERT INTO txn(account_id,date,payee,cleared,void) VALUES (?1,?2,?3,?4,?5)");
        insert.bind(1, account).bind(2, day(date)).bind(3, payee).bind(4, cleared).bind(5, voided).run();
        const std::int64_t id = db.lastInsertId();
        auto split = db.prepare("INSERT INTO split(txn_id,seq,amount) VALUES (?1,0,?2)");
        split.bind(1, id).bind(2, static_cast<std::int64_t>(cents)).run();
        return id;
    }
    std::int64_t item(int account, int date, long cents, const std::string& description)
    {
        auto insert = db.prepare("INSERT INTO feed_item(account_id,provider,provider_txn_id,posted,amount,description,raw) "
                                 "VALUES (?1,'p',?2,?3,?4,?5,'r')");
        insert.bind(1, account).bind(2, std::to_string(nextItem++)).bind(3, day(date))
            .bind(4, static_cast<std::int64_t>(cents)).bind(5, description).run();
        return db.lastInsertId();
    }
    void match(std::int64_t item, std::int64_t txn)
    {
        db.prepare("INSERT INTO feed_match VALUES (?1,?2)").bind(1, item).bind(2, txn).run();
    }
};

const core::ItemSuggestion* find(const std::vector<core::ItemSuggestion>& all, std::int64_t itemId)
{
    for (const auto& s : all)
        if (s.feedItemId == itemId)
            return &s;
    return nullptr;
}

bool offers(const core::ItemSuggestion& s, std::int64_t txnId)
{
    return std::any_of(s.candidates.begin(), s.candidates.end(), [&](const auto& c) { return c.txnId == txnId; });
}

void renaming()
{
    Fixture f;
    f.db.exec("INSERT INTO category(id,name,kind) VALUES (1,'Food','expense')");
    f.db.exec("INSERT INTO rename_rule(pattern,match_kind,payee,category_id) VALUES "
              "('shopmart','start','Shopmart',1),('shopmart.com','start','Shopmart Online',NULL),"
              "('Shopmart.com Prime','exact','Prime',NULL),('SHOP','start','Shop',NULL)");
    const auto rules = core::loadRenameRules(f.db);
    check(rules.size() == 4, "rules load");
    // Exact beats start; longest start beats shorter; case-insensitive.
    auto r = core::renameDownload(rules, "SHOPMART.COM PRIME");
    check(r.byRule && r.payee == "Prime", "exact wins over start: " + r.payee);
    r = core::renameDownload(rules, "SHOPMART.COM AMZN");
    check(r.payee == "Shopmart Online" && !r.categoryId, "longest start wins: " + r.payee);
    r = core::renameDownload(f.db, "Shopmart mktpl");
    check(r.payee == "Shopmart" && r.categoryId == 1, "start rule with category");
    r = core::renameDownload(rules, "shopping mall");
    check(r.payee == "Shop", "short start rule applies when it is the only one");
    r = core::renameDownload(rules, "SHOPMART.COM PRIME 99");
    check(r.payee == "Shopmart Online", "exact does not match a longer name");
    // No rule: the downloaded name itself (cleaned and capitalized).
    r = core::renameDownload(rules, "DEBIT CARD PURCHASE CORNER CAFE FL");
    check(!r.byRule && r.payee == "Corner Cafe FL" && !r.categoryId, "no rule gives the downloaded name: " + r.payee);
    check(core::renameDownload(std::vector<core::RenameRule>{}, "").payee.empty(), "empty description");
}

void candidateRules()
{
    Fixture f;
    const int posted = 100;
    const auto it = f.item(1, posted, -5000, "WIDGET CO");
    const auto good = f.txn(1, posted - 2, -5000, "Widget");
    const auto zero = f.txn(1, posted - 3, 0, "Widget");
    const auto other = f.txn(1, posted - 2, -5001, "Widget");
    const auto otherAccount = f.txn(2, posted - 2, -5000, "Widget");
    const auto voided = f.txn(1, posted - 2, -5000, "Widget", 0, 1);
    const auto reconciled = f.txn(1, posted - 2, -5000, "Widget", 2);
    const auto edgeBefore = f.txn(1, posted - 30, -5000, "Widget");
    const auto tooEarly = f.txn(1, posted - 31, -5000, "Widget");
    const auto edgeAfter = f.txn(1, posted + 7, -5000, "Widget");
    const auto tooLate = f.txn(1, posted + 8, -5000, "Widget");
    const auto cleared = f.txn(1, posted - 4, -5000, "Widget", 1);
    const auto all = core::suggestMatches(f.db, 1);
    const auto* s = find(all, it);
    check(s && all.size() == 1, "one open item in account 1");
    if (!s)
        return;
    check(offers(*s, good) && offers(*s, zero) && offers(*s, edgeBefore) && offers(*s, edgeAfter) && offers(*s, cleared),
          "valid candidates offered (incl. zero amount, window edges, cleared)");
    check(!offers(*s, other), "different amount hidden");
    check(!offers(*s, otherAccount), "other account hidden");
    check(!offers(*s, voided), "void hidden");
    check(!offers(*s, reconciled), "reconciled hidden");
    check(!offers(*s, tooEarly) && !offers(*s, tooLate), "outside default window hidden");
    // Already matched to another item (this history also narrows the window to its gap).
    Fixture h;
    const auto taken = h.txn(1, 90, -5000, "Widget");
    const auto free = h.txn(1, 91, -5000, "Widget");
    h.match(h.item(1, 90, -5000, "OLD"), taken);
    const auto probe = h.item(1, 92, -5000, "NEW");
    const auto hAll = core::suggestMatches(h.db, 1);
    const auto* hs = find(hAll, probe);
    check(hs && offers(*hs, free) && !offers(*hs, taken), "already matched to another item hidden");
    // Matched and ignored items are not suggested for; other accounts' items neither.
    const auto ignored = f.item(1, posted, -5000, "IGN");
    f.db.exec("INSERT INTO feed_ignore VALUES (" + std::to_string(ignored) + ")");
    const auto elsewhere = f.item(2, posted, -5000, "ELSE");
    const auto matched = f.item(1, posted, -5000, "M");
    f.match(matched, good);
    const auto again = core::suggestMatches(f.db, 1);
    check(again.size() == 1 && !find(again, ignored) && !find(again, elsewhere) && !find(again, matched),
          "ignored, matched and other-account items skipped");
    // good is now taken.
    check(!offers(*find(again, it), good), "txn matched meanwhile is no longer offered");
}

// Deterministic delays between 6 and 24 days for a monthly mailed payment.
int mailedDelay(int month) { return month % 2 ? 24 - (month % 5) : 6 + (month % 7); }

void monthlyMailedBills()
{
    for (const bool withHistory : {true, false}) {
        Fixture f;
        constexpr int months = 20, history = 8;
        std::vector<std::int64_t> txns, items;
        for (int m = 0; m < months; ++m) {
            const int entered = 10 + 30 * m;
            txns.push_back(f.txn(1, entered, -12000, "Power Co"));
            items.push_back(f.item(1, entered + mailedDelay(m), -12000, "CHECK PAYMENT POWER CO"));
            if (withHistory && m < history)
                f.match(items.back(), txns.back());
        }
        // Another payee, same amount, same time: must not confuse the choice.
        const auto gas = f.txn(1, 10 + 30 * 12 + 2, -12000, "Gas Co");
        (void)gas;
        const auto all = core::suggestMatches(f.db, 1);
        int right = 0, auto_ = 0, open = 0;
        for (int m = withHistory ? history : 0; m < months; ++m) {
            ++open;
            const auto* s = find(all, items[m]);
            if (s && s->suggestedTxnId == txns[m]) {
                ++right;
                auto_ += s->outcome == core::MatchOutcome::Suggested;
            }
        }
        check(right == open, std::string("mailed bills paired to the right month, history=") + (withHistory ? "yes" : "no") +
                                 ": " + std::to_string(right) + "/" + std::to_string(open));
        if (withHistory)
            check(auto_ >= open - 2, "with history nearly all are suggested: " + std::to_string(auto_));

        // The greedy rule: nearest date, one row at a time, each txn once.
        std::vector<char> used(months, 0);
        int greedyWrong = 0;
        for (int m = withHistory ? history : 0; m < months; ++m) {
            const int posted = 10 + 30 * m + mailedDelay(m);
            int best = -1, bestGap = 1 << 30;
            for (int t = 0; t < months; ++t) {
                const int gap = std::abs(posted - (10 + 30 * t));
                if (!used[t] && gap < bestGap) {
                    best = t;
                    bestGap = gap;
                }
            }
            used[best] = 1;
            greedyWrong += best != m;
        }
        check(greedyWrong > 0, "greedy nearest-date pairing gets some months wrong here: " + std::to_string(greedyWrong));
    }
}

void directDebits()
{
    Fixture f;
    std::vector<std::int64_t> txns, items;
    for (int m = 0; m < 14; ++m) {
        txns.push_back(f.txn(1, 5 + 30 * m, -1599, "Streamly"));
        items.push_back(f.item(1, 5 + 30 * m, -1599, "STREAMLY INC 800-555-0100"));
        if (m < 6)
            f.match(items.back(), txns.back());
    }
    // A same-day, same-amount debit entered twice on one day: a genuine tie.
    const auto all = core::suggestMatches(f.db, 1);
    int ok = 0;
    for (int m = 6; m < 14; ++m) {
        const auto* s = find(all, items[m]);
        ok += s && s->suggestedTxnId == txns[m] && s->outcome == core::MatchOutcome::Suggested && s->confidence > 0.95;
    }
    check(ok == 8, "same-day direct debits all suggested: " + std::to_string(ok));
    // The window follows the history: a same-amount entry 10 days off is hidden.
    const auto late = f.txn(1, 5 + 30 * 20 - 10, -1599, "Streamly");
    const auto it = f.item(1, 5 + 30 * 20, -1599, "STREAMLY INC");
    const auto after = core::suggestMatches(f.db, 1);
    check(!offers(*find(after, it), late), "history narrows the window");
}

void newPayee()
{
    Fixture f;
    // An account with history of quick payments only; a payee with no history
    // gets the account's window (or the default without any), low confidence.
    const auto it = f.item(1, 100, -4200, "NEW SHOP 123");
    const auto t = f.txn(1, 75, -4200, "New Shop"); // 25 days earlier: inside the wide default window
    auto all = core::suggestMatches(f.db, 1);
    const auto* s = find(all, it);
    check(s && offers(*s, t), "wide window finds a txn 25 days before");
    check(s && s->outcome == core::MatchOutcome::Review && s->confidence < core::kAutoAcceptConfidence && s->confidence > 0,
          "no history: review with low confidence");
    // The only pair on both sides teaches the link: the payee is then the entered one.
    check(s && s->payee == "New Shop", "unique pair teaches the payee");
    // Entered without an amount: offered, and never silently.
    Fixture g;
    const auto item0 = g.item(1, 50, -999, "PHONE BILL");
    const auto blank = g.txn(1, 48, 0, "Phone");
    all = core::suggestMatches(g.db, 1);
    s = find(all, item0);
    check(s && offers(*s, blank) && s->candidates[0].noAmount && s->outcome == core::MatchOutcome::Review,
          "entered-without-amount offered, review only");
    // A real amount beats a blank one.
    const auto exact = g.txn(1, 48, -999, "Phone");
    all = core::suggestMatches(g.db, 1);
    s = find(all, item0);
    check(s && s->suggestedTxnId == exact, "exact amount preferred over blank");
}

void ties()
{
    Fixture f;
    f.item(1, 60, -700, "COFFEE");
    f.txn(1, 58, -700, "Coffee");
    f.txn(1, 58, -700, "Coffee");
    auto s = core::suggestMatches(f.db, 1);
    check(s.size() == 1 && s[0].candidates.size() == 2 && s[0].outcome == core::MatchOutcome::Review &&
              s[0].confidence == 0 && s[0].suggestedTxnId,
          "identical candidates tie: review, confidence 0");
    // Two items competing for one txn.
    Fixture g;
    const auto a = g.item(1, 60, -700, "COFFEE");
    const auto b = g.item(1, 60, -700, "COFFEE");
    const auto only = g.txn(1, 59, -700, "Coffee");
    const auto out = core::suggestMatches(g.db, 1);
    check(out.size() == 2 && find(out, a)->outcome == core::MatchOutcome::Review &&
              find(out, b)->outcome == core::MatchOutcome::Review && offers(*find(out, a), only) && offers(*find(out, b), only),
          "two items for one txn both go to review");
    // Symmetric: two items, two identical txns.
    g.txn(1, 59, -700, "Coffee");
    const auto sym = core::suggestMatches(g.db, 1);
    for (const auto& x : sym)
        check(x.outcome == core::MatchOutcome::Review, "symmetric pairs are not silent");
    // Two items, one txn each, distinguishable by date: both sure.
    Fixture h;
    const auto x1 = h.item(1, 10, -300, "A");
    const auto x2 = h.item(1, 40, -300, "A");
    const auto t1 = h.txn(1, 9, -300, "Aa");
    const auto t2 = h.txn(1, 39, -300, "Aa");
    const auto res = core::suggestMatches(h.db, 1);
    check(find(res, x1)->suggestedTxnId == t1 && find(res, x2)->suggestedTxnId == t2, "distinct dates pair correctly");
}

void edges()
{
    Fixture f;
    check(core::suggestMatches(f.db, 1).empty(), "empty account");
    f.item(1, 100, -100, "LONELY");
    f.txn(1, 100, -999, "Other");
    auto s = core::suggestMatches(f.db, 1);
    check(s.size() == 1 && s[0].outcome == core::MatchOutcome::NoCandidate && s[0].candidates.empty() &&
              !s[0].suggestedTxnId && s[0].confidence == 0,
          "item with no candidates offers Accept only");
    // A void/reconciled-only account leaves nothing.
    f.txn(1, 100, -100, "X", 2);
    f.txn(1, 100, -100, "X", 0, 1);
    s = core::suggestMatches(f.db, 1);
    check(s.size() == 1 && s[0].candidates.empty(), "void and reconciled only: no candidates");
    check(core::suggestMatches(f.db, 2).empty(), "other account has no items");
    check(core::suggestMatches(f.db, 99).empty(), "unknown account");
    // Payee conflict: a known payee with a different-payee candidate is low confidence.
    Fixture g;
    for (int m = 0; m < 4; ++m) {
        const auto t = g.txn(1, 10 * m, -2500, "Gym");
        g.match(g.item(1, 10 * m, -2500, "GYM CLUB"), t);
    }
    const auto next = g.item(1, 100, -2500, "GYM CLUB");
    const auto wrong = g.txn(1, 100, -2500, "Bakery");
    const auto a2 = core::suggestMatches(g.db, 1);
    const auto* s2 = find(a2, next);
    check(s2 && s2->suggestedTxnId == wrong && s2->outcome == core::MatchOutcome::Review, "payee disagreement is reviewed");
    // Rule payee and category come through.
    g.db.exec("INSERT INTO category(id,name,kind) VALUES (1,'Fitness','expense')");
    g.db.exec("INSERT INTO rename_rule(pattern,match_kind,payee,category_id) VALUES ('gym','start','Gym',1)");
    const auto a3 = core::suggestMatches(g.db, 1);
    const auto* s3 = find(a3, next);
    check(s3 && s3->payee == "Gym" && s3->categoryId == 1, "rule payee and category reported");
}

void hugeGroup()
{
    // A group too big to solve exactly is never suggested silently.
    Fixture f;
    for (int i = 0; i < 160; ++i) {
        f.item(1, 1000 + i, -100, "SAME");
        f.txn(1, 1000 + i, -100, "Same");
    }
    const auto all = core::suggestMatches(f.db, 1);
    bool silent = all.size() != 160;
    for (const auto& s : all)
        silent = silent || s.outcome == core::MatchOutcome::Suggested;
    check(!silent, "oversized group goes to review");
}

void replacedFeedIdsKeepTransfersMatchable()
{
    Fixture f;
    f.db.exec("INSERT INTO feed_link(provider,external_account_id,account_id,start_date) VALUES ('p','new-checking-id',1,'2020-01-01'),"
              "('p','savings-id',2,'2020-01-01')");
    f.db.exec("INSERT INTO feed_item(account_id,provider,provider_txn_id,posted,amount,description,raw,external_account_id) "
              "VALUES (1,'p','old-checking-item','2020-02-01',-2500,'TRANSFER TO SAVINGS','r','old-checking-id'),"
              "(2,'p','savings-item','2020-02-01',2500,'TRANSFER FROM CHECKING','r','savings-id')");
    const auto all = core::suggestMatches(f.db, 1);
    const auto found = find(all, f.db.queryInt("SELECT id FROM feed_item WHERE provider_txn_id='old-checking-item'"));
    check(found && found->transfer, "pending downloads kept under a replaced provider ID remain transfer-matchable");
}

void speed()
{
    Fixture f;
    {
        core::Transaction tx(f.db);
        auto insert = f.db.prepare("INSERT INTO txn(account_id,date,payee) VALUES (1,?1,?2)");
        auto split = f.db.prepare("INSERT INTO split(txn_id,seq,amount) VALUES (?1,0,?2)");
        auto it = f.db.prepare("INSERT INTO feed_item(account_id,provider,provider_txn_id,posted,amount,description,raw) "
                               "VALUES (1,'p',?1,?2,?3,?4,'r')");
        auto mt = f.db.prepare("INSERT INTO feed_match VALUES (?1,?2)");
        for (int i = 0; i < 10000; ++i) {
            const int date = i * 1 + (i % 3);
            const long cents = -(1000 + (i % 40) * 100);
            insert.bind(1, day(date / 1)).bind(2, "Payee " + std::to_string(i % 60)).run();
            split.bind(1, f.db.lastInsertId()).bind(2, static_cast<std::int64_t>(cents)).run();
            if (i < 9900 && i % 4 == 0) { // History: matched items with delays
                it.bind(1, std::to_string(i)).bind(2, day(date + i % 9)).bind(3, static_cast<std::int64_t>(cents))
                    .bind(4, "PAYEE " + std::to_string(i % 60)).run();
                mt.bind(1, f.db.lastInsertId()).bind(2, static_cast<std::int64_t>(i + 1)).run();
            } else if (i >= 9900) { // 100 open items
                it.bind(1, std::to_string(i)).bind(2, day(date + i % 9)).bind(3, static_cast<std::int64_t>(cents))
                    .bind(4, "PAYEE " + std::to_string(i % 60)).run();
            }
        }
        tx.commit();
    }
    const auto start = std::chrono::steady_clock::now();
    const auto all = core::suggestMatches(f.db, 1);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    std::printf("matcher speed: %zu items on a 10000-row account: %.1f ms\n", all.size(), ms);
    check(all.size() == 100, "speed fixture has 100 open items");
#ifdef NDEBUG
    check(ms < 100, "10k-row account stays under 100 ms: " + std::to_string(ms));
#endif
}

} // namespace

int main()
{
    try {
        renaming();
        candidateRules();
        monthlyMailedBills();
        directDebits();
        newPayee();
        ties();
        edges();
        hugeGroup();
        replacedFeedIdsKeepTransfersMatchable();
        speed();
    } catch (const std::exception& e) {
        std::cerr << "exception: " << e.what() << "\n";
        return 2;
    }
    if (failures)
        std::cerr << failures << " checks failed\n";
    return failures ? 1 : 0;
}
