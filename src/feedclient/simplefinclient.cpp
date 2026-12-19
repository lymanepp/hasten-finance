// SPDX-License-Identifier: GPL-3.0-or-later
#include "feedclient/simplefinclient.h"

#include <QByteArray>
#include <QEventLoop>
#include <QHostAddress>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QString>
#include <QUrl>

namespace feedclient {
namespace {

constexpr int kTransferTimeoutMs = 120000;
constexpr qint64 kLargest = 64 * 1024 * 1024; // An answer bigger than this is refused

struct Answer {
    int status = 0;
    QByteArray body;
    bool reached = false;
};

// One request. Only the status and body are used: QNetworkReply's own error
// text names the address, and the address holds the secret.
Answer send(const QUrl& url, const QByteArray& authorization, bool post, const RequestUrlMapper& requestUrlMapper)
{
    QNetworkAccessManager manager;
    const QUrl requestUrl = requestUrlMapper ? requestUrlMapper(url) : url;
    if (requestUrlMapper) {
        QHostAddress host;
        if (requestUrl.scheme() != QStringLiteral("http") || requestUrl.port() < 1 ||
            !host.setAddress(requestUrl.host()) || !host.isLoopback())
            throw core::FeedError("The test endpoint must be a local HTTP server.");
    }
    QNetworkRequest request(requestUrl);
    request.setHeader(QNetworkRequest::UserAgentHeader, QString::fromLatin1(core::kSimpleFinUserAgent));
    if (!authorization.isEmpty())
        request.setRawHeader("Authorization", authorization);
    // A redirect could carry the credentials somewhere else: never followed.
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setTransferTimeout(kTransferTimeoutMs);
    QNetworkReply* reply = post ? manager.post(request, QByteArray()) : manager.get(request);
    QEventLoop loop;
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    loop.exec();
    Answer answer;
    answer.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    answer.reached = answer.status != 0;
    if (reply->bytesAvailable() > kLargest) {
        reply->deleteLater();
        throw core::FeedError("SimpleFIN's answer was too large to use.");
    }
    answer.body = reply->readAll();
    const bool timedOut = reply->error() == QNetworkReply::OperationCanceledError || reply->error() == QNetworkReply::TimeoutError;
    reply->deleteLater();
    if (!answer.reached)
        throw core::FeedError(timedOut ? "SimpleFIN didn't answer in time." : "SimpleFIN couldn't be reached.");
    return answer;
}

// Turns a refusal into a message that is safe to show. A 403 from SimpleFIN's
// firewall looks like one from SimpleFIN, so the two are told apart.
[[noreturn]] void refuse(const Answer& answer, const char* whenRefused, bool storedAccess = false)
{
    if (answer.status == 403 && answer.body.contains("error code: 10"))
        throw core::FeedError("SimpleFIN's firewall turned the request away before it reached SimpleFIN. Nothing was used up.");
    if (answer.status == 403 && storedAccess)
        throw core::FeedError(whenRefused, core::FeedError::Category::NeedsSignIn);
    if (answer.status == 403)
        throw core::FeedError(whenRefused);
    if (answer.status == 402)
        throw core::FeedError("SimpleFIN wants payment: the subscription has lapsed.");
    if (answer.status >= 300 && answer.status < 400)
        throw core::FeedError("SimpleFIN redirected the request, which isn't followed.");
    throw core::FeedError("SimpleFIN answered with HTTP " + std::to_string(answer.status) + ".");
}

} // namespace

void SimpleFinClient::claim(const std::string& setupToken, core::CredentialStore& credentials,
                            RequestUrlMapper requestUrlMapper)
{
    const std::string claimUrl = core::claimUrlFromToken(setupToken);
    const Answer answer = send(QUrl(QString::fromStdString(claimUrl)), {}, true, requestUrlMapper);
    if (answer.status != 200)
        refuse(answer, "SimpleFIN refused the token: it has been used already, or was revoked. Create a new one.");
    std::string accessUrl = answer.body.trimmed().toStdString();
    try {
        core::checkAccessUrl(accessUrl);
    } catch (const core::FeedError&) {
        throw core::FeedError("SimpleFIN's answer wasn't an access URL. Nothing was stored.");
    }
    credentials.write(accessUrl); // The credential store is the only place it goes
}

FeedDownload SimpleFinClient::download(core::Date first, core::Date last)
{
    const auto secret = credentials_->read();
    if (!secret)
        throw core::FeedError("No SimpleFIN connection is stored. Connect to SimpleFIN first.");
    const core::AccessUrl access = core::parseAccessUrl(*secret);
    const QByteArray authorization =
        "Basic " + (QByteArray::fromStdString(access.user) + ':' + QByteArray::fromStdString(access.password)).toBase64();
    if (connection_.empty())
        throw core::FeedError("No SimpleFIN connection is set up. Connect to SimpleFIN first.");
    FeedDownload result;
    result.batch = core::fetchWindowed(first, last, [&](const core::FetchWindow& window) {
        const core::UnixRange range = core::requestRange(window);
        QUrl url(QString::fromStdString(access.base + "/accounts"));
        url.setQuery(QStringLiteral("start-date=%1&end-date=%2").arg(range.start).arg(range.end));
        const Answer answer = send(url, authorization, false, requestUrlMapper_);
        if (answer.status != 200)
            refuse(answer, "SimpleFIN refused the stored access: the connection was removed or revoked.", true);
        result.responses.push_back(answer.body.toStdString());
        return core::parseSimpleFin(result.responses.back());
    });
    result.batch.provider = connection_;
    return result;
}

} // namespace feedclient
