// SPDX-License-Identifier: GPL-3.0-or-later
#include "feedclient/sync.h"
#include "feedclient/schedule.h"
#include "core/history.h"
#include "core/ledger.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QLockFile>
#include <QProcess>
#include <QTemporaryDir>
#include <iostream>

namespace {
using namespace std::chrono;
#define CHECK(x) do { if (!(x)) throw std::runtime_error(#x); } while (false)
constexpr auto secret = "https://user:RECOGNIZABLE_SECRET@example.invalid/access";
struct FakeStore final : core::CredentialStore {
    std::optional<std::string> value = secret;
    std::optional<std::string> read() override { return value; }
    void write(const std::string& s) override { value = s; }
    void remove() override { value.reset(); }
};

QByteArray readFile(const QString& path)
{
    QFile file(path);
    CHECK(file.open(QIODevice::ReadOnly));
    return file.readAll();
}
void writeFile(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    CHECK(file.open(QIODevice::WriteOnly));
    CHECK(file.write(bytes) == bytes.size());
}

void scheduled(const QString& path, const QString& dir)
{
    auto job = feedclient::dailySchedule(path, QTime(6, 7));
    job.tool = "/a space/tool";
    const auto args = job.windowsArguments();
    CHECK(args.contains("/IT") && args.contains("06:07") && args.contains("DAILY"));
    CHECK(args.at(args.indexOf("/TR") + 1) == "\"" + job.tool + "\" fetch \"" + job.ledger + "\"");
    CHECK(job.timer().contains("06:07:00") && job.service().contains("\"/a space/tool\" fetch"));
    QStringList commands;
    const auto mock = [&](const QString& program, const QStringList& arguments) {
        commands << program + " " + arguments.join(' ');
        return true;
    };
    feedclient::registerSchedule(job, mock, dir);
#ifdef Q_OS_LINUX
    CHECK(commands.contains("systemctl --user enable --now " + job.name + ".timer"));
    CHECK(readFile(dir + "/" + job.name + ".service") == job.service().toUtf8());
    CHECK(job.service().contains("%%") && job.service().contains("$$"));
#else
    CHECK(commands.front().contains("/Create"));
#endif
    job.time = {};
    CHECK(job.windowsArguments().contains("/Delete"));
    feedclient::registerSchedule(job, mock, dir);
#ifdef Q_OS_LINUX
    CHECK(commands.contains("systemctl --user disable --now " + job.name + ".timer"));
    CHECK(!QFile::exists(dir + "/" + job.name + ".timer"));
#else
    CHECK(commands.back().contains("/Delete"));
#endif
    try {
        feedclient::registerSchedule(job, [](const auto&, const auto&) { return false; }, dir);
        CHECK(false);
    } catch (const core::FeedError&) {}
}

void continuesAfterFailure()
{
    const auto first = core::Date{2026y/March/1};
    const std::vector<core::FeedRequest> requests{
        { {"one", "simplefin", "cred1"}, first, first },
        { {"two", "simplefin", "cred2"}, first, first },
        { {"three", "simplefin", "cred3"}, first, first }
    };
    std::vector<std::string> fetched, received;
    std::vector<std::pair<std::string, core::FeedFailure>> failures;
    const auto errors = feedclient::fetchEach(requests, [&](const auto& connection, auto, auto) {
        fetched.push_back(connection.id);
        if (connection.id == "two")
            throw core::FeedError("fake provider failure", core::FeedError::Category::NeedsSignIn);
        feedclient::FeedDownload download;
        download.batch.provider = connection.id;
        return download;
    }, [&](const auto& request, auto) { received.push_back(request.connection.id); },
    [&](const auto& request, auto failure) { failures.emplace_back(request.connection.id, failure); });
    CHECK(fetched == (std::vector<std::string>{"one", "two", "three"}));
    CHECK(received == (std::vector<std::string>{"one", "three"}));
    CHECK(errors.size() == 1 && !errors.front().contains("fake provider failure"));
    CHECK(failures == (std::vector<std::pair<std::string, core::FeedFailure>>{{"two", core::FeedFailure::NeedsSignIn}}));
}

void syncLedger(const QString& path, const QString& tool)
{
    QLockFile lock(path + ".lock");
    CHECK(lock.tryLock());
    core::Database db(path.toStdString());
    core::Ledger ledger(db);
    const core::FeedConnection connection{"simplefin:test","simplefin","Hasten/SimpleFIN/simplefin:test"};
    core::addFeedConnection(ledger, connection);
    ledger.write([](auto& d) {
        d.exec("INSERT INTO account(id,name,kind) VALUES(1,'House','bank');"
               "INSERT INTO feed_link(provider,external_account_id,account_id,start_date) VALUES('simplefin:test','a',1,'2025-01-01')");
    });
    const auto today = 2026y/March/1;
    CHECK(core::feedRequests(db, today).front().first == core::Date(sys_days(today)-days{89}));
    const auto checkTime = QDateTime::fromString(QStringLiteral("2026-03-01T12:00:00Z"), Qt::ISODate);
    CHECK(feedclient::staleConnections(db, checkTime) == std::vector<std::string>{connection.id});
    db.exec("INSERT INTO feed_sync(provider,last_download) VALUES('simplefin:test','2026-02-28T12:00:01Z')");
    CHECK(feedclient::staleConnections(db, checkTime).empty());
    db.exec("UPDATE feed_sync SET last_download='2026-02-28T11:59:59Z'");
    CHECK(feedclient::staleConnections(db, checkTime) == std::vector<std::string>{connection.id});
    db.exec("DELETE FROM feed_sync");
    const auto before = readFile(path);
    const QDir inbox(feedclient::inboxPath(path));
    FakeStore credentials;
    int calls = 0;
    const auto fetch = [&](const auto& c, core::Date, core::Date) {
        ++calls;
        CHECK(credentials.read() == secret);
        std::vector<std::string> raw{R"({"accounts":[{"id":"a","name":"Private Bank","transactions":[
            {"posted":1769904000,"amount":"5.00","id":"one","description":"Private Shop"}]},{"id":"b","name":"Other"}]})"};
        return feedclient::FeedDownload{raw, core::parseSimpleFinResponses(raw, c.id)};
    };
    CHECK(feedclient::backgroundFetch(path, fetch));
    CHECK(readFile(path) == before && !db.queryInt("SELECT count(*) FROM feed_item"));
    const auto files = inbox.entryList({"*.json"}, QDir::Files);
    CHECK(files.size() == 1);
    const auto name = inbox.filePath(files.front());
