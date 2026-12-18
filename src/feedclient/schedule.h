// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <QTime>
#include <QStringList>
#include <functional>

namespace feedclient {
using Run = std::function<bool(const QString&, const QStringList&)>;
struct Schedule {
    QString name;
    QString tool;
    QString ledger;
    QTime time; // invalid means remove
    QStringList windowsArguments() const;
    QString service() const;
    QString timer() const;
    QString description() const;
};
Schedule dailySchedule(const QString& ledger, QTime time);
void registerSchedule(const Schedule& job, const Run& run = {}, const QString& units = {});
} // namespace feedclient
