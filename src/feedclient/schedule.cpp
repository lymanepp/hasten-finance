// SPDX-License-Identifier: GPL-3.0-or-later
#include "feedclient/schedule.h"
#include "core/feed.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QSaveFile>
#include <QStandardPaths>

namespace feedclient {
namespace {
QString quoted(QString path)
{
    return "\"" + path.replace("\\", "\\\\").replace("\"", "\\\"").replace("%", "%%")
                       .replace("$", "$$").replace("\n", "\\n").replace("\r", "\\r") + "\"";
}

bool execute(const QString& command, const QStringList& args)
{
    QProcess process;
    process.start(command, args);
    return process.waitForFinished(15000) && process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
}

[[maybe_unused]] void writeUnit(const QString& file, const QByteArray& data)
{
    QSaveFile out(file);
    if (!out.open(QIODevice::WriteOnly) || !out.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner) ||
        out.write(data) != data.size() || !out.commit())
        throw core::FeedError("Cannot save the systemd user unit.");
}
} // namespace

Schedule dailySchedule(const QString& ledger, QTime time)
{
    const auto key = QDir::homePath().toUtf8() + '\0' + ledger.toUtf8();
    const auto name = "hasten-" + QString::fromLatin1(QCryptographicHash::hash(key, QCryptographicHash::Sha256).toHex().left(20));
    QDir bin(QCoreApplication::applicationDirPath());
    QString tool = "hasten-tool";
#ifdef Q_OS_WIN
    tool += ".exe";
#endif
    if (!bin.exists(tool) && bin.exists("../tool/" + tool))
        bin.cd("../tool");
    return {name, QDir::toNativeSeparators(bin.absoluteFilePath(tool)), QDir::toNativeSeparators(ledger), time};
}

QStringList Schedule::windowsArguments() const
{
    if (!time.isValid())
        return {"/Delete", "/TN", name, "/F"};
    return {"/Create", "/TN", name, "/SC", "DAILY", "/ST", time.toString("HH:mm"), "/IT",
            "/TR", "\"" + tool + "\" fetch \"" + ledger + "\"", "/F"};
}

QString Schedule::service() const
{
    return "[Service]\nType=oneshot\nUMask=0077\nExecStart=" + quoted(tool) + " fetch " + quoted(ledger) + "\n";
}

QString Schedule::timer() const
{
    return "[Timer]\nOnCalendar=*-*-* " + time.toString("HH:mm") + ":00\nPersistent=true\n[Install]\nWantedBy=timers.target\n";
}

QString Schedule::description() const
{
#ifdef Q_OS_WIN
    const auto scheduler = QStringLiteral("Windows Task Scheduler");
#else
    const auto scheduler = QStringLiteral("systemd user timer");
#endif
    return scheduler + " " + name + " — " + (time.isValid() ? time.toString("HH:mm") : QStringLiteral("off")) +
           "\n\"" + tool + "\" fetch \"" + ledger + "\"";
}

void registerSchedule(const Schedule& job, const Run& run, const QString& units)
{
    if (!run && job.time.isValid() && !QFileInfo(job.tool).isExecutable())
        throw core::FeedError("Install hasten-tool alongside Hasten before enabling background downloads.");
    const Run invoke = run ? run : Run(execute);
#ifdef Q_OS_WIN
    Q_UNUSED(units)
    if (!invoke("schtasks.exe", job.windowsArguments()))
        throw core::FeedError("Windows Task Scheduler is unavailable or refused the current user's task.");
#elif defined(Q_OS_LINUX)
    const auto systemctl = [&](QStringList args) {
        args.prepend("--user");
        if (!invoke("systemctl", args))
            throw core::FeedError("The systemd user scheduler is unavailable or refused the timer.");
    };
    systemctl({"list-timers"});
    const QDir dir(units.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/systemd/user" : units);
    const auto timer = job.name + ".timer";
    const auto service = dir.filePath(job.name + ".service");
    const auto target = dir.filePath(timer);
    if (!job.time.isValid()) {
        systemctl({"disable", "--now", timer});
        for (const auto& file : {target, service})
            if (QFile::exists(file) && !QFile::remove(file))
                throw core::FeedError("Cannot remove the systemd user units.");
        systemctl({"daemon-reload"});
        return;
    }
    if (!dir.mkpath("."))
        throw core::FeedError("Cannot create the systemd user unit folder.");
    writeUnit(service, job.service().toUtf8());
    writeUnit(target, job.timer().toUtf8());
    systemctl({"daemon-reload"});
    systemctl({"enable", "--now", timer});
    systemctl({"restart", timer});
#else
    Q_UNUSED(invoke)
    Q_UNUSED(units)
    throw core::FeedError("No supported scheduler on this platform.");
#endif
}
} // namespace feedclient
