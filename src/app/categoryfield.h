// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

class QEvent;
class QLineEdit;
class QObject;
class QWidget;
class RegisterModel;

// The category field, in the register and the Split window: it completes
// over the categories, then the accounts a transfer can go to, typed with
// or without the bracket and shown as "[Card]", and opens a short list of
// what matches as you type. `keys` filters the field's keys and the list's:
// its eventFilter passes them to categoryKey() first.
QLineEdit* makeCategoryField(QWidget* parent, const RegisterModel& model, QObject* keys);

// The payee field, in the register: it completes over the payees used in
// the last 12 months, and opens a short list of what matches as you type.
QLineEdit* makePayeeField(QWidget* parent, const RegisterModel& model, QObject* keys);

// In a category field, ":" accepts the completed name, as in Quicken:
// "Char" showing "Charity" becomes "Charity:", so C, h, a, r, :, C, a
// reaches "Charity:Cash Contrib". True when it took the key.
bool categoryKey(QObject* object, QEvent* event);

// Whether `object` is a category or payee field's list of matches, which
// gets only categoryKey(): the rest of its keys are its own.
bool isCategoryList(QObject* object);
