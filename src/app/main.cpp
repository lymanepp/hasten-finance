// SPDX-License-Identifier: GPL-3.0-or-later
#include "mainwindow.h"
#include "product.h"

#include <QApplication>
#include <QTimer>

int main(int argc, char* argv[])
{
    QApplication application(argc, argv);
    QApplication::setApplicationName(product::name());
    QApplication::setApplicationVersion(product::version());

    MainWindow window;
    window.show();

    // Used by the automated tests to prove that the window opens and closes.
    if (QApplication::arguments().contains(QStringLiteral("--smoke-test")))
        QTimer::singleShot(0, &application, &QCoreApplication::quit);

    return QApplication::exec();
}