#ifndef Q_OS_WIN
    CHECK(!(QFile::permissions(name) & (QFile::ReadOther | QFile::ReadGroup)));
#endif
    const auto bytes = readFile(name);
    CHECK(!bytes.contains("RECOGNIZABLE_SECRET"));
    auto first = feedclient::drainInbox(db, path);
    CHECK(first.errors.empty() && first.deliveries.size() == 1 && !QFile::exists(name));
    CHECK(first.deliveries.front().stored.newAccounts.size() == 1);
    CHECK(first.message(db).contains("1 new in House"));
    auto house = db.prepare("SELECT id FROM account WHERE name='House'");
    CHECK(house.step());
    first.deliveries.front().stored.skippedByAccount[house.integer(0)] = {2, "2026-01-01"};
    CHECK(first.message(db).contains("2 earlier items for House weren't added (before 2026-01-01)"));
    CHECK(core::feedRequests(db,today).front().first == 2026y/January/25);
    CHECK(!db.queryInt("SELECT count(*) FROM txn"));
    writeFile(name, bytes); // Crash after commit, before delete.
    CHECK(feedclient::drainInbox(db, path).deliveries.at(0).stored.added == 0);
    CHECK(db.queryInt("SELECT count(*) FROM feed_item") == 1);
    CHECK(feedclient::drainInbox(db, path).deliveries.empty());
    writeFile(name, "broken");
    CHECK(!feedclient::drainInbox(db, path).errors.empty() && QFile::exists(name + ".bad"));
    auto unknown = bytes;
    writeFile(name, unknown.replace("simplefin:test", "unknown"));
    CHECK(!feedclient::drainInbox(db, path).errors.empty() && QFile::exists(name));
    writeFile(name, bytes);
    db.exec("CREATE TRIGGER refuse_sync BEFORE INSERT ON feed_sync BEGIN SELECT raise(ABORT,'fail'); END");
    CHECK(!feedclient::drainInbox(db, path).errors.empty() && QFile::exists(name));
    db.exec("DROP TRIGGER refuse_sync");
    CHECK(!feedclient::backgroundFetch(path, [](const auto&, auto, auto) -> feedclient::FeedDownload {
        throw core::FeedError(secret);
    }));
    const auto beforeLocked = inbox.entryList({"*.json"}, QDir::Files).size();
    CHECK(feedclient::backgroundFetch(path, [](const auto&, auto, auto) -> feedclient::FeedDownload {
        throw core::CredentialError(core::CredentialError::Reason::Unavailable, "keyring locked");
    }));
    CHECK(inbox.entryList({"*.json"}, QDir::Files).size() == beforeLocked);
    auto log = readFile(inbox.filePath("log.txt"));
    CHECK(log.contains("items=1") && log.contains("credential store locked") && !log.contains("Private") &&
          !log.contains("RECOGNIZABLE_SECRET") && !log.contains("https"));
    ledger.write([](auto& d) {
        d.exec("INSERT INTO txn(id,account_id,date,cleared) VALUES(1,1,'2026-02-01',1);"
               "INSERT INTO split(txn_id,seq,amount) VALUES(1,0,500); INSERT INTO feed_match VALUES(1,1)");
    });
    const auto group = core::nextUndo(db)->group;
    try {
        core::disconnectFeed(ledger, connection, [](const auto&) { throw core::FeedError("locked"); });
        CHECK(false);
    } catch (const core::FeedError&) {}
    CHECK(core::latestFeedConnection(db) && core::nextUndo(db)->group == group);
    core::disconnectFeed(ledger, connection, [&](const auto&) { credentials.remove(); });
    CHECK(!credentials.read() && !core::latestFeedConnection(db));
    CHECK(core::nextUndo(db)->group == group);
    CHECK(db.queryInt("SELECT count(*) FROM change_log WHERE table_name='feed_connection' "
                      "AND json_extract(after,'$.disconnected') IS NOT NULL") == 1);
    CHECK(db.queryInt("SELECT count(*) FROM feed_link JOIN feed_item USING(provider) JOIN feed_match ON feed_item_id=feed_item.id") == 1);
    CHECK(!feedclient::drainInbox(db, path).errors.empty() && QFile::exists(name));
    CHECK(feedclient::backgroundFetch(path, fetch) && calls == 1);
    const auto frozen = readFile(path);
    CHECK(QProcess::execute(tool, {"fetch",path}) == 0);
    CHECK(readFile(path) == frozen && readFile(inbox.filePath("log.txt")).contains("no active connections"));
}
} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    try {
        QTemporaryDir temp;
        CHECK(temp.isValid());
        const auto path = temp.filePath("My 10% $book.hasten");
        scheduled(path, temp.filePath("units"));
        continuesAfterFailure();
        syncLedger(path, app.arguments().at(1));
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
    return 0;
}
