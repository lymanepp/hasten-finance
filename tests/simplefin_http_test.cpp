// SPDX-License-Identifier: GPL-3.0-or-later
#include "feedclient/simplefinclient.h"
#include "feedclient/sync.h"
#include "core/ledger.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QHostAddress>
#include <QTemporaryDir>
#include <QTcpServer>
#include <QTcpSocket>
#include <iostream>

namespace {
using namespace std::chrono_literals;
#define CHECK(x) do { if (!(x)) throw std::runtime_error(#x); } while (false)

constexpr auto setupSecret = "SETUP_RECOGNIZABLE_SECRET";
constexpr auto accessSecret = "ACCESS_RECOGNIZABLE_SECRET";
constexpr auto accessUrl = "https://user:ACCESS_RECOGNIZABLE_SECRET@beta-bridge.simplefin.org/simplefin/";
QString capturedLog;

void captureLog(QtMsgType, const QMessageLogContext&, const QString& message)
{
    capturedLog += message + '\n';
}

struct FakeStore final : core::CredentialStore {
    std::optional<std::string> value;
    std::optional<std::string> read() override { return value; }
    void write(const std::string& secret) override { value = secret; }
    void remove() override { value.reset(); }
};

class FakeHttpServer {
public:
    FakeHttpServer(int status, QByteArray body) : status_(status), body_(std::move(body))
    {
        CHECK(server_.listen(QHostAddress::LocalHost));
        QObject::connect(&server_, &QTcpServer::newConnection, [&] {
            socket_ = server_.nextPendingConnection();
            QObject::connect(socket_, &QTcpSocket::readyRead, [&] {
                request_ += socket_->readAll();
                const auto headerEnd = request_.indexOf("\r\n\r\n");
                if (headerEnd < 0) return;
                int contentLength = 0;
                const auto headerLines = request_.left(headerEnd).split('\n');
                for (const auto& line : headerLines) {
                    if (line.toLower().startsWith("content-length:"))
                        contentLength = line.mid(line.indexOf(':') + 1).trimmed().toInt();
                }
                if (request_.size() < headerEnd + 4 + contentLength) return;
                const QByteArray reason = status_ == 200 ? "OK" : (status_ == 429 ? "Too Many Requests" : "Failure");
                const QByteArray response = "HTTP/1.1 " + QByteArray::number(status_) + " " + reason +
                    "\r\nContent-Type: application/json\r\nContent-Length: " + QByteArray::number(body_.size()) +
                    "\r\nConnection: close\r\n\r\n" + body_;
                socket_->write(response);
                socket_->flush();
                socket_->disconnectFromHost();
            });
        });
    }

