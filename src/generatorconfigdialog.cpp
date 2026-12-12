/*
 * SPDX-FileCopyrightText: 2026 Project LemonLime
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "generatorconfigdialog.h"
#include "core/task.h"
#include "core/testcase.h"
#include "exttestcasetable.h"
#include "exttestcaseupdaterdialog.h"
#include <QDialogButtonBox>
#include <QEvent>
#include <QGridLayout>
#include <QIcon>
#include <QPushButton>
#include <QVBoxLayout>

#include <algorithm>

GeneratorConfigDialog::GeneratorConfigDialog(const Settings *settings, QWidget *parent)
    : QDialog(parent), editSettings(settings) {
	displayTask = new Task(this);
	buildUi();
}

void GeneratorConfigDialog::buildUi() {
	setWindowIcon(QIcon(QStringLiteral(":/icon/icon.png")));
	resize(800, 512);

	auto *layout = new QGridLayout(this);
	table = new ExtTestCaseTable(this);
	layout->addWidget(table, 0, 0);

	auto *buttons = new QVBoxLayout();
	modifyButton = new QPushButton(this);

	buttons->addWidget(modifyButton);
	buttons->addStretch();
	layout->addLayout(buttons, 0, 1);

	auto *buttonBox = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
	layout->addWidget(buttonBox, 1, 0, 1, 2);

	connect(buttonBox, &QDialogButtonBox::accepted, this, &QDialog::accept);
	connect(buttonBox, &QDialogButtonBox::rejected, this, &QDialog::reject);
	connect(modifyButton, &QPushButton::clicked, this, &GeneratorConfigDialog::modifySelected);
	connect(table, &ExtTestCaseTable::testCaseSelectionChanged, this,
	        &GeneratorConfigDialog::whenSelectionChanged);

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
	modifyButton->setText(tr("Modify"));
	updateButtons();
}

void GeneratorConfigDialog::setTestPoints(const QList<QStringList> &inputFiles,
                                          const QList<QStringList> &outputFiles, int defaultTimeLimit,
                                          int defaultMemoryLimit,
                                          const QList<DataGenerator::TestPoint> &testPoints) {
	this->inputFiles = inputFiles;
	this->outputFiles = outputFiles;
	this->defaultTimeLimit = qMax(1, defaultTimeLimit);
	this->defaultMemoryLimit = qMax(1, defaultMemoryLimit);
	assignSettings(testPoints);
}

void GeneratorConfigDialog::assignSettings(const QList<DataGenerator::TestPoint> &testPoints) {
	settings.clear();

	const int count = inputFiles.size();

	if (count <= 0) {
		rebuildTable();
		return;
	}

	const int totalScore = qMax(100, count);
	// A list of another size belongs to a different number of test points: start over.
	const bool reuse = testPoints.size() == count;

	for (int index = 0; index < count; index++) {
		DataGenerator::TestPoint value;

		if (reuse)
			value = testPoints.at(index);

		if (value.timeLimit <= 0)
			value.timeLimit = defaultTimeLimit;

		if (value.memoryLimit <= 0)
			value.memoryLimit = defaultMemoryLimit;

		if (value.fullScore <= 0)
			value.fullScore = totalScore / count + (index < totalScore % count ? 1 : 0);

		settings.append(value);
	}

	rebuildTable();
}

void GeneratorConfigDialog::rebuildTable() {
	while (! displayTask->getTestCaseList().isEmpty())
		displayTask->deleteTestCase(displayTask->getTestCaseList().size() - 1);

	for (int index = 0; index < settings.size(); index++) {
		auto *testCase = new TestCase;
		testCase->setIndex(index + 1);
		testCase->setFullScore(settings.at(index).fullScore);
		testCase->setTimeLimit(settings.at(index).timeLimit);
		testCase->setMemoryLimit(settings.at(index).memoryLimit);

		const QStringList &inputs = inputFiles.value(index);
		const QStringList &outputs = outputFiles.value(index);

		for (int file = 0; file < inputs.size() && file < outputs.size(); file++)
			testCase->addSingleCase(inputs.at(file), outputs.at(file));

		displayTask->addTestCase(testCase);
	}

	table->refreshTask(displayTask);
}

void GeneratorConfigDialog::whenSelectionChanged() { updateButtons(); }

void GeneratorConfigDialog::updateButtons() {
	if (! modifyButton)
		return;

	modifyButton->setEnabled(editSettings != nullptr && ! table->getSelectedHaveSub().isEmpty());
}

void GeneratorConfigDialog::modifySelected() {
	if (! editSettings)
		return;

	QList<int> groups = table->getSelectedHaveSub();
	std::sort(groups.begin(), groups.end());
	groups.erase(std::unique(groups.begin(), groups.end()), groups.end());

	if (groups.isEmpty() || groups.last() >= settings.size())
		return;

	const std::pair<int, int> range = table->getSelectRange();

	if (groups.size() > 1) {
		ExtTestCaseUpdaterDialog dialog(this, displayTask, editSettings, -1, MAY_EDIT, NO_EDIT, MAY_EDIT,
		                                MAY_EDIT, NO_EDIT);

		if (dialog.exec() != QDialog::Accepted)
			return;

		const int score = dialog.getScore();
		const int timeLimit = dialog.getTimeLimit();
		const int memoryLimit = dialog.getMemoryLimit();

		for (int group : groups) {
			if (score != MAY_EDIT)
				settings[group].fullScore = score;

			if (timeLimit != MAY_EDIT)
				settings[group].timeLimit = timeLimit;

			if (memoryLimit != MAY_EDIT)
				settings[group].memoryLimit = memoryLimit;
		}
	} else {
		const int group = groups.first();
		ExtTestCaseUpdaterDialog dialog(this, displayTask, editSettings, group + 1,
		                                settings.at(group).fullScore, NO_EDIT, settings.at(group).timeLimit,
		                                settings.at(group).memoryLimit, NO_EDIT);

		if (dialog.exec() != QDialog::Accepted)
			return;

		settings[group].fullScore = dialog.getScore();
		settings[group].timeLimit = dialog.getTimeLimit();
		settings[group].memoryLimit = dialog.getMemoryLimit();
	}

	rebuildTable();
	table->modifySelected(range.first, range.second);
	updateButtons();
}

QList<DataGenerator::TestPoint> GeneratorConfigDialog::testPoints() const { return settings; }
