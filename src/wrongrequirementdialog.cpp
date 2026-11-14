/*
 * SPDX-FileCopyrightText: 2026 Project LemonLime
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "wrongrequirementdialog.h"
#include "base/settings.h"
#include "core/datagenerator.h"
#include <QCheckBox>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QStringList>
#include <QTableWidget>
#include <QVBoxLayout>

namespace {
QString verdictAbbreviation(int verdict) {
	switch (verdict) {
		case DataGenerator::WrongSolution::Accepted:
			return QStringLiteral("AC");
		case DataGenerator::WrongSolution::WrongAnswer:
			return QStringLiteral("WA");
		case DataGenerator::WrongSolution::RuntimeError:
			return QStringLiteral("RE");
		case DataGenerator::WrongSolution::TimeLimitExceeded:
			return QStringLiteral("TLE");
		case DataGenerator::WrongSolution::MemoryLimitExceeded:
			return QStringLiteral("MLE");
	}

	return QString();
}

QString verdictFullName(int verdict) {
	switch (verdict) {
		case DataGenerator::WrongSolution::Accepted:
			return QStringLiteral("Accepted");
		case DataGenerator::WrongSolution::WrongAnswer:
			return QStringLiteral("Wrong Answer");
		case DataGenerator::WrongSolution::RuntimeError:
			return QStringLiteral("Runtime Error");
		case DataGenerator::WrongSolution::TimeLimitExceeded:
			return QStringLiteral("Time Limit Exceeded");
		case DataGenerator::WrongSolution::MemoryLimitExceeded:
			return QStringLiteral("Memory Limit Exceeded");
	}

	return QString();
}

ResultState verdictResultState(int verdict) {
	switch (verdict) {
		case DataGenerator::WrongSolution::Accepted:
			return CorrectAnswer;
		case DataGenerator::WrongSolution::WrongAnswer:
			return WrongAnswer;
		case DataGenerator::WrongSolution::RuntimeError:
			return RunTimeError;
		case DataGenerator::WrongSolution::TimeLimitExceeded:
			return TimeLimitExceeded;
		case DataGenerator::WrongSolution::MemoryLimitExceeded:
			return MemoryLimitExceeded;
	}

	return CorrectAnswer;
}
} // namespace

WrongRequirementDialog::WrongRequirementDialog(const QString &wrongName, int weight, const QList<Row> &rows,
                                               const QMap<QString, int> &requirements, QWidget *parent)
    : QDialog(parent), rows(rows) {
	setWindowTitle(tr("Wrong Solution Requirements (%1, weight %2)").arg(wrongName).arg(weight));
	setModal(true);

	auto *layout = new QVBoxLayout(this);

	auto *hint = new QLabel(tr("Select one or more test points, then click \"Modify Selected\" to choose which "
	                           "verdicts count as matched. Check All, Uncheck All and Invert apply to the "
	                           "selected test points, or to all of them when nothing is selected."),
	                        this);
	hint->setWordWrap(true);
	layout->addWidget(hint);

	table = new QTableWidget(this);
	table->setColumnCount(4);
	table->setRowCount(rows.size());
	table->setHorizontalHeaderLabels({tr("Test Point"), tr("Input"), tr("Output"), tr("Requirement")});
	table->verticalHeader()->setVisible(false);
	table->setEditTriggers(QAbstractItemView::NoEditTriggers);
	table->setSelectionBehavior(QAbstractItemView::SelectRows);
	table->setSelectionMode(QAbstractItemView::ExtendedSelection);
	table->setAlternatingRowColors(true);
	table->setShowGrid(false);

	for (int column = 0; column < 3; column++)
		table->horizontalHeader()->setSectionResizeMode(column, QHeaderView::Stretch);

	table->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Fixed);
	table->setColumnWidth(3, 240);

	for (int row = 0; row < rows.size(); row++) {
		const Row &entry = rows.at(row);
		masks.append(requirements.value(entry.key, DataGenerator::allWrongVerdicts()));

		auto *infoItem = new QTableWidgetItem(entry.info);
		infoItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
		table->setItem(row, 0, infoItem);

		auto *inputItem = new QTableWidgetItem(entry.input);
		inputItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
		table->setItem(row, 1, inputItem);

		auto *outputItem = new QTableWidgetItem(entry.output);
		outputItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
		table->setItem(row, 2, outputItem);

		auto *requirementItem = new QTableWidgetItem;
		requirementItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
		table->setItem(row, 3, requirementItem);
		refreshRow(row);
	}

	auto *body = new QHBoxLayout();
	body->addWidget(table, 1);

	auto *side = new QVBoxLayout();
	modifyButton = new QPushButton(tr("Modify Selected"), this);
	selectAllButton = new QPushButton(tr("Check All"), this);
	clearAllButton = new QPushButton(tr("Uncheck All"), this);
	invertButton = new QPushButton(tr("Invert"), this);
	side->addWidget(modifyButton);
	side->addSpacing(12);
	side->addWidget(selectAllButton);
	side->addWidget(clearAllButton);
	side->addWidget(invertButton);
	side->addStretch();
	body->addLayout(side);
	layout->addLayout(body, 1);

	auto *box = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
	layout->addWidget(box);
	connect(box, &QDialogButtonBox::accepted, this, &QDialog::accept);
	connect(box, &QDialogButtonBox::rejected, this, &QDialog::reject);
	connect(modifyButton, &QPushButton::clicked, this, &WrongRequirementDialog::modifySelected);
	connect(selectAllButton, &QPushButton::clicked, this, [this] { applyToRows(ApplyMode::SelectAll); });
	connect(clearAllButton, &QPushButton::clicked, this, [this] { applyToRows(ApplyMode::ClearAll); });
	connect(invertButton, &QPushButton::clicked, this, [this] { applyToRows(ApplyMode::Invert); });
	connect(table, &QTableWidget::doubleClicked, this, [this] { modifySelected(); });
	connect(table, &QTableWidget::itemSelectionChanged, this, &WrongRequirementDialog::updateButtons);

	updateButtons();
	resize(900, 460);
}

QMap<QString, int> WrongRequirementDialog::requirements() const {
	QMap<QString, int> result;

	for (int row = 0; row < rows.size(); row++)
		result.insert(rows.at(row).key, masks.value(row, DataGenerator::allWrongVerdicts()));

	return result;
}

QString WrongRequirementDialog::maskText(int mask) const {
	QStringList names;

	for (int verdict = 0; verdict < DataGenerator::WrongSolution::VerdictCount; verdict++)
		if (mask & (1 << verdict))
			names.append(verdictAbbreviation(verdict));

	return names.isEmpty() ? tr("None") : names.join(QStringLiteral(", "));
}

void WrongRequirementDialog::refreshRow(int row) {
	QTableWidgetItem *item = table->item(row, 3);

	if (! item)
		return;

	const int mask = masks.value(row, DataGenerator::allWrongVerdicts());
	item->setText(maskText(mask));
	item->setToolTip(tr("The weight is earned on this test point when the wrong solution ends with one of the "
	                    "listed verdicts; \"None\" never matches."));
}

QList<int> WrongRequirementDialog::selectedRows() const {
	QList<int> rows;

	for (int row = 0; row < table->rowCount(); row++)
		if (table->selectionModel()->isRowSelected(row, QModelIndex()))
			rows.append(row);

	return rows;
}

QList<int> WrongRequirementDialog::targetRows() const {
	QList<int> rows = selectedRows();

	if (rows.isEmpty())
		for (int row = 0; row < table->rowCount(); row++)
			rows.append(row);

	return rows;
}

void WrongRequirementDialog::updateButtons() {
	if (modifyButton)
		modifyButton->setEnabled(! selectedRows().isEmpty());
}

void WrongRequirementDialog::applyToRows(ApplyMode mode) {
	const int all = DataGenerator::allWrongVerdicts();

	for (int row : targetRows()) {
		int mask = masks.value(row, all);

		switch (mode) {
			case ApplyMode::SelectAll:
				mask = all;
				break;
			case ApplyMode::ClearAll:
				mask = 0;
				break;
			case ApplyMode::Invert:
				mask ^= all;
				break;
		}

		masks[row] = mask;
		refreshRow(row);
	}
}

void WrongRequirementDialog::modifySelected() {
	const QList<int> target = selectedRows();

	if (target.isEmpty())
		return;

	QDialog dialog(this);
	dialog.setWindowTitle(tr("Modify Requirements"));
	dialog.setMinimumWidth(340);
	auto *layout = new QVBoxLayout(&dialog);
	auto *hint = new QLabel(tr("Checked verdicts count as matched. Check all of them to accept any "
	                           "result; the weight of this wrong solution is earned only when its result "
	                           "is one of the checked ones."),
	                        &dialog);
	hint->setWordWrap(true);
	layout->addWidget(hint);
	layout->addWidget(new QLabel(tr("Applying to %1 test point(s).").arg(target.size()), &dialog));

	const int initial = masks.value(target.first(), DataGenerator::allWrongVerdicts());
	QList<QCheckBox *> boxes;

	for (int verdict = 0; verdict < DataGenerator::WrongSolution::VerdictCount; verdict++) {
		auto *box = new QCheckBox(verdictFullName(verdict), &dialog);
		box->setChecked((initial & (1 << verdict)) != 0);
		QString text;
		QString foreground;
		QString background;
		Settings::setTextAndColor(verdictResultState(verdict), text, foreground, background);
		box->setStyleSheet(QStringLiteral("QCheckBox { background-color: %1; color: %2; padding: 3px 6px; "
		                                  "border-radius: 3px; }")
		                       .arg(background, foreground));
		layout->addWidget(box);
		boxes.append(box);
	}

	auto *box = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
	layout->addWidget(box);
	connect(box, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
	connect(box, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

	if (dialog.exec() != QDialog::Accepted)
		return;

	int mask = 0;

	for (int verdict = 0; verdict < boxes.size(); verdict++)
		if (boxes.at(verdict)->isChecked())
			mask |= 1 << verdict;

	for (int row : target) {
		masks[row] = mask;
		refreshRow(row);
	}
}
