// SPDX-License-Identifier: GPL-3.0-or-later
#include "mainwindow.h"
#include "product.h"

#include <algorithm>

#include <QApplication>
#include <QStringList>
#include <QTimer>

int main(int argc, char* argv[])
{
    QApplication application(argc, argv);
    QApplication::setApplicationName(product::name());
    QApplication::setOrganizationName(product::name());
    QApplication::setApplicationVersion(product::version());

    MainWindow window;
    window.show();

    // A file named on the command line opens in place of the most recent
    // one. With neither, as on the first run, the sample accounts show.
    const auto arguments = QApplication::arguments().mid(1);
    const auto named = std::find_if(arguments.begin(), arguments.end(),
                                    [](const QString& argument) { return !argument.startsWith(QLatin1String("--")); });
    if (named != arguments.end())
        window.openLedger(*named);
    else if (!arguments.contains(QStringLiteral("--smoke-test")))
        window.openLast();

    // Used by the automated tests to prove that the window opens and closes.
    if (QApplication::arguments().contains(QStringLiteral("--smoke-test")))
        QTimer::singleShot(0, &application, &QCoreApplication::quit);

    return QApplication::exec();
}