    QUrl map(const QUrl& requested) const
    {
        QUrl result(QStringLiteral("http://127.0.0.1:%1").arg(server_.serverPort()));
        result.setPath(requested.path());
        result.setQuery(requested.query());
        return result;
    }
    QByteArray request() const { return request_; }
private:
    QTcpServer server_;
    QTcpSocket* socket_ = nullptr;
    int status_;
    QByteArray body_;
    QByteArray request_;
};

std::string setupToken()
{
    const QByteArray url = QByteArray("https://beta-bridge.simplefin.org/simplefin/claim/") + setupSecret;
    return url.toBase64().toStdString();
}

void claimPostsTokenAndStoresAccessUrl()
{
    FakeHttpServer server(200, accessUrl);
    FakeStore credentials;
    feedclient::SimpleFinClient::claim(setupToken(), credentials, [&](const QUrl& url) { return server.map(url); });
    CHECK(credentials.value == accessUrl);
    const auto request = server.request();
    CHECK(request.startsWith("POST /simplefin/claim/SETUP_RECOGNIZABLE_SECRET HTTP/1.1\r\n"));
    CHECK(request.toLower().contains("content-length: 0"));
}

void failedClaimDoesNotStoreOrExposeToken()
{
    FakeHttpServer server(403, QByteArray("revoked token ") + setupSecret + " " + accessUrl);
    FakeStore credentials;
    std::string message;
    try { feedclient::SimpleFinClient::claim(setupToken(), credentials, [&](const QUrl& url) { return server.map(url); }); }
    catch (const core::FeedError& error) { message = error.what(); }
    CHECK(message == "SimpleFIN refused the token: it has been used already, or was revoked. Create a new one.");
    CHECK(message.find(setupSecret) == std::string::npos && message.find(accessSecret) == std::string::npos);
    CHECK(!credentials.value);
}

void testUrlMapperCannotSendSecretsOffLoopback()
{
    FakeStore credentials;
    std::string message;
    try {
        feedclient::SimpleFinClient::claim(setupToken(), credentials, [](const QUrl&) {
            return QUrl(QStringLiteral("http://example.invalid:8080/claim"));
        });
    } catch (const core::FeedError& error) { message = error.what(); }
    CHECK(message == "The test endpoint must be a local HTTP server.");
    CHECK(message.find(setupSecret) == std::string::npos && !credentials.value);
}

void downloadSendsDateRangeAndAuthorization()
{
    FakeHttpServer server(200, R"({"accounts":[{"id":"acct","name":"Everyday Checking","transactions":[]}]})");
    auto credentials = std::make_shared<FakeStore>();
    credentials->value = accessUrl;
    feedclient::SimpleFinClient client(credentials, "simplefin:test", [&](const QUrl& url) { return server.map(url); });
    const auto downloaded = client.download(2026y/std::chrono::February/1, 2026y/std::chrono::February/2);
    CHECK(downloaded.batch.provider == "simplefin:test");
    CHECK(downloaded.batch.accounts.size() == 1);
    const auto request = server.request();
    CHECK(request.startsWith("GET /simplefin/accounts?start-date=1769904000&end-date=1770076800 HTTP/1.1\r\n"));
    const QByteArray authorization = QByteArray("Basic ") + QByteArray("user:ACCESS_RECOGNIZABLE_SECRET").toBase64();
    CHECK(request.contains("Authorization: " + authorization));
}

void errorsAndMalformedJsonDoNotExposeSecrets()
{
    const QByteArray secretBody = QByteArray("https://user:") + accessSecret + "@beta-bridge.simplefin.org/simplefin/ " + setupSecret;
    for (const int status : {429, 500}) {
        FakeHttpServer server(status, secretBody);
        auto credentials = std::make_shared<FakeStore>();
        credentials->value = accessUrl;
        feedclient::SimpleFinClient client(credentials, "simplefin:test", [&](const QUrl& url) { return server.map(url); });
        std::string message;
        try { (void)client.download(2026y/std::chrono::February/1, 2026y/std::chrono::February/1); }
        catch (const core::FeedError& error) { message = error.what(); }
        CHECK(message == "SimpleFIN answered with HTTP " + std::to_string(status) + ".");
        CHECK(message.find(accessSecret) == std::string::npos && message.find(setupSecret) == std::string::npos);
    }
    {
        FakeHttpServer server(200, QByteArray("{\"accounts\":[\"") + accessSecret + " " + setupSecret);
        auto credentials = std::make_shared<FakeStore>();
        credentials->value = accessUrl;
        feedclient::SimpleFinClient client(credentials, "simplefin:test", [&](const QUrl& url) { return server.map(url); });
        std::string message;
        try { (void)client.download(2026y/std::chrono::February/1, 2026y/std::chrono::February/1); }
        catch (const core::FeedError& error) { message = error.what(); }
        CHECK(!message.empty());
        CHECK(message.find(accessSecret) == std::string::npos && message.find(setupSecret) == std::string::npos);
    }
}

void backgroundInboxContainsNoAccessUrlOrCredential()
{
    QTemporaryDir temp;
    CHECK(temp.isValid());
    const auto path = temp.filePath("made-up.hasten");
    core::FeedConnection connection{"simplefin:test", "simplefin", "Hasten/SimpleFIN/simplefin:test"};
    {
        core::Database db(path.toStdString());
        core::Ledger ledger(db);
        core::addFeedConnection(ledger, connection);
    }
    FakeHttpServer server(200, R"({"accounts":[{"id":"acct","name":"Everyday Checking","transactions":[]}]})");
    auto credentials = std::make_shared<FakeStore>();
    credentials->value = accessUrl;
    feedclient::SimpleFinClient client(credentials, connection.id, [&](const QUrl& url) { return server.map(url); });
    CHECK(feedclient::backgroundFetch(path, [&](const auto&, auto first, auto last) { return client.download(first, last); }));
    const QDir inbox(feedclient::inboxPath(path));
    const auto files = inbox.entryList({"*.json"}, QDir::Files);
    CHECK(files.size() == 1);
    QFile file(inbox.filePath(files.front()));
    CHECK(file.open(QIODevice::ReadOnly));
    const auto inboxBytes = file.readAll();
    CHECK(!inboxBytes.contains(accessUrl) && !inboxBytes.contains(accessSecret) && !inboxBytes.contains(setupSecret));
    QFile log(inbox.filePath("log.txt"));
    CHECK(log.open(QIODevice::ReadOnly));
    const auto logBytes = log.readAll();
    CHECK(!logBytes.contains(accessUrl) && !logBytes.contains(accessSecret) && !logBytes.contains(setupSecret));
}
} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    const auto previousHandler = qInstallMessageHandler(captureLog);
    try {
        claimPostsTokenAndStoresAccessUrl();
        failedClaimDoesNotStoreOrExposeToken();
        testUrlMapperCannotSendSecretsOffLoopback();
        downloadSendsDateRangeAndAuthorization();
        errorsAndMalformedJsonDoNotExposeSecrets();
        backgroundInboxContainsNoAccessUrlOrCredential();
        CHECK(!capturedLog.contains(accessUrl) && !capturedLog.contains(accessSecret) && !capturedLog.contains(setupSecret));
    } catch (const std::exception& error) {
        qInstallMessageHandler(previousHandler);
        std::cerr << error.what() << '\n';
        return 1;
    }
    qInstallMessageHandler(previousHandler);
    return 0;
}
