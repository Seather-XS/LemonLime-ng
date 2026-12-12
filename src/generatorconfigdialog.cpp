/*
 * SPDX-FileCopyrightText: 2026 Project LemonLime
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "generatorconfigdialog.h"
#include <QDialogButtonBox>
#include <QEvent>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>

GeneratorConfigDialog::GeneratorConfigDialog(QWidget *parent) : QDialog(parent) { buildUi(); }

void GeneratorConfigDialog::buildUi() {
	setModal(true);
	resize(560, 360);

	auto *layout = new QHBoxLayout(this);

	table = new QTableWidget(this);
	table->setColumnCount(4);
	table->verticalHeader()->hide();
	table->horizontalHeader()->setMinimumHeight(25);
	table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);

	for (int column = 1; column < table->columnCount(); column++)
		table->horizontalHeader()->setSectionResizeMode(column, QHeaderView::ResizeToContents);

	table->setEditTriggers(QAbstractItemView::NoEditTriggers);
	table->setSelectionBehavior(QAbstractItemView::SelectRows);
	table->setSelectionMode(QAbstractItemView::ExtendedSelection);
	table->setAlternatingRowColors(true);
	table->setShowGrid(false);
	layout->addWidget(table, 1);

	auto *buttons = new QVBoxLayout();
	buttons->setContentsMargins(0, 0, 0, 0);
	modifyButton = new QPushButton(this);
	resetButton = new QPushButton(this);
	summaryLabel = new QLabel(this);
	summaryLabel->setAlignment(Qt::AlignCenter);
	summaryLabel->setWordWrap(true);
	auto *box = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);

	buttons->addWidget(modifyButton);
	buttons->addWidget(resetButton);
	buttons->addSpacing(8);
	buttons->addWidget(summaryLabel);
	buttons->addStretch();
	buttons->addWidget(box);
	layout->addLayout(buttons);

	connect(modifyButton, &QPushButton::clicked, this, &GeneratorConfigDialog::modifyClicked);
	connect(resetButton, &QPushButton::clicked, this, &GeneratorConfigDialog::resetAll);
	connect(box, &QDialogButtonBox::accepted, this, &QDialog::accept);
	connect(box, &QDialogButtonBox::rejected, this, &QDialog::reject);
	connect(table, &QTableWidget::itemSelectionChanged, this, &GeneratorConfigDialog::updateButtons);
	connect(table, &QTableWidget::itemDoubleClicked, this, &GeneratorConfigDialog::modifyDoubleClicked);

	retranslate();
	updateButtons();
}

void GeneratorConfigDialog::changeEvent(QEvent *event) {
	if (event->type() == QEvent::LanguageChange)
		retranslate();

	QDialog::changeEvent(event);
}

void GeneratorConfigDialog::retranslate() {
	setWindowTitle(tr("Modify Configuration"));
	table->setHorizontalHeaderLabels(
	    {tr("Test Point"), tr("Time Limit (ms)"), tr("Memory Limit (MiB)"), tr("Score")});
	modifyButton->setText(tr("Modify"));
	resetButton->setText(tr("Reset"));
	resetButton->setToolTip(tr("Restore the default time limit, memory limit, and score of every test point."));
	updateSummary();
}

void GeneratorConfigDialog::setTestPoints(const QList<QStringList> &fileNames, int defaultTimeLimit,
                                          int defaultMemoryLimit,
                                          const QList<DataGenerator::TestPoint> &testPoints) {
	rowFiles = fileNames;
	this->defaultTimeLimit = qMax(1, defaultTimeLimit);
	this->defaultMemoryLimit = qMax(1, defaultMemoryLimit);
	assignSettings(testPoints);
}

void GeneratorConfigDialog::assignSettings(const QList<DataGenerator::TestPoint> &testPoints) {
	settings.clear();

	const int count = rowFiles.size();

	if (count <= 0) {
		fillRows();
		return;
	}

	const int totalScore = qMax(100, count);

	for (int index = 0; index < count; index++) {
		DataGenerator::TestPoint value;

		if (index < testPoints.size())
			value = testPoints.at(index);

		if (value.timeLimit <= 0)
			value.timeLimit = defaultTimeLimit;

		if (value.memoryLimit <= 0)
			value.memoryLimit = defaultMemoryLimit;

		if (value.fullScore <= 0)
			value.fullScore = totalScore / count + (index < totalScore % count ? 1 : 0);

		settings.append(value);
	}

	fillRows();
}

void GeneratorConfigDialog::fillRows() {
	const QSignalBlocker blocker(table);
	table->clearContents();
	table->setRowCount(settings.size());

	for (int row = 0; row < settings.size(); row++) {
		const QStringList &files = rowFiles.value(row);
		QString name = tr("#%1").arg(row + 1);

		if (! files.isEmpty()) {
			name += QStringLiteral("  ") + files.first();

			if (files.size() > 1)
				name += QStringLiteral(" ... (%1)").arg(files.size());
		}

		const QString tip = files.isEmpty()
		                        ? tr("Test point %1").arg(row + 1)
		                        : tr("Test point %1:\n%2").arg(row + 1).arg(files.join(QChar('\n')));

		const QList<QString> columns{name, QString::number(settings.at(row).timeLimit),
		                             QString::number(settings.at(row).memoryLimit),
		                             QString::number(settings.at(row).fullScore)};

		for (int column = 0; column < columns.size(); column++) {
			auto *item = new QTableWidgetItem(columns.at(column));
			item->setTextAlignment(column == 0 ? Qt::AlignLeft | Qt::AlignVCenter : Qt::AlignCenter);
			item->setToolTip(tip);
			table->setItem(row, column, item);
		}
	}

	updateSummary();
	updateButtons();
}

void GeneratorConfigDialog::updateSummary() {
	if (! summaryLabel)
		return;

	int total = 0;

	for (const DataGenerator::TestPoint &value : std::as_const(settings))
		total += value.fullScore;

	summaryLabel->setText(tr("Total Score: %1").arg(total));
}

void GeneratorConfigDialog::updateButtons() {
	if (! modifyButton)
		return;

	modifyButton->setEnabled(! selectedRows().isEmpty());
	resetButton->setEnabled(! settings.isEmpty());
}

QList<int> GeneratorConfigDialog::selectedRows() const {
	QList<int> rows;

	if (! table || ! table->selectionModel())
		return rows;

	for (const QModelIndex &index : table->selectionModel()->selectedRows())
		if (! rows.contains(index.row()))
			rows.append(index.row());

	std::sort(rows.begin(), rows.end());
	return rows;
}

void GeneratorConfigDialog::modifyClicked() { modifySelected(); }

void GeneratorConfigDialog::modifyDoubleClicked() {
	if (! table->selectionModel())
		return;

	QList<int> rows;

	for (const QModelIndex &index : table->selectionModel()->selectedRows())
		rows.append(index.row());

	if (rows.size() != 1)
		return;

	modifySelected();
}

void GeneratorConfigDialog::modifySelected() {
	const QList<int> rows = selectedRows();

	if (rows.isEmpty() || rows.first() >= settings.size())
		return;

	DataGenerator::TestPoint value = settings.at(rows.first());

	if (! editTestPoint(&value, rows.size()))
		return;

	for (int row : rows)
		if (row >= 0 && row < settings.size())
			settings[row] = value;

	fillRows();

	if (table->selectionModel()) {
		const QItemSelection selection(table->model()->index(rows.first(), 0),
		                               table->model()->index(rows.last(), 3));
		table->selectionModel()->select(selection, QItemSelectionModel::ClearAndSelect);
	}

	updateButtons();
}

void GeneratorConfigDialog::resetAll() { assignSettings({}); }

bool GeneratorConfigDialog::editTestPoint(DataGenerator::TestPoint *value, int count) {
	QDialog dialog(this);
	dialog.setWindowTitle(count > 1 ? tr("Modify %1 Test Points").arg(count) : tr("Modify Test Point"));

	auto *layout = new QVBoxLayout(&dialog);
	auto *form = new QFormLayout();

	auto *timeSpin = new QSpinBox(&dialog);
	timeSpin->setRange(1, 3600000);
	timeSpin->setSingleStep(100);
	timeSpin->setSuffix(QStringLiteral(" ms"));
	timeSpin->setValue(value->timeLimit);
	form->addRow(tr("Time Limit"), timeSpin);

	auto *memorySpin = new QSpinBox(&dialog);
	memorySpin->setRange(1, 1048576);
	memorySpin->setSingleStep(64);
	memorySpin->setSuffix(QStringLiteral(" MiB"));
	memorySpin->setValue(value->memoryLimit);
	form->addRow(tr("Memory Limit"), memorySpin);

	auto *scoreSpin = new QSpinBox(&dialog);
	scoreSpin->setRange(0, 100000);
	scoreSpin->setValue(value->fullScore);
	form->addRow(tr("Score"), scoreSpin);

	layout->addLayout(form);

	auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
	connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
	connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
	layout->addWidget(buttons);

	if (dialog.exec() != QDialog::Accepted)
		return false;

	value->timeLimit = timeSpin->value();
	value->memoryLimit = memorySpin->value();
	value->fullScore = scoreSpin->value();
	return true;
}

QList<DataGenerator::TestPoint> GeneratorConfigDialog::testPoints() const { return settings; }
