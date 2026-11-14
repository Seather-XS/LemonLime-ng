/*
 * SPDX-FileCopyrightText: 2026 Project LemonLime
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <QDialog>
#include <QList>
#include <QMap>
#include <QString>

class QPushButton;
class QTableWidget;

// Per-test-point requirements of one wrong solution: which verdicts count as
// "matched". Every verdict checked means no restriction.
class WrongRequirementDialog : public QDialog {
	Q_OBJECT

  public:
	struct Row {
		QString key;
		QString info;
		QString input;
		QString output;
	};

	WrongRequirementDialog(const QString &wrongName, int weight, const QList<Row> &rows,
	                       const QMap<QString, int> &requirements, QWidget *parent = nullptr);

	QMap<QString, int> requirements() const;

  private:
	enum class ApplyMode { SelectAll, ClearAll, Invert };

	void applyToRows(ApplyMode mode);
	void modifySelected();
	void refreshRow(int row);
	void updateButtons();
	QList<int> selectedRows() const;
	QList<int> targetRows() const;
	QString maskText(int mask) const;

	QList<Row> rows;
	QList<int> masks;
	QTableWidget *table{};
	QPushButton *modifyButton{};
	QPushButton *selectAllButton{};
	QPushButton *clearAllButton{};
	QPushButton *invertButton{};
};
