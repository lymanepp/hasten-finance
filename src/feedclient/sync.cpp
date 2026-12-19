// SPDX-License-Identifier: GPL-3.0-or-later
#include "feedclient/sync.h"
#include "feedclient/credentialstore.h"
#include "core/balances.h"
#include "core/ledger.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QUuid>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <sddl.h>
#endif

namespace feedclient {
namespace {
constexpr auto ownerOnly = QFileDevice::ReadOwner | QFileDevice::WriteOwner;

bool protect(const QString& path, bool directory)
{
#ifdef Q_OS_WIN
    // Qt's POSIX permission flags alone don't restrict a Windows DACL.
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    const auto acl = directory ? L"D:P(A;OICI;FA;;;OW)" : L"D:P(A;;FA;;;OW)";
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(acl, SDDL_REVISION_1, &descriptor, nullptr))
        return false;
    const bool ok = SetFileSecurityW(QDir::toNativeSeparators(path).toStdWString().c_str(),
                                    DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, descriptor) != 0;
    LocalFree(descriptor);
    return ok;
#else
    return QFile::setPermissions(path, directory ? ownerOnly | QFileDevice::ExeOwner : ownerOnly);
#endif
}

QString label(const std::string& id)
{
    // Even a malformed ledger identifier must not inject data into the log.
    return QString::fromLatin1(QCryptographicHash::hash(QByteArray::fromStdString(id),
                                                       QCryptographicHash::Sha256).toHex().left(12));
}

void save(const QDir& dir, const core::FeedRequest& request, const FeedDownload& download)
{
    if (download.responses.empty())
        throw core::FeedError("Missing response.");
    const auto now = QDateTime::currentDateTimeUtc();
    QJsonArray raw;
    for (const auto& response : download.responses)
        raw.append(QString::fromLatin1(QByteArray::fromStdString(response).toBase64()));
    const QJsonObject envelope{{"connection", QString::fromStdString(request.connection.id)},
                               {"first", QString::fromStdString(core::isoDate(request.first))},
                               {"received", now.toString(Qt::ISODateWithMs)}, {"responses", raw}};
    const auto bytes = QJsonDocument(envelope).toJson(QJsonDocument::Compact);
    const auto name = now.toString("yyyyMMddHHmmsszzz-") + QUuid::createUuid().toString(QUuid::WithoutBraces) + ".json";
    // The directory is private. Restrict the temporary file before publishing.
    const auto temp = dir.filePath(name + ".part");
    QFile out(temp);
    if (!out.open(QIODevice::WriteOnly | QIODevice::NewOnly, ownerOnly))
        throw core::FeedError("Cannot create inbox file.");
    if (!protect(temp, false) || out.write(bytes) != bytes.size() || !out.flush()) {
        out.remove();
        throw core::FeedError("Cannot write private inbox file.");
    }
    out.close();
    if (!out.rename(dir.filePath(name))) {
        out.remove();
        throw core::FeedError("Cannot publish inbox file.");
    }
}
} // namespace

FeedDownload fetchSimpleFin(const core::FeedConnection& connection, core::Date first, core::Date last)
{
    return SimpleFinClient(platformCredentialStore(connection.credentialName), connection.id).download(first, last);
}

QStringList fetchEach(const std::vector<core::FeedRequest>& requests, const Fetch& fetch, const Receive& receive,
                      const Failure& failure)
{
    QStringList errors;
    for (const auto& request : requests) {
        try {
            auto download = fetch(request.connection, request.first, request.last);
            if (download.batch.provider != request.connection.id)
                throw core::FeedError("Wrong connection.");
            receive(request, std::move(download));
        } catch (const core::FeedError& error) {
            if (failure)
                failure(request, error.category() == core::FeedError::Category::NeedsSignIn
                    ? core::FeedFailure::NeedsSignIn : core::FeedFailure::DownloadFailed);
            errors << QString("Connection %1 couldn't be reached or its response couldn't be saved.").arg(label(request.connection.id));
        } catch (const core::CredentialError&) {
            if (failure)
                failure(request, core::FeedFailure::DownloadFailed);
            errors << QStringLiteral("credential store locked");
        } catch (const std::exception&) {
            if (failure)
                failure(request, core::FeedFailure::DownloadFailed);
            errors << QString("Connection %1 couldn't be reached or its response couldn't be saved.").arg(label(request.connection.id));
        }
    }
    return errors;
}

QString inboxPath(const QString& ledger)
{
    return ledger + ".inbox";
}

std::vector<std::string> staleConnections(core::Database& db, QDateTime now)
{
    std::vector<std::string> stale;
    const auto requests = core::feedRequests(db, dateOf(now.date()));
    auto last = db.prepare("SELECT last_download FROM feed_sync WHERE provider=?1");
    const auto cutoff = now.toUTC().addSecs(-24 * 60 * 60);
    for (const auto& request : requests) {
        last.reset();
        last.bind(1, request.connection.id);
        const auto downloaded = last.step()
            ? QDateTime::fromString(QString::fromStdString(last.text(0)), Qt::ISODate).toUTC()
            : QDateTime{};
        if (!downloaded.isValid() || downloaded < cutoff)
            stale.push_back(request.connection.id);
    }
    return stale;
}

