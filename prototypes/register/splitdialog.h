// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "registermodel.h"

#include <QDialog>

class QLabel;
class QTableWidget;

// Edits the category lines of one transaction. The transaction's amount is
// the sum of its lines, so the lines can never disagree with it.
class SplitDialog : public QDialog {
    Q_OBJECT

public:
    SplitDialog(const QString& title, const std::vector<SplitLine>& lines,
                const QStringList& categories, QWidget* parent = nullptr);

    std::vector<SplitLine> lines() const;
    void accept() override;

private:
    void addLine(const SplitLine& line);
    void removeLine();
    void updateTotal();
    // Returns the 1-based number of the first bad line, or 0 if all are good.
    int firstBadLine(std::vector<SplitLine>* out) const;

    QTableWidget* table_;
    QLabel* total_;
};
