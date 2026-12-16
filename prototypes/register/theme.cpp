// SPDX-License-Identifier: GPL-3.0-or-later
#include "theme.h"

#include <QApplication>
#include <QPalette>
#include <QStyleFactory>
#include <QStyleHints>

using namespace Qt::StringLiterals;

namespace theme {
namespace {

const Colors kLight{
    .window = QColor(0xf4f5f7), .base = QColor(0xffffff), .band = QColor(0xf5f7fa),
    .text = QColor(0x1d232b), .dim = QColor(0x555e6a), .grid = QColor(0xe4e8ed),
    .accent = QColor(0x2f6fde), .selection = QColor(0xdae6fb), .negative = QColor(0xc0392b)};

const Colors kDark{
    .window = QColor(0x1c1f24), .base = QColor(0x23272d), .band = QColor(0x282d34),
    .text = QColor(0xe6e9ee), .dim = QColor(0xaeb6c0), .grid = QColor(0x343a42),
    .accent = QColor(0x5b9bff), .selection = QColor(0x2c4772), .negative = QColor(0xff7468)};

Mode currentMode = Mode::System;
Colors active = kLight;

QPalette paletteFor(const Colors& c)
{
    QPalette p;
    p.setColor(QPalette::Window, c.window);
    p.setColor(QPalette::WindowText, c.text);
    p.setColor(QPalette::Base, c.base);
    p.setColor(QPalette::AlternateBase, c.band);
    p.setColor(QPalette::Text, c.text);
    p.setColor(QPalette::Button, c.window);
    p.setColor(QPalette::ButtonText, c.text);
    p.setColor(QPalette::Highlight, c.accent);
    p.setColor(QPalette::HighlightedText, Qt::white);
    p.setColor(QPalette::ToolTipBase, c.base);
    p.setColor(QPalette::ToolTipText, c.text);
    p.setColor(QPalette::PlaceholderText, c.dim);
    p.setColor(QPalette::Link, c.accent);
    p.setColor(QPalette::Mid, c.grid);
    p.setColor(QPalette::Midlight, c.band);
    for (auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText})
        p.setColor(QPalette::Disabled, role, c.dim);
    return p;
}

} // namespace

void apply(Mode mode)
{
    static bool initialized = false;
    if (!initialized) {
        initialized = true;
        QApplication::setStyle(QStyleFactory::create(u"Fusion"_s));
        QObject::connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged,
                         qApp, [] {
                             if (currentMode == Mode::System)
                                 apply(Mode::System);
                         });
    }

    currentMode = mode;
    // Telling Qt the scheme also gives the window frame the matching color.
    auto* hints = QGuiApplication::styleHints();
    hints->setColorScheme(mode == Mode::Light  ? Qt::ColorScheme::Light
                          : mode == Mode::Dark ? Qt::ColorScheme::Dark
                                               : Qt::ColorScheme::Unknown);
    const bool dark = mode == Mode::Dark
        || (mode == Mode::System && hints->colorScheme() == Qt::ColorScheme::Dark);
    active = dark ? kDark : kLight;
    QApplication::setPalette(paletteFor(active));
}

Mode mode() { return currentMode; }
const Colors& colors() { return active; }

} // namespace theme
