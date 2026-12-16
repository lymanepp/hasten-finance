// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QColor>

// One custom look, light and dark, the same on Linux and Windows.
namespace theme {

enum class Mode { System, Light, Dark };

struct Colors {
    QColor window, base, band, text, dim, grid, accent, selection, negative;
};

void apply(Mode mode);
Mode mode();
const Colors& colors();

} // namespace theme
