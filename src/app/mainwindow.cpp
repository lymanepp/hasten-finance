// SPDX-License-Identifier: GPL-3.0-or-later
#include "mainwindow.h"
#include "product.h"

#include <QKeySequence>
#include <QLabel>
#include <QMenuBar>
#include <QMessageBox>

MainWindow::MainWindow(QWidget* parent)
    : QMainWindow(parent)
{
    setWindowTitle(product::name());
    resize(1100, 700);

    QMenu* fileMenu = menuBar()->addMenu(tr("&File"));
    QAction* quit = fileMenu->addAction(tr("&Quit"), this, &QWidget::close);
    quit->setShortcut(QKeySequence::Quit);

    QMenu* helpMenu = menuBar()->addMenu(tr("&Help"));
    helpMenu->addAction(tr("&About %1").arg(product::name()), this, &MainWindow::showAbout);

    auto* placeholder = new QLabel(tr("The register will go here."), this);
    placeholder->setAlignment(Qt::AlignCenter);
    setCentralWidget(placeholder);
}

void MainWindow::showAbout()
{
    QMessageBox::about(this, tr("About %1").arg(product::name()),
        tr("<h3>%1 %2</h3><p>%3</p>"
           "<p>Free software under the GNU General Public License, version 3 or later. "
           "It comes with no warranty.</p>"
           "<p><a href=\"%4\">%4</a></p>"
           "<p>%1 is not affiliated with or endorsed by Quicken Inc. "
           "Quicken is a trademark of its owner.</p>")
            .arg(product::name(), product::version(), product::tagline(), product::url()));
}