bool backgroundFetch(const QString& ledger, const Fetch& fetch)
{
    const auto path = QFileInfo(ledger).canonicalFilePath();
    if (path.isEmpty() || !QFileInfo(path).isFile())
        return false;
    QDir dir(inboxPath(path));
    if (QFileInfo(dir.path()).isSymLink() || (!dir.exists() && !QDir().mkdir(dir.path(), ownerOnly | QFileDevice::ExeOwner))
        || !protect(dir.path(), true))
        return false;
    QFile log(dir.filePath("log.txt"));
    if (QFileInfo(log).isSymLink() || !log.open(QIODevice::Append, ownerOnly) || !protect(log.fileName(), false))
        return false;
    QStringList entries;
    bool ok = false;
    try {
        std::vector<core::FeedRequest> requests;
        {
            core::Database db(path.toStdString(), core::Database::Mode::Inspect);
            core::Ledger snapshot(db);
            requests = core::feedRequests(db, dateOf(QDate::currentDate()));
        } // release the snapshot before waiting for the network
        if (requests.empty())
            entries << "no active connections";
        const auto errors = fetchEach(requests, fetch, [&](const auto& request, FeedDownload download) {
            save(dir, request, download);
            qsizetype count = 0;
            for (const auto& account : download.batch.accounts)
                count += static_cast<qsizetype>(account.items.size());
            entries << QString("connection=%1 items=%2").arg(label(request.connection.id)).arg(count);
        });
        entries.append(errors);
        const bool locked = !errors.empty() && std::all_of(errors.begin(), errors.end(), [](const QString& error) {
            return error == QStringLiteral("credential store locked");
        });
        ok = errors.empty() || locked;
    } catch (const std::exception&) {
        entries << "cannot read ledger";
    }
    const auto line = (QDateTime::currentDateTimeUtc().toString(Qt::ISODate) + " " + entries.join(" | ") + "\n").toUtf8();
    return log.write(line) == line.size() && log.flush() && ok;
}

Summary drainInbox(core::Database& db, const QString& ledger)
{
    Summary summary;
    const QDir dir(inboxPath(ledger));
    if (!dir.exists() || QFileInfo(dir.path()).isSymLink())
        return summary;
    const auto active = core::feedRequests(db, dateOf(QDate::currentDate()));
    for (const auto& file : dir.entryInfoList({"*.json"}, QDir::Files | QDir::NoSymLinks, QDir::Name)) {
        QFile input(file.filePath());
        if (!input.open(QIODevice::ReadOnly)) {
            summary.errors << "Unreadable inbox file kept.";
            continue;
        }
        const auto bytes = input.readAll();
        input.close();
        const auto obj = QJsonDocument::fromJson(bytes).object();
        const auto id = obj.value("connection").toString().toStdString();
        const auto first = QDate::fromString(obj.value("first").toString(), Qt::ISODate);
        const auto received = QDateTime::fromString(obj.value("received").toString(), Qt::ISODateWithMs);
        core::FeedBatch batch;
        try {
            std::vector<std::string> raw;
            for (const auto& value : obj.value("responses").toArray())
                raw.push_back(QByteArray::fromBase64(value.toString().toLatin1(), QByteArray::AbortOnBase64DecodingErrors).toStdString());
            if (id.empty() || raw.empty() || !first.isValid() || !received.isValid())
                throw core::FeedError("Malformed envelope.");
            batch = core::parseSimpleFinResponses(raw, id);
        } catch (const std::exception&) {
            summary.errors << (input.rename(input.fileName() + ".bad") ? "Corrupt inbox file kept as .bad."
                                                                       : "Corrupt inbox file kept.");
            continue;
        }
        if (std::none_of(active.begin(), active.end(), [&](const auto& r) { return r.connection.id == id; })) {
            summary.errors << "Inbox file for an unknown or disconnected connection kept.";
            continue;
        }
        try {
            const auto when = std::chrono::system_clock::time_point{std::chrono::milliseconds{received.toMSecsSinceEpoch()}};
            auto result = core::storeDownload(db, batch, when);
            summary.deliveries.push_back({std::move(batch), dateOf(first), std::move(result)});
            if (!input.remove())
                summary.errors << "Stored inbox file could not be removed.";
        } catch (const std::exception&) {
            summary.errors << "Inbox file could not be stored and was kept.";
        }
    }
    return summary;
}

QString Summary::message(core::Database& db) const
{
    QStringList parts;
    std::map<std::int64_t, std::size_t> counts;
    for (const auto& delivery : deliveries) {
        for (const auto& [id, n] : delivery.stored.byAccount)
            counts[id] += n;
        for (const auto& [id, skipped] : delivery.stored.skippedByAccount) {
            auto name = db.prepare("SELECT name FROM account WHERE id=?1");
            name.bind(1, id);
            if (name.step())
                parts << QString("%1 earlier items for %2 weren't added (before %3)")
                             .arg(skipped.count).arg(QString::fromStdString(name.text(0)))
                             .arg(QString::fromStdString(skipped.earliestDate));
        }
        for (const auto& notice : delivery.batch.messages)
            parts << QString::fromStdString(notice);
    }
    for (const auto& [id, n] : counts) {
        auto name = db.prepare("SELECT name FROM account WHERE id=?1");
        name.bind(1, id);
        if (name.step())
            parts << QString("%1 new in %2").arg(n).arg(QString::fromStdString(name.text(0)));
    }
    parts.append(errors);
    return parts.join(" • ");
}
} // namespace feedclient
