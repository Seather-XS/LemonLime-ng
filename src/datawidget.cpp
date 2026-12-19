/*
 * SPDX-FileCopyrightText: 2026 Project LemonLime
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "datawidget.h"
#include "base/compiler.h"
#include "base/settings.h"
#include "core/contest.h"
#include "core/task.h"
#include "generatorconfigdialog.h"
#include "wrongrequirementdialog.h"
#include <QCheckBox>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHash>
#include <QHeaderView>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QSet>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QSpinBox>
#include <QTableWidget>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <utility>

namespace {
	constexpr int runTimeLimit = 120 * 1000;

	enum RowState { RowPending = 0, RowRunning, RowDone, RowFailed };

	QString stateColor(int state) {
		switch (state) {
			case RowRunning:
				return QStringLiteral("#d39e00");
			case RowDone:
				return QStringLiteral("#2e9e44");
			case RowFailed:
				return QStringLiteral("#d64545");
			default:
				return QStringLiteral("#8c8c8c");
		}
	}

	QString stateText(int state) {
		switch (state) {
			case RowRunning:
				return DataWidget::tr("Generating");
			case RowDone:
				return DataWidget::tr("Finished");
			case RowFailed:
				return DataWidget::tr("Failed");
			default:
				return DataWidget::tr("Not started");
		}
	}

	Compiler *pickCompiler(Settings *settings, const Task *task) {
		if (! settings)
			return nullptr;

		Compiler *fallback = nullptr;

		for (Compiler *compiler : settings->getCompilerList()) {
			if (! compiler || compiler->getCompilerType() != Compiler::Typical)
				continue;

			if (task && task->getCompilerConfiguration(compiler->getCompilerName()) ==
			                QStringLiteral("disable"))
				continue;

			if (! compiler->getSourceExtensions().contains(QStringLiteral("cpp")))
				continue;

			if (compiler->getCompilerName().compare(QStringLiteral("g++"), Qt::CaseInsensitive) == 0)
				return compiler;

			if (! fallback)
				fallback = compiler;
		}

		return fallback;
	}

	QString testPointSignature(const DataGenerator::Options &options) {
		QStringList parts;
		parts.append(options.subtaskMode ? QStringLiteral("s") : QStringLiteral("n"));

		for (int count : options.subtaskCases)
			parts.append(QString::number(count));

		parts.append(QString::number(options.caseCount));
		return parts.join(QChar(','));
	}

	QString escapeCppLiteral(const QString &text) {
		QString escaped = text;
		escaped.replace(QChar('\\'), QStringLiteral("\\\\"));
		escaped.replace(QChar('"'), QStringLiteral("\\\""));
		return escaped;
	}

	// Offset just after the '{' that opens the body of main(), or -1 when there is none.
	int mainBodyOffset(const QString &source) {
		static const QRegularExpression mainPattern(QStringLiteral(R"(\bmain\s*\()"));
		const QRegularExpressionMatch match = mainPattern.match(source);

		if (! match.hasMatch())
			return -1;

		int depth = 0;
		int index = match.capturedEnd() - 1;

		for (; index < source.size(); index++) {
			const QChar ch = source.at(index);

			if (ch == QChar('('))
				depth++;
			else if (ch == QChar(')') && --depth == 0) {
				index++;
				break;
			}
		}

		while (index < source.size()) {
			const QChar ch = source.at(index);

			if (ch.isSpace()) {
				index++;
				continue;
			}

			if (ch == QChar('/') && index + 1 < source.size() && source.at(index + 1) == QChar('/')) {
				while (index < source.size() && source.at(index) != QChar('\n'))
					index++;

				continue;
			}

			if (ch == QChar('/') && index + 1 < source.size() && source.at(index + 1) == QChar('*')) {
				index = source.indexOf(QStringLiteral("*/"), index + 2);

				if (index < 0)
					return -1;

				index += 2;
				continue;
			}

			break;
		}

		if (index >= source.size() || source.at(index) != QChar('{'))
			return -1;

		return index + 1;
	}

	// Redirects stdin/stdout at the start of main() so the source works as a contestant submission.
	QString addFileIo(const QString &source, const QString &inputName, const QString &outputName) {
		QStringList statements;

		if (! inputName.isEmpty())
			statements.append(QStringLiteral("std::freopen(\"%1\", \"r\", stdin);").arg(escapeCppLiteral(inputName)));

		if (! outputName.isEmpty())
			statements.append(
			    QStringLiteral("std::freopen(\"%1\", \"w\", stdout);").arg(escapeCppLiteral(outputName)));

		const int offset = mainBodyOffset(source);

		if (statements.isEmpty() || offset < 0)
			return source;

		QString injected;

		for (const QString &statement : statements)
			injected += QStringLiteral("\n\t") + statement;

		QString result = source;
		result.insert(offset, injected + QChar('\n'));

		if (QRegularExpression(QStringLiteral(R"(#\s*include\s*[<"]cstdio[>"])")).match(result).hasMatch())
			return result;

		static const QRegularExpression anyInclude(QStringLiteral(R"(^[ \t]*#[ \t]*include\b.*$)"),
		                                           QRegularExpression::MultilineOption);
		int lastInclude = -1;
		auto matches = anyInclude.globalMatch(result);

		while (matches.hasNext())
			lastInclude = matches.next().capturedEnd();

		if (lastInclude >= 0)
			result.insert(lastInclude, QStringLiteral("\n#include <cstdio>"));
		else
			result.prepend(QStringLiteral("#include <cstdio>\n\n"));

		return result;
	}

	// Selects whole 3-column test point groups instead of single cells or whole rows.
	class GroupTable : public QTableWidget {
	  public:
		explicit GroupTable(QWidget *parent = nullptr) : QTableWidget(parent) {
			setSelectionBehavior(QAbstractItemView::SelectItems);
			setSelectionMode(QAbstractItemView::ExtendedSelection);
		}

		void selectOnlyGroup(int row, int half) { applyGroups({row * 2 + half}); }

		bool isGroupSelected(int row, int half) const {
			const int group = groupAt(row, half);

			if (group < 0)
				return false;

			const QModelIndex index = model()->index(row, half * 3);
			return selectionModel()->isSelected(index);
		}

		// Drops the selected groups, e.g. when the blank area around the rows is clicked.
		void clearGroups() {
			dragging = false;
			pressPos = QPoint(-1, -1);
			anchor = -1;
			clearSelection();
		}

	  protected:
		void mousePressEvent(QMouseEvent *event) override {
			if (event->button() != Qt::LeftButton) {
				QTableWidget::mousePressEvent(event);
				return;
			}

			const QModelIndex index = indexAt(event->pos());
			const int group = index.isValid() ? groupAt(index.row(), index.column() >= 3 ? 1 : 0) : -1;

			if (group < 0) {
				clearGroups();
				event->accept();
				return;
			}

			if (event->modifiers() & Qt::ControlModifier) {
				QList<int> groups = selectedGroups();

				if (groups.contains(group))
					groups.removeAll(group);
				else
					groups.append(group);

				applyGroups(groups);
				anchor = group;
			} else if (event->modifiers() & Qt::ShiftModifier && anchor >= 0) {
				applyRange(anchor, group);
			} else {
				anchor = group;
				applyGroups({group});
			}

			pressPos = event->pos();
			dragging = true;
			event->accept();
		}

		void mouseMoveEvent(QMouseEvent *event) override {
			if (! dragging || ! (event->buttons() & Qt::LeftButton)) {
				QTableWidget::mouseMoveEvent(event);
				return;
			}

			if (pressPos.x() >= 0)
				applyRubberBand(QRect(pressPos, event->pos()).normalized());

			event->accept();
		}

		void mouseReleaseEvent(QMouseEvent *event) override {
			dragging = false;
			pressPos = QPoint(-1, -1);
			QTableWidget::mouseReleaseEvent(event);
		}

		void mouseDoubleClickEvent(QMouseEvent *event) override {
			if (event->button() == Qt::LeftButton && ! indexAt(event->pos()).isValid()) {
				clearGroups();
				event->accept();
				return;
			}

			QTableWidget::mouseDoubleClickEvent(event);
		}

		void keyPressEvent(QKeyEvent *event) override {
			if (event->key() == Qt::Key_Escape) {
				clearGroups();
				event->accept();
				return;
			}

			QTableWidget::keyPressEvent(event);
		}

	  private:
		int groupAt(int row, int half) const {
			if (row < 0 || row >= rowCount())
				return -1;

			const QTableWidgetItem *item = this->item(row, half * 3);

			if (! item || ! (item->flags() & Qt::ItemIsSelectable))
				return -1;

			return row * 2 + half;
		}

		QList<int> selectedGroups() const {
			QList<int> groups;

			for (int row = 0; row < rowCount(); row++)
				for (int half = 0; half < 2; half++)
					if (isGroupSelected(row, half))
						groups.append(row * 2 + half);

			return groups;
		}

		void applyRange(int anchorGroup, int targetGroup) {
			const int from = qMin(anchorGroup / 2, targetGroup / 2);
			const int to = qMax(anchorGroup / 2, targetGroup / 2);
			QList<int> groups;

			for (int row = from; row <= to; row++)
				for (int half = 0; half < 2; half++)
					if (groupAt(row, half) >= 0)
						groups.append(row * 2 + half);

			applyGroups(groups);
		}

		QRect groupRect(int row, int half) const {
			return visualRect(model()->index(row, half * 3))
			    .united(visualRect(model()->index(row, half * 3 + 2)));
		}

		void applyRubberBand(const QRect &band) {
			QList<int> groups;

			for (int row = 0; row < rowCount(); row++)
				for (int half = 0; half < 2; half++)
					if (groupAt(row, half) >= 0 && band.intersects(groupRect(row, half)))
						groups.append(row * 2 + half);

			applyGroups(groups);
		}

		void applyGroups(const QList<int> &groups) {
			QItemSelection selection;

			for (int group : groups) {
				const int row = group / 2;
				const int half = group % 2;

				if (groupAt(row, half) < 0)
					continue;

				selection.select(model()->index(row, half * 3), model()->index(row, half * 3 + 2));
			}

			selectionModel()->select(selection, QItemSelectionModel::ClearAndSelect);
		}

		int anchor{-1};
		bool dragging{false};
		QPoint pressPos{-1, -1};
	};
}

DataWidget::DataWidget(QWidget *parent) : QWidget(parent) {
	generator = new DataGenerator(this);
	buildUi();
	connect(generator, &DataGenerator::logMessage, this, &DataWidget::appendLog);
	connect(generator, &DataGenerator::statusMessage, this, [this](const QString &text) {
		setStatus(text);
		emit statusChanged(text);
	});

	configTimer = new QTimer(this);
	configTimer->setSingleShot(true);
	configTimer->setInterval(400);
	connect(configTimer, &QTimer::timeout, this, &DataWidget::saveConfig);
}

DataWidget::~DataWidget() {
	if (generateThread) {
		generator->cancel();
		generateThread->wait();
		delete generateThread;
	}
}

void DataWidget::changeEvent(QEvent *event) {
	if (event->type() == QEvent::LanguageChange)
		retranslate();

	QWidget::changeEvent(event);
}

void DataWidget::showEvent(QShowEvent *event) {
	QWidget::showEvent(event);
	refresh();
}

bool DataWidget::eventFilter(QObject *watched, QEvent *event) {
	if ((watched == resultBox || watched == rightPanel || watched == taskBox || watched == taskList) &&
	    event->type() == QEvent::MouseButtonPress && resultTable &&
	    static_cast<QMouseEvent *>(event)->button() == Qt::LeftButton)
		static_cast<GroupTable *>(resultTable)->clearGroups();

	return QWidget::eventFilter(watched, event);
}

void DataWidget::buildUi() {
	auto *layout = new QHBoxLayout(this);
	layout->setContentsMargins(0, 0, 0, 0);

	auto *listBox = new QGroupBox(tr("Tasks"), this);
	taskBox = listBox;
	listBox->setMinimumWidth(176);
	auto *listLayout = new QVBoxLayout(listBox);
	taskList = new QListWidget(listBox);
	listLayout->addWidget(taskList);

	auto *right = new QWidget(this);
	rightPanel = right;
	auto *rightLayout = new QVBoxLayout(right);
	rightLayout->setContentsMargins(0, 0, 0, 0);

	auto *settingsBox = new QGroupBox(tr("Generator Settings"), right);
	auto *form = new QFormLayout(settingsBox);

	patternEdit = new QLineEdit(QStringLiteral("<name><testid>"), settingsBox);
	patternEdit->setToolTip(tr("Placeholders: <name> = task file name, <testid> = test point number, "
	                           "<subid> = subtask number (needs \"Name Files by Subtask\"). "
	                           "<testid> is zero-padded to two digits when naming by subtask. "
	                           "Sample names never use <subid>: it is dropped, and the generator still "
	                           "gets sub_id -1."));
	caseCountEdit = new QLineEdit(QStringLiteral("10"), settingsBox);
	caseCountEdit->setMaximumWidth(110);
	caseCountLabel = new QLabel(tr("Test Point Count"), settingsBox);
	configButton = new QPushButton(tr("Modify Configuration"), settingsBox);

	auto *casesRow = new QWidget(settingsBox);
	auto *casesLayout = new QHBoxLayout(casesRow);
	casesLayout->setContentsMargins(0, 0, 0, 0);
	casesLayout->addWidget(caseCountLabel);
	casesLayout->addWidget(caseCountEdit);
	casesLayout->addSpacing(16);
	casesLayout->addWidget(new QLabel(tr("File Name Prefix"), casesRow));
	casesLayout->addWidget(patternEdit, 1);
	casesLayout->addSpacing(8);
	casesLayout->addWidget(configButton);
	casesLayout->addWidget(viewDataButton = new QPushButton(tr("View"), casesRow));
	form->addRow(QString(), casesRow);

	sampleSpin = new QSpinBox(settingsBox);
	sampleSpin->setRange(0, 1000);
	sampleSpin->setValue(0);
	sampleSpin->setToolTip(tr("Samples are generated with sub_id -1 and written to down/."));
	samplePatternEdit = new QLineEdit(QStringLiteral("<name><testid>"), settingsBox);
	samplePatternEdit->setToolTip(tr("Leave empty to use the file name prefix. \"<subid>\" is dropped for samples, "
	                                 "and \"<testid>\" is the sample index."));
	sampleCountLabel = new QLabel(tr("Sample Count"), settingsBox);

	auto *sampleRow = new QWidget(settingsBox);
	auto *sampleLayout = new QHBoxLayout(sampleRow);
	sampleLayout->setContentsMargins(0, 0, 0, 0);
	sampleLayout->addWidget(sampleCountLabel);
	sampleLayout->addWidget(sampleSpin);
	sampleLayout->addSpacing(16);
	sampleLayout->addWidget(new QLabel(tr("Sample File Name Prefix"), sampleRow));
	sampleLayout->addWidget(samplePatternEdit, 1);
	sampleLayout->addWidget(viewDownButton = new QPushButton(tr("View"), sampleRow));
	form->addRow(QString(), sampleRow);

	subtaskBox = new QCheckBox(tr("Configure by Subtask"), settingsBox);
	subtaskBox->setToolTip(tr("One test point per subtask; each subtask is scored independently."));
	subtaskNamingBox = new QCheckBox(tr("Name Files by Subtask"), settingsBox);
	subtaskNamingBox->setToolTip(tr("\"<subid>\" becomes usable and \"<testid>\" counts within each subtask. "
	                                "Otherwise the test points are numbered in generation order."));
	auto *subtaskOptionsRow = new QWidget(settingsBox);
	auto *subtaskOptionsLayout = new QHBoxLayout(subtaskOptionsRow);
	subtaskOptionsLayout->setContentsMargins(0, 0, 0, 0);
	subtaskOptionsLayout->addWidget(subtaskBox);
	subtaskOptionsLayout->addSpacing(16);
	subtaskOptionsLayout->addWidget(subtaskNamingBox);
	subtaskOptionsLayout->addStretch();
	form->addRow(QString(), subtaskOptionsRow);

	inputSuffixEdit = new QLineEdit(QStringLiteral(".in"), settingsBox);
	outputSuffixEdit = new QLineEdit(QStringLiteral(".ans"), settingsBox);
	sampleSuffixEdit = new QLineEdit(QStringLiteral(".ans"), settingsBox);

	auto *suffixRow = new QWidget(settingsBox);
	auto *suffixLayout = new QHBoxLayout(suffixRow);
	suffixLayout->setContentsMargins(0, 0, 0, 0);

	for (QLineEdit *edit : {inputSuffixEdit, outputSuffixEdit, sampleSuffixEdit})
		edit->setMaximumWidth(120);

	suffixLayout->addWidget(new QLabel(tr("Input Suffix"), suffixRow));
	suffixLayout->addWidget(inputSuffixEdit, 1);
	suffixLayout->addSpacing(12);
	suffixLayout->addWidget(new QLabel(tr("Output Suffix"), suffixRow));
	suffixLayout->addWidget(outputSuffixEdit, 1);
	suffixLayout->addSpacing(12);
	suffixLayout->addWidget(new QLabel(tr("Sample Output Suffix"), suffixRow));
	suffixLayout->addWidget(sampleSuffixEdit, 1);
	suffixLayout->addStretch(2);
	form->addRow(QString(), suffixRow);

	noInputBox = new QCheckBox(tr("No input file needed"), settingsBox);
	noInputBox->setToolTip(tr("Create an empty input file without running gen.cpp."));
	noOutputBox = new QCheckBox(tr("No output file needed"), settingsBox);
	noOutputBox->setToolTip(tr("Create an empty output file without compiling or running sol.cpp."));
	disableSolutionTleMleBox = new QCheckBox(tr("Do not check TLE/MLE"), settingsBox);
	disableSolutionTleMleBox->setToolTip(
	    tr("Run sol.cpp without the task time and memory limits. Runtime errors are still treated as "
	       "exceptions, and the 120-second generation safety timeout still applies."));
	auto *fileOptionsRow = new QWidget(settingsBox);
	auto *fileOptionsLayout = new QHBoxLayout(fileOptionsRow);
	fileOptionsLayout->setContentsMargins(0, 0, 0, 0);
	fileOptionsLayout->addWidget(noInputBox);
	fileOptionsLayout->addSpacing(16);
	fileOptionsLayout->addWidget(noOutputBox);
	fileOptionsLayout->addSpacing(16);
	fileOptionsLayout->addWidget(disableSolutionTleMleBox);
	fileOptionsLayout->addStretch();
	form->addRow(QString(), fileOptionsRow);

	auto *writeRow = new QWidget(settingsBox);
	auto *writeLayout = new QHBoxLayout(writeRow);
	writeLayout->setContentsMargins(0, 0, 0, 0);

	overwriteBox = new QRadioButton(tr("Overwrite the existing test cases"), writeRow);
	overwriteBox->setChecked(true);
	overwriteBox->setToolTip(tr("Replace the test cases of this task with the generated ones. A file with the same "
	                            "name is overwritten; the other files in data/ and down/ are kept."));
	appendBox = new QRadioButton(tr("Append the test cases"), writeRow);
	appendBox->setToolTip(tr("Keep the existing test cases and the old files. A test point whose files already "
	                         "exist is written as name_1, name_2, ... (e.g. file1_1.in), and the new test cases "
	                         "are appended after the existing ones."));

	writeLayout->addWidget(overwriteBox);
	writeLayout->addSpacing(16);
	writeLayout->addWidget(appendBox);
	writeLayout->addStretch();
	form->addRow(QString(), writeRow);

	generateButton = new QPushButton(tr("Generate Data"), settingsBox);
	editGeneratorButton = new QPushButton(tr("Edit gen.cpp"), settingsBox);
	editGeneratorButton->setToolTip(tr("Open gen.cpp with the default editor (it is created from a template "
	                                   "when missing)."));
	editSolutionButton = new QPushButton(tr("Edit sol.cpp"), settingsBox);
	editSolutionButton->setToolTip(tr("Open sol.cpp with the default editor (a skeleton is created when missing)."));
	addToTestButton = new QPushButton(tr("Add to Test"), settingsBox);
	addToTestButton->setToolTip(tr("Copy sol.cpp into the std contestant of the system region so it can be judged, "
	                               "adding the required file input/output first."));
	clearInvalidButton = new QPushButton(tr("Clear Invalid Files"), settingsBox);
	clearInvalidButton->setToolTip(
	    tr("Delete the files in data/ and down/ that have the configured suffixes but are used by neither the "
	       "test cases nor the current plan."));

	statusLabel = new QLabel(settingsBox);
	statusLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
	statusLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

	auto *actionRow = new QWidget(settingsBox);
	auto *actionLayout = new QHBoxLayout(actionRow);
	actionLayout->setContentsMargins(0, 0, 0, 0);
	actionLayout->addWidget(generateButton);
	actionLayout->addWidget(editGeneratorButton);
	actionLayout->addWidget(editSolutionButton);
	actionLayout->addWidget(addToTestButton);
	actionLayout->addWidget(clearInvalidButton);
	actionLayout->addStretch();
	actionLayout->addWidget(statusLabel);
	form->addRow(QString(), actionRow);

	interactionPanel = new QFrame(settingsBox);
	interactionPanel->setFrameShape(QFrame::StyledPanel);
	auto *interactionLayout = new QHBoxLayout(interactionPanel);
	interactionLayout->setContentsMargins(6, 4, 6, 4);
	interactionLayout->setSpacing(6);

	editHeaderButton = new QPushButton(tr("Edit Header"), interactionPanel);
	editInteractorButton = new QPushButton(tr("Edit Interactor"), interactionPanel);
	editSampleGraderButton = new QPushButton(tr("Edit Sample Grader"), interactionPanel);
	editSampleCodeButton = new QPushButton(tr("Edit Sample Code"), interactionPanel);
	migrateHeaderButton = new QPushButton(tr("Migrate Header"), interactionPanel);

	interactionLayout->addWidget(editHeaderButton);
	interactionLayout->addWidget(editInteractorButton);
	interactionLayout->addWidget(editSampleGraderButton);
	interactionLayout->addWidget(editSampleCodeButton);
	interactionLayout->addWidget(migrateHeaderButton);
	interactionLayout->addStretch();

	interactionPanel->setVisible(false);
	form->addRow(QString(), interactionPanel);

	rightLayout->addWidget(settingsBox);

	wrongBox = new QGroupBox(tr("Wrong Solutions"), right);
	auto *wrongLayout = new QVBoxLayout(wrongBox);
	auto *wrongBar = new QHBoxLayout();
	newWrongButton = new QPushButton(tr("New Wrong Solution"), wrongBox);
	removeWrongButton = new QPushButton(tr("Remove Wrong Solution"), wrongBox);
	wrongThresholdLabel = new QLabel(tr("Pass threshold"), wrongBox);
	wrongThresholdSpin = new QSpinBox(wrongBox);
	wrongThresholdSpin->setRange(1, 100);
	wrongThresholdSpin->setValue(100);
	wrongTotalLabel = new QLabel(wrongBox);
	wrongGenerateButton = new QPushButton(tr("Generate Data"), wrongBox);
	wrongBar->addWidget(newWrongButton);
	wrongBar->addWidget(removeWrongButton);
	wrongBar->addSpacing(16);
	wrongBar->addWidget(wrongThresholdLabel);
	wrongBar->addWidget(wrongThresholdSpin);
	wrongBar->addWidget(wrongTotalLabel);
	wrongBar->addSpacing(16);
	wrongBar->addWidget(wrongGenerateButton);
	wrongBar->addStretch();
	wrongLayout->addLayout(wrongBar);

	wrongTable = new QTableWidget(wrongBox);
	wrongTable->setColumnCount(5);
	wrongTable->setHorizontalHeaderLabels(
	    {tr("Name"), tr("Weight"), tr("Rename"), tr("Requirements"), tr("Edit Program")});
	wrongTable->verticalHeader()->setVisible(false);
	wrongTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
	wrongTable->setSelectionBehavior(QAbstractItemView::SelectRows);
	wrongTable->setSelectionMode(QAbstractItemView::SingleSelection);
	wrongTable->setAlternatingRowColors(true);
	wrongTable->setShowGrid(false);
	wrongTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);

	for (int column = 1; column < wrongTable->columnCount(); column++)
		wrongTable->horizontalHeader()->setSectionResizeMode(column, QHeaderView::Interactive);

	wrongTable->setMinimumHeight(96);
	wrongLayout->addWidget(wrongTable);
	rightLayout->addWidget(wrongBox);

	resultBox = new QGroupBox(tr("Log"), right);
	auto *resultLayout = new QVBoxLayout(resultBox);
	resultTable = new GroupTable(resultBox);
	resultTable->setColumnCount(6);
	resultTable->setHorizontalHeaderLabels(columnLabels());
	resultTable->verticalHeader()->setVisible(false);
	resultTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
	resultTable->setTabKeyNavigation(false);
	resultTable->setAlternatingRowColors(true);
	resultTable->setShowGrid(false);
	resultTable->setWordWrap(false);
	resultTable->setContextMenuPolicy(Qt::CustomContextMenu);

	for (int base : {0, 3}) {
		resultTable->horizontalHeader()->setSectionResizeMode(base, QHeaderView::ResizeToContents);
		resultTable->horizontalHeader()->setSectionResizeMode(base + 1, QHeaderView::Stretch);
		resultTable->horizontalHeader()->setSectionResizeMode(base + 2, QHeaderView::Fixed);
		resultTable->setColumnWidth(base + 2, 130);
	}

	resultTable->horizontalHeader()->setHighlightSections(false);
	resultLayout->addWidget(resultTable);
	rightLayout->addWidget(resultBox, 1);

	layout->addWidget(listBox, 1);
	layout->addWidget(right, 3);

	connect(taskList, &QListWidget::currentRowChanged, this, &DataWidget::taskSelectionChanged);
	connect(subtaskBox, &QCheckBox::toggled, this, &DataWidget::updateParameterState);
	connect(subtaskNamingBox, &QCheckBox::toggled, this, &DataWidget::updateParameterState);
	connect(caseCountEdit, &QLineEdit::textChanged, this, &DataWidget::updateParameterState);
	connect(sampleSpin, &QSpinBox::valueChanged, this, &DataWidget::updateParameterState);
	connect(patternEdit, &QLineEdit::textChanged, this, &DataWidget::updateParameterState);
	connect(samplePatternEdit, &QLineEdit::textChanged, this, &DataWidget::updateParameterState);
	connect(inputSuffixEdit, &QLineEdit::textChanged, this, &DataWidget::updateParameterState);
	connect(noInputBox, &QCheckBox::toggled, this, &DataWidget::updateParameterState);
	connect(noOutputBox, &QCheckBox::toggled, this, &DataWidget::updateParameterState);
	connect(disableSolutionTleMleBox, &QCheckBox::toggled, this, &DataWidget::updateParameterState);
	connect(overwriteBox, &QRadioButton::toggled, this, [this](bool checked) {
		if (checked)
			updateParameterState();
	});
	connect(appendBox, &QRadioButton::toggled, this, [this](bool checked) {
		if (checked)
			updateParameterState();
	});
	connect(generateButton, &QPushButton::clicked, this, &DataWidget::generateClicked);
	connect(configButton, &QPushButton::clicked, this, &DataWidget::modifyTestPointSettings);
	connect(viewDataButton, &QPushButton::clicked, this, &DataWidget::openDataFolder);
	connect(viewDownButton, &QPushButton::clicked, this, &DataWidget::openDownFolder);
	connect(wrongGenerateButton, &QPushButton::clicked, this, &DataWidget::wrongGenerateClicked);
	connect(editGeneratorButton, &QPushButton::clicked, this, &DataWidget::openGeneratorFile);
	connect(editSolutionButton, &QPushButton::clicked, this, &DataWidget::openSolutionFile);
	connect(editHeaderButton, &QPushButton::clicked, this, &DataWidget::editInteractionHeader);
	connect(editInteractorButton, &QPushButton::clicked, this, &DataWidget::editInteractionGrader);
	connect(editSampleGraderButton, &QPushButton::clicked, this, &DataWidget::editSampleGrader);
	connect(editSampleCodeButton, &QPushButton::clicked, this, &DataWidget::editSampleCode);
	connect(migrateHeaderButton, &QPushButton::clicked, this, &DataWidget::migrateInteractionHeader);
	connect(addToTestButton, &QPushButton::clicked, this, &DataWidget::addToTestClicked);
	connect(clearInvalidButton, &QPushButton::clicked, this, &DataWidget::clearInvalidFiles);
	connect(newWrongButton, &QPushButton::clicked, this, &DataWidget::newWrongSolution);
	connect(removeWrongButton, &QPushButton::clicked, this, &DataWidget::removeWrongSolution);
	connect(wrongThresholdSpin, &QSpinBox::valueChanged, this, [this](int value) {
		wrongThresholdUserSet = true;
		wrongThresholdIntent = value;
		scheduleSaveConfig();
	});
	connect(wrongTable, &QTableWidget::itemSelectionChanged, this, &DataWidget::updateWrongTotals);
	connect(resultTable, &QTableWidget::itemSelectionChanged, this, &DataWidget::updateGenerateButton);
	connect(resultTable, &QTableWidget::customContextMenuRequested, this, &DataWidget::showResultMenu);
	resultBox->installEventFilter(this);
	rightPanel->installEventFilter(this);
	taskBox->installEventFilter(this);
	taskList->installEventFilter(this);
	connect(generator, &DataGenerator::fileStarted, this, &DataWidget::fileStarted);
	connect(generator, &DataGenerator::fileFinished, this, &DataWidget::fileFinished);

	retranslate();
	updateParameterState();
}

void DataWidget::retranslate() {
	if (! generateButton)
		return;

	caseCountLabel->setText(tr("Test Point Count"));
	sampleCountLabel->setText(tr("Sample Count"));
	configButton->setText(tr("Modify Configuration"));
	configButton->setToolTip(tr("Set the time limit, memory limit, and score of every test point; the values "
	                            "are written to the test cases when the data is generated."));
	viewDataButton->setText(tr("View"));
	viewDataButton->setToolTip(tr("Open the data directory of this task."));
	viewDownButton->setText(tr("View"));
	viewDownButton->setToolTip(tr("Open the down directory of this task."));
	updateGenerateButton();
	editGeneratorButton->setText(tr("Edit gen.cpp"));
	editSolutionButton->setText(tr("Edit sol.cpp"));
	addToTestButton->setText(tr("Add to Test"));
	addToTestButton->setToolTip(tr("Copy sol.cpp into the std contestant of the system region so it can be judged, "
	                               "adding the required file input/output first."));
	clearInvalidButton->setText(tr("Clear Invalid Files"));
	clearInvalidButton->setToolTip(
	    tr("Delete the files in data/ and down/ that have the configured suffixes but are used by neither the "
	       "test cases nor the current plan."));
	editHeaderButton->setText(tr("Edit Header"));
	editInteractorButton->setText(tr("Edit Interactor"));
	editSampleGraderButton->setText(tr("Edit Sample Grader"));
	editSampleCodeButton->setText(tr("Edit Sample Code"));
	migrateHeaderButton->setText(tr("Migrate Header"));
	noInputBox->setText(tr("No input file needed"));
	noInputBox->setToolTip(tr("Create an empty input file without running gen.cpp."));
	noOutputBox->setText(tr("No output file needed"));
	noOutputBox->setToolTip(tr("Create an empty output file without compiling or running sol.cpp."));
	disableSolutionTleMleBox->setText(tr("Do not check TLE/MLE"));
	disableSolutionTleMleBox->setToolTip(
	    tr("Run sol.cpp without the task time and memory limits. Runtime errors are still treated as "
	       "exceptions, and the 120-second generation safety timeout still applies."));
	overwriteBox->setText(tr("Overwrite the existing test cases"));
	overwriteBox->setToolTip(tr("Replace the test cases of this task with the generated ones. A file with the same "
	                            "name is overwritten; the other files in data/ and down/ are kept."));
	appendBox->setText(tr("Append the test cases"));
	appendBox->setToolTip(tr("Keep the existing test cases and the old files. A test point whose files already "
	                         "exist is written as name_1, name_2, ... (e.g. file1_1.in), and the new test cases "
	                         "are appended after the existing ones."));

	if (wrongBox) {
		wrongBox->setTitle(tr("Wrong Solutions"));
		newWrongButton->setText(tr("New Wrong Solution"));
		removeWrongButton->setText(tr("Remove Wrong Solution"));
		wrongThresholdLabel->setText(tr("Pass threshold"));
		wrongThresholdSpin->setToolTip(
		    tr("A test point is kept only when the summed weight of the wrong solutions that behaved "
		       "as required reaches this threshold; otherwise the set is removed and generated again."));
		wrongTable->setHorizontalHeaderLabels(
		    {tr("Name"), tr("Weight"), tr("Rename"), tr("Requirements"), tr("Edit Program")});
		rebuildWrongTable();
		updateWrongTotals();
	}

	if (resultTable)
		resultTable->setHorizontalHeaderLabels(columnLabels());

	updateParameterState();
	rebuildResultTable(true);
}

void DataWidget::setContest(Contest *contest) {
	flushConfig();
	configTask.clear();
	curContest = contest;
	refresh();
}

void DataWidget::setSettings(Settings *settings_) { settings = settings_; }

void DataWidget::refresh() {
	if (! taskList)
		return;

	const QString selected = taskList->currentItem() ? taskList->currentItem()->data(Qt::UserRole).toString()
	                                                 : QString();
	const QSignalBlocker blocker(taskList);
	taskList->clear();

	if (curContest) {
		for (Task *task : curContest->getTaskList()) {
			DataGenerator::ensureGeneratorTemplate(Settings::dataPath() + task->getDirectoryName());
			DataGenerator::ensureSolutionTemplate(Settings::dataPath() + task->getDirectoryName());

			auto *item = new QListWidgetItem(task->getProblemTitle(), taskList);
			item->setData(Qt::UserRole, task->getDirectoryName());
			item->setToolTip(QDir::toNativeSeparators(Settings::dataPath() + task->getDirectoryName()));
		}
	}

	if (! selected.isEmpty()) {
		for (int row = 0; row < taskList->count(); row++)
			if (taskList->item(row)->data(Qt::UserRole).toString() == selected)
				taskList->setCurrentRow(row);
	}

	if (taskList->currentRow() < 0 && taskList->count() > 0)
		taskList->setCurrentRow(0);

	const bool hasTask = currentTask() != nullptr && generateThread == nullptr;
	updateGenerateButton();
	editGeneratorButton->setEnabled(hasTask);
	editSolutionButton->setEnabled(hasTask);
	addToTestButton->setEnabled(hasTask);
	clearInvalidButton->setEnabled(hasTask);
	viewDataButton->setEnabled(hasTask);
	viewDownButton->setEnabled(hasTask);
	updateInteractionButtons(currentTask(), generateThread == nullptr);
	taskSelectionChanged();
}

Task *DataWidget::currentTask() const {
	if (! curContest || ! taskList || taskList->currentRow() < 0)
		return nullptr;

	return taskForDirectory(taskList->currentItem()->data(Qt::UserRole).toString());
}

Task *DataWidget::taskForDirectory(const QString &directory) const {
	if (! curContest)
		return nullptr;

	for (Task *task : curContest->getTaskList())
		if (task->getDirectoryName() == directory)
			return task;

	return nullptr;
}

void DataWidget::taskSelectionChanged() {
	if (loadingConfig)
		return;

	flushConfig();

	Task *task = currentTask();
	configTask = task ? task->getDirectoryName() : QString();
	loadConfigFor(task);
	updateParameterState();
}

void DataWidget::updateParameterState() {
	if (! caseCountEdit)
		return;

	{
		const QSignalBlocker blocker(subtaskNamingBox);
		const bool subtask = subtaskBox->isChecked();
		caseCountEdit->setPlaceholderText(subtask ? QStringLiteral("5,5,5,10") : QStringLiteral("10"));
		caseCountEdit->setToolTip(subtask
		                              ? tr("Number of test points in each subtask, separated by commas.")
		                              : QString());
		subtaskNamingBox->setEnabled(subtask);

		if (! subtask)
			subtaskNamingBox->setChecked(false);
	}

	Task *task = currentTask();
	const bool idle = generateThread == nullptr;
	updateGenerateButton();
	editGeneratorButton->setEnabled(task != nullptr && idle);
	editSolutionButton->setEnabled(task != nullptr && idle);
	addToTestButton->setEnabled(task != nullptr && idle);
	clearInvalidButton->setEnabled(task != nullptr && idle);
	configButton->setEnabled(task != nullptr && idle);
	viewDataButton->setEnabled(task != nullptr);
	viewDownButton->setEnabled(task != nullptr);
	setWrongControlsEnabled(task != nullptr && idle);
	updateInteractionButtons(task, idle);

	// Changing the number of test points invalidates every test point setting.
	if (! loadingConfig && ! testPoints.isEmpty()) {
		const DataGenerator::Options current = uiOptions();

		if (testPointSignature(current) != testPointsSignature ||
		    testPoints.size() != DataGenerator::testPointCount(current)) {
			testPoints.clear();
			testPointsSignature.clear();
		}
	}

	updateWrongTotals();
	rebuildResultTable();
	scheduleSaveConfig();
}

void DataWidget::rebuildResultTable(bool force) {
	if (! resultTable || generateThread)
		return;

	Task *task = currentTask();
	DataGenerator::Options options;
	QList<DataGenerator::PlannedTest> tests;

	if (task) {
		options = uiOptions();
		QString error;
		tests = DataGenerator::planTests(options, task->getDirectoryName(), &error);
	}

	QString signature = task ? task->getDirectoryName() : QString();
	signature += QChar(0x1f) + options.namePattern + QChar(0x1f) + options.sampleNamePattern +
	             QChar(0x1f) + options.inputSuffix + QChar(0x1f) + options.outputSuffix + QChar(0x1f) +
	             options.sampleSuffix + QChar(0x1f) + (options.subtaskMode ? QChar('1') : QChar('0')) +
	             (options.subtaskNaming ? QChar('1') : QChar('0')) +
	             (options.noInputFile ? QChar('1') : QChar('0')) +
	             (options.noOutputFile ? QChar('1') : QChar('0')) +
	             QString::number(static_cast<int>(options.writeMode));

	for (const DataGenerator::PlannedTest &test : std::as_const(tests))
		signature += QChar('\n') + test.fileName + (test.sample ? QChar('s') : QChar('t')) +
		             QString::number(test.testId);

	if (! force && signature == planSignature)
		return;

	planSignature = signature;
	plan = tests;

	for (QLabel *label : std::as_const(planStatusLabels)) {
		if (! label)
			continue;

		label->hide();
		label->deleteLater();
	}

	resultTable->clearContents();
	resultTable->setRowCount(0);
	resultTable->clearSpans();
	rowStates.clear();
	rowDetails.clear();
	rowPaths.clear();
	planStatusLabels.clear();
	rowPlans.clear();
	planToRow.clear();
	currentDetailRow = -1;

	if (tests.isEmpty()) {
		updateGenerateButton();
		return;
	}

	int testCount = 0;
	int sampleCount = 0;

	for (const DataGenerator::PlannedTest &test : std::as_const(tests))
		(test.sample ? sampleCount : testCount)++;

	const int testRows = (testCount + 1) / 2;
	const bool divider = testCount > 0 && sampleCount > 0;
	const int sampleRowStart = testRows + (divider ? 1 : 0);
	const int sampleRows = (sampleCount + 1) / 2;
	const int rowCount = sampleRowStart + sampleRows;

	// Test points fill the left half top-to-bottom first, then the right half.
	const int testLeftCount = (testCount + 1) / 2;
	const int sampleLeftCount = (sampleCount + 1) / 2;

	resultTable->setRowCount(rowCount);
	planToRow.fill(-1, tests.size());
	rowPlans.clear();

	for (int row = 0; row < rowCount; row++)
		rowPlans.append(QList<int>());

	planStatusLabels.fill(nullptr, tests.size());

	const int lineHeight = resultTable->fontMetrics().height();

	if (divider) {
		auto *dividerItem = new QTableWidgetItem(tr("Sample Data"));
		dividerItem->setFlags(Qt::ItemIsEnabled);
		dividerItem->setTextAlignment(Qt::AlignCenter);
		QFont font = dividerItem->font();
		font.setBold(true);
		dividerItem->setFont(font);
		dividerItem->setForeground(palette().color(QPalette::Disabled, QPalette::Text));
		resultTable->setItem(testRows, 0, dividerItem);
		resultTable->setSpan(testRows, 0, 1, 6);
		resultTable->setRowHeight(testRows, lineHeight + 10);
	}

	QHash<int, int> subtaskCounters;
	int testPosition = 0;
	int samplePosition = 0;

	for (int index = 0; index < tests.size(); index++) {
		const DataGenerator::PlannedTest &test = tests.at(index);
		const int position = test.sample ? samplePosition++ : testPosition++;
		const int leftCount = test.sample ? sampleLeftCount : testLeftCount;
		const bool rightHalf = position >= leftCount;
		const int row = (test.sample ? sampleRowStart : 0) +
		                (rightHalf ? position - leftCount : position);
		const int column = rightHalf ? 3 : 0;

		QString idText;

		if (test.sample) {
			idText = QString::number(test.testId);
		} else if (options.subtaskMode) {
			idText = QStringLiteral("%1-%2").arg(test.subtask).arg(++subtaskCounters[test.subtask]);
		} else {
			idText = QString::number(test.testId);
		}

		auto *idItem = new QTableWidgetItem(idText);
		idItem->setTextAlignment(Qt::AlignCenter);
		resultTable->setItem(row, column, idItem);

		const QString inputName = test.fileName + options.inputSuffix;
		const QString outputName =
		    test.fileName + (test.sample ? options.sampleSuffix : options.outputSuffix);
		const QString folder = test.sample ? QStringLiteral("down") : QStringLiteral("data");
		const QString directory = Settings::dataPath() + task->getDirectoryName() + QChar('/');

		auto *fileLabel = new QLabel(resultTable);
		fileLabel->setAttribute(Qt::WA_TransparentForMouseEvents);
		fileLabel->setContentsMargins(4, 0, 4, 0);
		fileLabel->setText(inputName + QChar('\n') + outputName);
		fileLabel->setToolTip(QDir::toNativeSeparators(directory + folder + QChar('/') + inputName) +
		                      QChar('\n') + QDir::toNativeSeparators(directory + folder + QChar('/') +
		                                                             outputName));
		resultTable->setCellWidget(row, column + 1, fileLabel);

		auto *statusLabel = new QLabel(resultTable);
		statusLabel->setAttribute(Qt::WA_TransparentForMouseEvents);
		statusLabel->setContentsMargins(4, 0, 4, 0);
		statusLabel->setTextFormat(Qt::RichText);
		resultTable->setCellWidget(row, column + 2, statusLabel);

		rowStates.append(RowPending);
		rowStates.append(RowPending);
		rowDetails.append(QStringList());
		rowDetails.append(QStringList());
		rowPaths.append(QStringLiteral("%1/%2").arg(folder, inputName));
		rowPaths.append(QStringLiteral("%1/%2").arg(folder, outputName));
		planStatusLabels[index] = statusLabel;
		rowPlans[row].append(index);
		planToRow[index] = row;
		resultTable->setRowHeight(row, lineHeight * 2 + 12);
		refreshRowLabel(index);
	}

	applyStoredStatuses();
	updateGenerateButton();
}

void DataWidget::refreshRowLabel(int planIndex) {
	QLabel *label = planStatusLabels.value(planIndex);

	if (! label)
		return;

	QStringList lines;
	QStringList tips;

	for (int stage = 0; stage < 2; stage++) {
		const int file = planIndex * 2 + stage;
		const int state = rowStates.value(file);

		QString text = QStringLiteral("<span style=\"color:%1\">%2</span>")
		                   .arg(stateColor(state), stateText(state));

		lines.append(text);

		QString tip = stateText(state);

		for (const QString &detail : rowDetails.value(file))
			tip += QChar('\n') + detail;

		tips.append(tip);
	}

	label->setText(lines.join(QStringLiteral("<br/>")));
	label->setToolTip(tips.join(QChar('\n')));
}

void DataWidget::setRowStatus(int fileRow, int status) {
	if (fileRow < 0 || fileRow >= rowStates.size())
		return;

	rowStates[fileRow] = status;
	refreshRowLabel(fileRow / 2);
}

QStringList DataWidget::columnLabels() const {
	const QStringList labels{tr("Test Point"), tr("File"), tr("Status")};

	return labels + labels;
}

void DataWidget::showResultMenu(const QPoint &pos) {
	auto *table = static_cast<GroupTable *>(resultTable);
	const QModelIndex index = table->indexAt(pos);
	const int planIndex = planIndexAt(index);

	if (planIndex >= 0 && ! table->isGroupSelected(index.row(), index.column() >= 3 ? 1 : 0))
		table->selectOnlyGroup(index.row(), index.column() >= 3 ? 1 : 0);

	QMenu menu(this);
	QAction *regenerate = menu.addAction(tr("Regenerate the selected data"));
	regenerate->setEnabled(generateThread == nullptr && ! selectedPlanIndices().isEmpty());
	connect(regenerate, &QAction::triggered, this,
	        [this] { regenerateTests(selectedPlanIndices(), lastUseWrongs); });
	menu.exec(table->viewport()->mapToGlobal(pos));
}

int DataWidget::planIndexAt(const QModelIndex &index) const {
	if (! index.isValid())
		return -1;

	const int half = index.column() >= 3 ? 1 : 0;
	const QList<int> indices = rowPlans.value(index.row());

	return indices.value(half, -1);
}

QList<int> DataWidget::selectedPlanIndices() const {
	QList<int> indices;

	if (! resultTable || ! resultTable->selectionModel())
		return indices;

	for (const QModelIndex &index : resultTable->selectionModel()->selectedIndexes()) {
		const int half = index.column() >= 3 ? 1 : 0;
		const int planIndex = rowPlans.value(index.row()).value(half, -1);

		if (planIndex >= 0 && ! indices.contains(planIndex))
			indices.append(planIndex);
	}

	std::sort(indices.begin(), indices.end());
	return indices;
}

void DataWidget::updateGenerateButton() {
	if (! generateButton)
		return;

	if (runningGenerateButton) {
		QPushButton *other = runningGenerateButton == generateButton ? wrongGenerateButton : generateButton;

		if (other)
			other->setEnabled(false);

		runningGenerateButton->setText(tr("Terminate Generation"));
		runningGenerateButton->setToolTip(tr("Terminate the current generation process."));
		runningGenerateButton->setEnabled(! generationCancelling);
		return;
	}

	const int count = generateThread ? 0 : selectedPlanIndices().size();
	const bool hasTask = currentTask() != nullptr && generateThread == nullptr;
	const bool hasWrongs = hasTask && ! wrongs.isEmpty();

	generateButton->setEnabled(hasTask);
	generateButton->setText(count == 0 ? tr("Generate Data")
	                                   : tr("Regenerate Selected (%1)").arg(count));
	generateButton->setToolTip(
	    count == 0 ? tr("Compile generator/gen.cpp + generator/sol.cpp, run them, and configure the test cases. "
	                    "Wrong solutions are not used.")
	               : tr("Compile and run the generator and the model solution only for the %1 selected test "
	                    "point(s) below, without checking wrong solutions.")
	                     .arg(count));

	if (! wrongGenerateButton)
		return;

	wrongGenerateButton->setEnabled(hasWrongs);
	wrongGenerateButton->setText(count == 0 ? tr("Generate Data")
	                                        : tr("Regenerate Selected (%1)").arg(count));
	wrongGenerateButton->setToolTip(
	    hasWrongs
	        ? tr("Compile and run the generator and the model solution, then keep a test point only when the "
	             "summed weight of the wrong solutions that behaved as required reaches the pass threshold.")
	        : tr("Add at least one wrong solution first; the test points are only kept when the wrong solutions "
	             "behave as required."));
}

int DataWidget::wrongWeightSum() const {
	int total = 0;

	for (const DataGenerator::WrongSolution &wrong : wrongs)
		total += wrong.weight;

	return total;
}

void DataWidget::setWrongControlsEnabled(bool enabled) {
	if (newWrongButton)
		newWrongButton->setEnabled(enabled);

	if (removeWrongButton)
		removeWrongButton->setEnabled(enabled);

	if (wrongThresholdSpin)
		wrongThresholdSpin->setEnabled(enabled);

	if (wrongTable)
		wrongTable->setEnabled(enabled);
}

QString DataWidget::wrongSourceBase(const DataGenerator::WrongSolution &wrong) const {
	return QFileInfo(wrong.sourcePath).completeBaseName();
}

void DataWidget::updateWrongTotals() {
	if (! wrongTotalLabel || ! wrongThresholdSpin || ! wrongTable)
		return;

	const int total = wrongWeightSum();
	wrongTotal = total;

	// Every wrong solution keeps its own weight: the pass threshold is set by the
	// user and only follows the total weight until it has been changed by hand.
	const int maximum = qMax(1, total);

	if (! wrongThresholdUserSet || wrongThresholdIntent < 0)
		wrongThresholdIntent = maximum;
	else
		wrongThresholdIntent = qBound(1, wrongThresholdIntent, maximum);

	wrongTotalLabel->setText(tr("Max strength %1").arg(total));

	{
		const QSignalBlocker blocker(wrongThresholdSpin);
		wrongThresholdSpin->setMaximum(maximum);
		wrongThresholdSpin->setValue(wrongThresholdIntent);
	}

	const Task *task = currentTask();
	newWrongButton->setEnabled(task != nullptr);
	removeWrongButton->setEnabled(task != nullptr && wrongTable->currentRow() >= 0);
	wrongThresholdSpin->setEnabled(task != nullptr && ! wrongs.isEmpty());
	updateGenerateButton();
}

void DataWidget::rebuildWrongTable() {
	if (! wrongTable)
		return;

	wrongTable->setRowCount(0);
	wrongTable->setRowCount(wrongs.size());

	for (int row = 0; row < wrongs.size(); row++) {
		const DataGenerator::WrongSolution &wrong = wrongs.at(row);

		auto *nameItem = new QTableWidgetItem(wrong.name);
		nameItem->setToolTip(QDir::toNativeSeparators(wrong.sourcePath));
		wrongTable->setItem(row, 0, nameItem);

		auto *weight = new QSpinBox(wrongTable);
		weight->setRange(1, 100);
		weight->setValue(qBound(1, wrong.weight, 100));
		wrongTable->setCellWidget(row, 1, weight);
		connect(weight, &QSpinBox::valueChanged, this, [this, row](int value) {
			if (row < 0 || row >= wrongs.size())
				return;

			wrongs[row].weight = value;
			updateWrongTotals();
			scheduleSaveConfig();
		});

		auto *rename = new QPushButton(tr("Rename"), wrongTable);
		wrongTable->setCellWidget(row, 2, rename);
		connect(rename, &QPushButton::clicked, this, [this, row] { renameWrongSolution(row); });

		auto *requirements = new QPushButton(tr("Requirements"), wrongTable);
		wrongTable->setCellWidget(row, 3, requirements);
		connect(requirements, &QPushButton::clicked, this, [this, row] { editWrongRequirements(row); });

		auto *edit = new QPushButton(tr("Edit Program"), wrongTable);
		wrongTable->setCellWidget(row, 4, edit);
		connect(edit, &QPushButton::clicked, this, [this, row] { editWrongSource(row); });

		wrongTable->setRowHeight(row, 30);
	}

	// ResizeToContents only accounts for the header text, not the cell widgets, so size
	// these columns from the widgets themselves; otherwise the spin box is clipped when
	// rows are added while the table is already visible.
	for (int column = 1; column < wrongTable->columnCount(); column++) {
		int width = wrongTable->horizontalHeader()->sectionSizeHint(column);

		for (int row = 0; row < wrongTable->rowCount(); row++)
			if (const QWidget *widget = wrongTable->cellWidget(row, column))
				width = qMax(width, widget->sizeHint().width());

		wrongTable->setColumnWidth(column, width + 8);
	}

	updateWrongTotals();
}

void DataWidget::newWrongSolution() {
	Task *task = currentTask();

	if (! task) {
		QMessageBox::information(this, tr("Wrong Solutions"), tr("There is no task in this contest day yet."));
		return;
	}

	const QString taskDir = Settings::dataPath() + task->getDirectoryName();
	QSet<QString> used;

	for (const DataGenerator::WrongSolution &wrong : std::as_const(wrongs))
		used.insert(wrongSourceBase(wrong).toLower());

	int number = 1;

	while (used.contains(QStringLiteral("wrong_%1").arg(number)))
		number++;

	const QString base = QStringLiteral("wrong_%1").arg(number);
	const QString name = tr("Wrong Solution %1").arg(number);

	if (! DataGenerator::ensureWrongTemplate(taskDir, base)) {
		QMessageBox::warning(this, tr("Wrong Solutions"),
		                     tr("Cannot create %1.")
		                         .arg(QDir::toNativeSeparators(
		                             DataGenerator::generatorDirectory(taskDir) + QChar('/') + base +
		                             QStringLiteral(".cpp"))));
		return;
	}

	DataGenerator::WrongSolution wrong;
	wrong.name = name;
	wrong.sourcePath = DataGenerator::generatorDirectory(taskDir) + QChar('/') + base + QStringLiteral(".cpp");
	wrong.weight = 100;
	wrongs.append(wrong);
	rebuildWrongTable();
	wrongTable->setCurrentCell(wrongs.size() - 1, 0);
	updateWrongTotals();
	scheduleSaveConfig();
}

void DataWidget::removeWrongSolution() {
	const int row = wrongTable ? wrongTable->currentRow() : -1;

	if (row < 0 || row >= wrongs.size())
		return;

	Task *task = currentTask();
	const QString base = wrongSourceBase(wrongs.at(row));
	bool deleteProgram = false;

	if (task && ! base.isEmpty()) {
		const QMessageBox::StandardButton answer = QMessageBox::question(
		    this, tr("Remove Wrong Solution"),
		    tr("Remove \"%1\" and delete its program files from the generator folder? Choose \"No\" to keep "
		       "the files and remove the entry only.")
		        .arg(wrongs.at(row).name),
		    QMessageBox::Yes | QMessageBox::No | QMessageBox::Cancel, QMessageBox::Yes);

		if (answer == QMessageBox::Cancel)
			return;

		deleteProgram = answer == QMessageBox::Yes;
	}

	wrongs.removeAt(row);
	rebuildWrongTable();
	scheduleSaveConfig();

	if (deleteProgram &&
	    ! DataGenerator::removeWrongSolutionFiles(Settings::dataPath() + task->getDirectoryName(), base))
		QMessageBox::warning(this, tr("Remove Wrong Solution"),
		                     tr("The program files could not all be deleted; remove them from the generator "
		                        "folder manually."));
}

void DataWidget::renameWrongSolution(int row) {
	if (row < 0 || row >= wrongs.size())
		return;

	bool ok = false;
	const QString name =
	    QInputDialog::getText(this, tr("Rename Wrong Solution"), tr("Display name:"), QLineEdit::Normal,
	                          wrongs.at(row).name, &ok)
	        .trimmed();

	if (! ok || name.isEmpty())
		return;

	wrongs[row].name = name;

	if (row < wrongTable->rowCount()) {
		if (QTableWidgetItem *item = wrongTable->item(row, 0))
			item->setText(name);
	}

	scheduleSaveConfig();
}

void DataWidget::editWrongRequirements(int row) {
	if (row < 0 || row >= wrongs.size())
		return;

	Task *task = currentTask();

	if (! task)
		return;

	const DataGenerator::Options options = uiOptions();
	QString error;
	const QList<DataGenerator::PlannedTest> tests =
	    DataGenerator::planTests(options, task->getDirectoryName(), &error);

	if (tests.isEmpty()) {
		QMessageBox::warning(this, tr("Wrong Solutions"),
		                     error.isEmpty() ? tr("Cannot plan the test data.") : error);
		return;
	}

	QList<WrongRequirementDialog::Row> rows;
	QHash<int, int> subtaskCounters;

	for (const DataGenerator::PlannedTest &test : tests) {
		if (test.sample)
			continue;

		WrongRequirementDialog::Row row;
		row.key = DataGenerator::testKey(QStringLiteral("data"), test.fileName);
		row.info = options.subtaskMode
		               ? QStringLiteral("%1-%2").arg(test.subtask).arg(++subtaskCounters[test.subtask])
		               : QStringLiteral("#%1").arg(test.testId);
		row.input = test.fileName + options.inputSuffix;
		row.output = test.fileName + options.outputSuffix;
		rows.append(row);
	}

	WrongRequirementDialog dialog(wrongs.at(row).name, wrongs.at(row).weight, rows, wrongs.at(row).requirements,
	                             this);

	if (dialog.exec() != QDialog::Accepted)
		return;

	wrongs[row].requirements = dialog.requirements();
	scheduleSaveConfig();
}

void DataWidget::editWrongSource(int row) {
	if (row < 0 || row >= wrongs.size())
		return;

	Task *task = currentTask();

	if (! task)
		return;

	const QString taskDir = Settings::dataPath() + task->getDirectoryName();
	const QString base = wrongSourceBase(wrongs.at(row));
	QString path = DataGenerator::sourceFile(taskDir, base);

	if (path.isEmpty())
		path = wrongs.at(row).sourcePath;

	if (! QFileInfo::exists(path)) {
		if (! DataGenerator::ensureWrongTemplate(taskDir, base)) {
			QMessageBox::warning(this, tr("Wrong Solutions"),
			                     tr("Cannot create %1.").arg(QDir::toNativeSeparators(path)));
			return;
		}

		path = DataGenerator::sourceFile(taskDir, base);
	}

	wrongs[row].sourcePath = path;
	scheduleSaveConfig();
	QDesktopServices::openUrl(QUrl::fromLocalFile(path));
}

void DataWidget::modifyTestPointSettings() {
	Task *task = currentTask();

	if (! task)
		return;

	DataGenerator::Options options = uiOptions();
	QString error;
	const QList<DataGenerator::PlannedTest> tests =
	    DataGenerator::planTests(options, task->getDirectoryName(), &error);

	if (tests.isEmpty()) {
		QMessageBox::warning(this, tr("Modify Configuration"),
		                     error.isEmpty() ? tr("There is no test point to configure.") : error);
		return;
	}

	const int count = DataGenerator::testPointCount(options);
	const QString directory = task->getDirectoryName();
	const QString separator = QDir::separator();
	QList<QStringList> inputs;
	QList<QStringList> outputs;
	inputs.fill(QStringList(), count);
	outputs.fill(QStringList(), count);

	for (const DataGenerator::PlannedTest &test : tests) {
		if (test.sample || test.groupIndex < 0 || test.groupIndex >= count)
			continue;

		const QString path = directory + separator + QStringLiteral("data") + separator + test.fileName;
		inputs[test.groupIndex].append(path + options.inputSuffix);
		outputs[test.groupIndex].append(path + options.outputSuffix);
	}

	int timeLimit = task->getDefaultTimeLimit();

	if (timeLimit <= 0)
		timeLimit = settings ? settings->getDefaultTimeLimit() : 1000;

	int memoryLimit = task->getDefaultMemoryLimit();

	if (memoryLimit <= 0)
		memoryLimit = settings ? settings->getDefaultMemoryLimit() : 128;

	GeneratorConfigDialog dialog(settings, this);
	dialog.setTestPoints(inputs, outputs, timeLimit, memoryLimit, testPoints);

	if (dialog.exec() != QDialog::Accepted)
		return;

	testPoints = dialog.testPoints();
	testPointsSignature = testPointSignature(options);
	saveConfig();
}

void DataWidget::applyStoredStatuses() {
	Task *task = currentTask();

	if (! task)
		return;

	const QList<DataGenerator::FileStatus> stored =
	    DataGenerator::loadStatuses(Settings::dataPath() + task->getDirectoryName());

	if (stored.isEmpty())
		return;

	QHash<QString, DataGenerator::FileStatus> byPath;

	for (const DataGenerator::FileStatus &status : stored)
		byPath.insert(status.path, status);

	for (int row = 0; row < rowPaths.size(); row++) {
		const auto it = byPath.constFind(rowPaths.at(row));

		if (it == byPath.constEnd())
			continue;

		rowStates[row] = it->state == RowRunning ? RowPending : it->state;
		rowDetails[row] = it->details;
	}

	for (int planIndex = 0; planIndex < plan.size(); planIndex++)
		refreshRowLabel(planIndex);
}

void DataWidget::saveResultStatuses() {
	if (pendingTaskDirectory.isEmpty() || rowPaths.isEmpty())
		return;

	QList<DataGenerator::FileStatus> statuses;

	for (int row = 0; row < rowPaths.size(); row++) {
		DataGenerator::FileStatus status;
		status.path = rowPaths.at(row);
		status.state = rowStates.value(row) == RowRunning ? RowPending : rowStates.value(row);
		status.details = rowDetails.value(row);
		statuses.append(status);
	}

	DataGenerator::saveStatuses(Settings::dataPath() + pendingTaskDirectory, statuses);
}

void DataWidget::resetRowStates() {
	for (int row = 0; row < rowStates.size(); row++) {
		rowDetails[row].clear();
		rowStates[row] = RowPending;
	}

	for (int planIndex = 0; planIndex < plan.size(); planIndex++)
		refreshRowLabel(planIndex);
}

void DataWidget::resetPlanStates(const QList<int> &indices) {
	for (int planIndex : indices) {
		for (int stage = 0; stage < 2; stage++) {
			const int file = planIndex * 2 + stage;

			if (file < 0 || file >= rowStates.size())
				continue;

			rowStates[file] = RowPending;
			rowDetails[file].clear();
		}

		refreshRowLabel(planIndex);
	}
}

void DataWidget::regenerateTests(const QList<int> &indices, bool useWrongs) {
	if (generateThread || indices.isEmpty())
		return;

	Task *task = currentTask();

	if (! task)
		return;

	DataGenerator::Options options;
	QString error;

	if (! collectOptions(task, &options, &error, useWrongs)) {
		QMessageBox::warning(this, tr("Generate Data"), error);
		return;
	}

	lastUseWrongs = useWrongs;

	QList<int> chosen;

	for (int index : indices)
		if (index >= 0 && index < plan.size() && ! chosen.contains(index))
			chosen.append(index);

	if (chosen.isEmpty())
		return;

	std::sort(chosen.begin(), chosen.end());
	resetPlanStates(chosen);
	options.onlyTests = chosen;

	for (int index : std::as_const(chosen))
		options.onlyTestNames.append(index < plan.size() ? plan.at(index).fileName : QString());
	pendingOptions = options;
	pendingPartial = true;
	pendingIndices = chosen;
	pendingTaskDirectory = task->getDirectoryName();
	pendingResult = DataGenerator::Result();
	generateOk = false;
	currentDetailRow = -1;
	runningGenerateButton = useWrongs && wrongGenerateButton ? wrongGenerateButton : generateButton;
	generationCancelling = false;
	updateGenerateButton();

	editGeneratorButton->setEnabled(false);
	editSolutionButton->setEnabled(false);
	addToTestButton->setEnabled(false);
	clearInvalidButton->setEnabled(false);
	viewDataButton->setEnabled(false);
	viewDownButton->setEnabled(false);
	setWrongControlsEnabled(false);
	updateInteractionButtons(task, false);

	QString message;

	if (chosen.size() == 1)
		message = tr("Regenerating %1 ...").arg(plan.at(chosen.first()).fileName);
	else
		message = tr("Regenerating %1 test point(s) ...").arg(chosen.size());

	setStatus(message);
	emit statusChanged(message);

	generator->resetCancellation();
	generateThread = QThread::create([this] { generateOk = generator->run(pendingOptions, &pendingResult); });
	connect(generateThread, &QThread::finished, this, &DataWidget::generateFinished);
	generateThread->start();
}

void DataWidget::fileStarted(int testIndex, int stage) {
	const int row = testIndex * 2 + stage;

	if (row < 0 || row >= rowStates.size())
		return;

	currentDetailRow = row;
	rowDetails[row].clear();
	setRowStatus(row, RowRunning);
}

void DataWidget::fileFinished(int testIndex, int stage, bool ok, const QString &detail) {
	const int row = testIndex * 2 + stage;

	if (row < 0 || row >= rowStates.size())
		return;

	if (! detail.isEmpty())
		rowDetails[row].append(detail);

	currentDetailRow = -1;
	setRowStatus(row, ok ? RowDone : RowFailed);
}

DataGenerator::Options DataWidget::uiOptions() const {
	DataGenerator::Options options;

	if (! patternEdit)
		return options;

	options.namePattern = patternEdit->text().trimmed();
	options.sampleNamePattern = samplePatternEdit->text().trimmed();
	options.inputSuffix = inputSuffixEdit->text().trimmed();
	options.outputSuffix = outputSuffixEdit->text().trimmed();
	options.sampleSuffix = sampleSuffixEdit->text().trimmed();
	options.noInputFile = noInputBox->isChecked();
	options.noOutputFile = noOutputBox->isChecked();
	options.disableSolutionTleMleCheck = disableSolutionTleMleBox->isChecked();
	options.subtaskMode = subtaskBox->isChecked();
	bool caseCountOk = false;
	const int caseCount = caseCountEdit->text().trimmed().toInt(&caseCountOk);

	options.caseCount = caseCountOk ? caseCount : 0;

	options.sampleCount = sampleSpin->value();
	options.subtaskNaming = subtaskNamingBox->isChecked();

	if (appendBox->isChecked())
		options.writeMode = DataGenerator::Options::WriteMode::Append;
	else if (overwriteBox->isChecked())
		options.writeMode = DataGenerator::Options::WriteMode::Overwrite;
	else
		options.writeMode = DataGenerator::Options::WriteMode::None;

	if (options.subtaskMode) {
		for (const QString &text : caseCountEdit->text().split(
		         QRegularExpression(QStringLiteral("[\\s,]+")), Qt::SkipEmptyParts)) {
			bool ok = false;
			const int count = text.toInt(&ok);

			if (ok && count > 0)
				options.subtaskCases.append(count);
		}
	}

	options.wrongSolutions = wrongs;

	if (wrongThresholdSpin && ! wrongs.isEmpty())
		options.wrongThreshold = wrongThresholdSpin->value();

	if (testPoints.size() == DataGenerator::testPointCount(options) &&
	    testPointSignature(options) == testPointsSignature)
		options.testPoints = testPoints;

	return options;
}

void DataWidget::loadConfigFor(Task *task) {
	DataGenerator::Options options;

	if (task)
		DataGenerator::loadConfig(Settings::dataPath() + task->getDirectoryName(), &options);

	loadingConfig = true;
	const QSignalBlocker patternBlocker(patternEdit);
	const QSignalBlocker caseCountBlocker(caseCountEdit);
	const QSignalBlocker samplePatternBlocker(samplePatternEdit);
	const QSignalBlocker subtaskBlocker(subtaskBox);
	const QSignalBlocker namingBlocker(subtaskNamingBox);
	const QSignalBlocker sampleBlocker(sampleSpin);
	const QSignalBlocker inputBlocker(inputSuffixEdit);
	const QSignalBlocker outputBlocker(outputSuffixEdit);
	const QSignalBlocker suffixBlocker(sampleSuffixEdit);
	const QSignalBlocker noInputBlocker(noInputBox);
	const QSignalBlocker noOutputBlocker(noOutputBox);
	const QSignalBlocker disableSolutionTleMleBlocker(disableSolutionTleMleBox);
	const QSignalBlocker overwriteBlocker(overwriteBox);
	const QSignalBlocker appendBlocker(appendBox);

	patternEdit->setText(options.namePattern);
	samplePatternEdit->setText(options.sampleNamePattern);
	inputSuffixEdit->setText(options.inputSuffix);
	outputSuffixEdit->setText(options.outputSuffix);
	sampleSuffixEdit->setText(options.sampleSuffix);
	noInputBox->setChecked(options.noInputFile);
	noOutputBox->setChecked(options.noOutputFile);
	disableSolutionTleMleBox->setChecked(options.disableSolutionTleMleCheck);
	subtaskBox->setChecked(options.subtaskMode);
	subtaskNamingBox->setChecked(options.subtaskNaming);
	sampleSpin->setValue(options.sampleCount);
	overwriteBox->setChecked(options.writeMode == DataGenerator::Options::WriteMode::Overwrite);
	appendBox->setChecked(options.writeMode == DataGenerator::Options::WriteMode::Append);

	QStringList counts;

	if (options.subtaskMode)
		for (int count : options.subtaskCases)
			counts.append(QString::number(count));

	caseCountEdit->setText(options.subtaskMode ? counts.join(QChar(','))
	                                          : QString::number(options.caseCount));

	wrongs = options.wrongSolutions;
	wrongTotal = -1;
	wrongThresholdUserSet = options.wrongThreshold > 0;
	wrongThresholdIntent = options.wrongThreshold > 0 ? options.wrongThreshold : -1;
	rebuildWrongTable();

	testPoints = options.testPoints;
	testPointsSignature = testPointSignature(options);

	if (testPoints.size() != DataGenerator::testPointCount(options)) {
		testPoints.clear();
		testPointsSignature.clear();
	}

	loadingConfig = false;
}

void DataWidget::flushConfig() {
	if (configTimer)
		configTimer->stop();

	if (configTask.isEmpty() || loadingConfig)
		return;

	DataGenerator::saveConfig(Settings::dataPath() + configTask, uiOptions());
}

void DataWidget::scheduleSaveConfig() {
	if (loadingConfig || configTask.isEmpty() || ! configTimer)
		return;

	configTimer->start();
}

void DataWidget::saveConfig() {
	if (configTask.isEmpty() || loadingConfig)
		return;

	DataGenerator::saveConfig(Settings::dataPath() + configTask, uiOptions());
}

bool DataWidget::collectOptions(Task *task, DataGenerator::Options *options, QString *error,
                                bool includeWrongs) {
	*options = uiOptions();

	if (! includeWrongs) {
		options->wrongSolutions.clear();
		options->wrongThreshold = 0;
	}
	options->taskDirectory = Settings::dataPath() + task->getDirectoryName();

	for (DataGenerator::WrongSolution &wrong : options->wrongSolutions) {
		if (QFileInfo(wrong.sourcePath).isFile())
			continue;

		const QString base = QFileInfo(wrong.sourcePath).completeBaseName();
		const QString found = DataGenerator::sourceFile(options->taskDirectory, base);

		wrong.sourcePath =
		    found.isEmpty() ? DataGenerator::generatorDirectory(options->taskDirectory) + QChar('/') + base +
		                          QStringLiteral(".cpp")
		                    : found;
	}

	options->compileTimeLimit = settings ? settings->getCompileTimeLimit() : 10000;
	options->runTimeLimit = runTimeLimit;
	options->solutionTimeLimit = task->getDefaultTimeLimit();
	if (options->solutionTimeLimit <= 0)
		options->solutionTimeLimit = settings ? settings->getDefaultTimeLimit() : 1000;
	options->solutionMemoryLimit = task->getDefaultMemoryLimit();
	if (options->solutionMemoryLimit <= 0)
		options->solutionMemoryLimit = settings ? settings->getDefaultMemoryLimit() : 128;
	options->extraTimeRatio = settings ? settings->getDefaultExtraTimeRatio() : 0.0;
	options->attemptLimit = settings ? settings->getDuipaiAttemptLimit() : 0;
	options->interactionTask = task->getTaskType() == Task::Interaction;
	if (options->interactionTask) {
		const QString taskName = task->getDirectoryName();
		if (!task->getInteractor().isEmpty())
			options->interactorSource =
			    Settings::dataPath() + Settings::graderFilePath(taskName, task->getInteractor());
		options->interactorName = task->getInteractorName();
		if (options->interactorName.isEmpty())
			options->interactorName = QFileInfo(options->interactorSource).fileName();
		if (!task->getGrader().isEmpty())
			options->graderSource = Settings::dataPath() + Settings::graderFilePath(taskName, task->getGrader());
		options->sampleInteractorSource = task->interactionSampleHeaderPath();
		options->sampleInteractorName = QFileInfo(options->sampleInteractorSource).fileName();
		options->sampleGraderSource = task->interactionSampleGraderPath();
		options->interactionInputFileName = task->getInputFileName();
		options->interactionOutputFileName = task->getOutputFileName();
		options->interactionStandardInput = task->getStandardInputCheck();
		options->interactionStandardOutput = task->getStandardOutputCheck();
	}

	if (!options->noInputFile || !options->noOutputFile) {
		Compiler *compiler = pickCompiler(settings, task);

		if (! compiler) {
			*error = tr("No C++ compiler is configured. Add one in Settings → Compilers first.");
			return false;
		}

		const QStringList configurations = compiler->getCompilerArguments();
		if (configurations.isEmpty()) {
			*error = tr("The compiler \"%1\" has no configuration.").arg(compiler->getCompilerName());
			return false;
		}

		int configuration = 0;
		const QString wanted = task->getCompilerConfiguration(compiler->getCompilerName());
		if (! wanted.isEmpty()) {
			const int index = compiler->getConfigurationNames().indexOf(wanted);
			if (index >= 0)
				configuration = index;
		}

		options->compilerLocation = compiler->getCompilerLocation();
		options->compilerArguments = configurations.at(configuration);
		options->environment = compiler->getEnvironment();
	}

	if (options->taskDirectory.isEmpty()) {
		*error = tr("No task selected.");
		return false;
	}

	if (options->inputSuffix.isEmpty() || options->outputSuffix.isEmpty() || options->sampleSuffix.isEmpty()) {
		*error = tr("The input / output suffixes cannot be empty.");
		return false;
	}

	if (options->subtaskMode) {
		for (const QString &text : caseCountEdit->text().split(
		         QRegularExpression(QStringLiteral("[\\s,]+")), Qt::SkipEmptyParts)) {
			bool ok = false;
			const int count = text.toInt(&ok);

			if (! ok || count <= 0) {
				*error = tr("The test points per subtask must be positive integers, e.g. \"5,5,4,6\".");
				return false;
			}
		}

		if (options->subtaskCases.isEmpty()) {
			*error = tr("Fill in the test points per subtask, e.g. \"5,5,4,6\".");
			return false;
		}
	} else if (options->caseCount < 1 || options->caseCount > 1000) {
		*error = tr("The number of test points must be an integer between 1 and 1000.");
		return false;
	}

	QString planError;

	if (DataGenerator::planTests(*options, task->getDirectoryName(), &planError).isEmpty()) {
		*error = planError.isEmpty() ? tr("Cannot plan the test data.") : planError;
		return false;
	}

	return true;
}

void DataWidget::generateClicked() {
	if (generateThread) {
		cancelGeneration();
		return;
	}

	startGeneration(false);
}

void DataWidget::wrongGenerateClicked() {
	if (generateThread) {
		cancelGeneration();
		return;
	}

	startGeneration(true);
}

void DataWidget::startGeneration(bool useWrongs) {
	if (generateThread)
		return;

	Task *task = currentTask();

	if (! task) {
		QMessageBox::information(this, tr("Generate Data"), tr("There is no task in this contest day yet."));
		return;
	}

	const QList<int> selected = selectedPlanIndices();

	if (! selected.isEmpty()) {
		regenerateTests(selected, useWrongs);
		return;
	}

	QString error;

	if (! collectOptions(task, &pendingOptions, &error, useWrongs)) {
		QMessageBox::warning(this, tr("Generate Data"), error);
		return;
	}

	lastUseWrongs = useWrongs;
	generateOk = false;
	pendingResult = DataGenerator::Result();
	rebuildResultTable(true);
	resetRowStates();
	pendingPartial = false;
	pendingIndices.clear();
	pendingTaskDirectory = task->getDirectoryName();
	currentDetailRow = -1;
	runningGenerateButton = useWrongs && wrongGenerateButton ? wrongGenerateButton : generateButton;
	generationCancelling = false;
	updateGenerateButton();

	editGeneratorButton->setEnabled(false);
	editSolutionButton->setEnabled(false);
	addToTestButton->setEnabled(false);
	clearInvalidButton->setEnabled(false);
	setWrongControlsEnabled(false);
	updateInteractionButtons(task, false);
	setStatus(tr("Generating ..."));
	emit statusChanged(tr("Generating ..."));

	generator->resetCancellation();
	generateThread = QThread::create([this] { generateOk = generator->run(pendingOptions, &pendingResult); });
	connect(generateThread, &QThread::finished, this, &DataWidget::generateFinished);
	generateThread->start();
}

void DataWidget::generateFinished() {
	QThread *thread = generateThread;
	generateThread = nullptr;

	if (thread)
		thread->deleteLater();

	runningGenerateButton = nullptr;
	generationCancelling = false;
	updateGenerateButton();
	editGeneratorButton->setEnabled(currentTask() != nullptr);
	editSolutionButton->setEnabled(currentTask() != nullptr);
	addToTestButton->setEnabled(currentTask() != nullptr);
	clearInvalidButton->setEnabled(currentTask() != nullptr);
	viewDataButton->setEnabled(currentTask() != nullptr);
	viewDownButton->setEnabled(currentTask() != nullptr);
	setWrongControlsEnabled(currentTask() != nullptr);
	updateInteractionButtons(currentTask(), true);
	currentDetailRow = -1;

	if (! generateOk) {
		saveResultStatuses();
		if (pendingResult.cancelled) {
			setStatus(tr("Generation cancelled."));
			emit statusChanged(tr("Generation cancelled."));
			return;
		}

		setStatus(tr("Generation failed."));
		emit statusChanged(tr("Generation failed: %1").arg(pendingResult.error));
		QMessageBox::warning(this, tr("Generate Data"), pendingResult.error);
		return;
	}

	if (pendingPartial) {
		QString message;

		if (pendingIndices.size() == 1 && pendingIndices.first() < plan.size())
			message = tr("Regenerated %1.").arg(plan.at(pendingIndices.first()).fileName);
		else
			message = tr("Regenerated %1 test point(s).").arg(pendingIndices.size());

		saveResultStatuses();
		setStatus(message);
		emit statusChanged(message);
		return;
	}

	setStatus(tr("Done."));
	emit statusChanged(tr("Generated %1 test case(s) and %2 sample(s).")
	                       .arg(pendingResult.testCount())
	                       .arg(pendingResult.sampleAnswers.size()));

	if (pendingOptions.writeMode == DataGenerator::Options::WriteMode::None) {
		saveResultStatuses();
		setStatus(tr("The test cases were left untouched."));
		return;
	}

	Task *task = taskForDirectory(pendingTaskDirectory);

	if (! task)
		return;

	int timeLimit = task->getDefaultTimeLimit();
	int memoryLimit = task->getDefaultMemoryLimit();

	if (timeLimit <= 0)
		timeLimit = settings ? settings->getDefaultTimeLimit() : 1000;

	if (memoryLimit <= 0)
		memoryLimit = settings ? settings->getDefaultMemoryLimit() : 128;

	const bool append = pendingOptions.writeMode == DataGenerator::Options::WriteMode::Append;
	const int before = task->getTestCaseList().size();

	DataGenerator::applyToTask(task, pendingResult, timeLimit, memoryLimit, append, pendingOptions.testPoints);

	const int configured = task->getTestCaseList().size();

	if (pendingOptions.subtaskMode) {
		setStatus(tr("Configured %1 subtask(s).").arg(configured));
		emit statusChanged(append ? tr("Data generated; %1 subtask(s) appended (%2 in total).")
		                                .arg(configured - before)
		                                .arg(configured)
		                          : tr("Data generated; %1 subtask(s) configured.").arg(configured));
	} else {
		setStatus(tr("Configured %1 test case(s).").arg(configured));
		emit statusChanged(append ? tr("Data generated; %1 test case(s) appended (%2 in total).")
		                                .arg(configured - before)
		                                .arg(configured)
		                          : tr("Data generated; %1 test case(s) configured.").arg(configured));
	}

	saveResultStatuses();
	emit contestModified();
}

void DataWidget::cancelGeneration() {
	if (! generateThread)
		return;

	if (! generateThread->isRunning()) {
		if (runningGenerateButton)
			runningGenerateButton->setEnabled(false);

		return;
	}

	generationCancelling = true;

	if (runningGenerateButton)
		runningGenerateButton->setEnabled(false);

	generator->cancel();
	setStatus(tr("Cancelling generation..."));
	emit statusChanged(tr("Cancelling generation..."));
}

void DataWidget::openGeneratorFile() { openSourceFile(QStringLiteral("gen")); }

void DataWidget::openSolutionFile() { openSourceFile(QStringLiteral("sol")); }

void DataWidget::updateInteractionButtons(Task *task, bool idle) {
	if (! interactionPanel)
		return;

	const bool interactive = task && task->getTaskType() == Task::Interaction;
	interactionPanel->setVisible(interactive);

	for (QPushButton *button : {editHeaderButton, editInteractorButton, editSampleGraderButton,
	                            editSampleCodeButton, migrateHeaderButton})
		if (button)
			button->setEnabled(interactive && idle);
}

void DataWidget::openInteractionFile(const QString &path) {
	if (path.isEmpty())
		return;

	const QFileInfo info(path);

	if (! info.isFile()) {
		QMessageBox::warning(this, tr("Interaction Files"),
		                     tr("%1 does not exist.").arg(QDir::toNativeSeparators(path)));
		return;
	}

	if (! QDesktopServices::openUrl(QUrl::fromLocalFile(info.absoluteFilePath())))
		QMessageBox::warning(this, tr("Interaction Files"),
		                     tr("Cannot open %1").arg(QDir::toNativeSeparators(path)));
}

void DataWidget::editInteractionHeader() {
	Task *task = currentTask();

	if (! task)
		return;

	task->prepareInteraction();
	openInteractionFile(task->interactionHeaderPath());
}

void DataWidget::editInteractionGrader() {
	Task *task = currentTask();

	if (! task)
		return;

	task->prepareInteraction();
	openInteractionFile(task->interactionGraderPath());
}

void DataWidget::editSampleGrader() {
	Task *task = currentTask();

	if (! task)
		return;

	task->prepareInteraction();
	openInteractionFile(task->interactionSampleGraderPath());
}

void DataWidget::editSampleCode() {
	Task *task = currentTask();

	if (! task)
		return;

	task->prepareInteraction();
	openInteractionFile(task->interactionSampleCodePath());
}

void DataWidget::migrateInteractionHeader() {
	Task *task = currentTask();

	if (! task)
		return;

	task->prepareInteraction();
	const QString source = task->interactionHeaderPath();
	const QString target = task->interactionSampleHeaderPath();
	QFile sourceFile(source);

	if (! sourceFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
		QMessageBox::warning(this, tr("Migrate Header"),
		                     tr("Cannot read %1").arg(QDir::toNativeSeparators(source)));
		return;
	}

	const QByteArray data = sourceFile.readAll();
	sourceFile.close();

	if (QFileInfo::exists(target)) {
		QFile existing(target);

		if (existing.open(QIODevice::ReadOnly) && existing.readAll() == data)
			return;

		if (QMessageBox::question(this, tr("Migrate Header"),
		                          tr("%1 already exists. Replace it?").arg(QDir::toNativeSeparators(target)),
		                          QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
			return;
	}

	if (! QDir().mkpath(QFileInfo(target).absolutePath())) {
		QMessageBox::warning(this, tr("Migrate Header"),
		                     tr("Cannot create %1").arg(QDir::toNativeSeparators(QFileInfo(target).absolutePath())));
		return;
	}

	QFile targetFile(target);

	if (! targetFile.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text) ||
	    targetFile.write(data) != data.size()) {
		QMessageBox::warning(this, tr("Migrate Header"),
		                     tr("Cannot write %1").arg(QDir::toNativeSeparators(target)));
		return;
	}

	targetFile.close();
	const QString message = tr("Copied %1 to %2")
	                            .arg(QDir::toNativeSeparators(source), QDir::toNativeSeparators(target));
	setStatus(message);
	emit statusChanged(message);
}

void DataWidget::addToTestClicked() {
	Task *task = currentTask();

	if (! task) {
		QMessageBox::information(this, tr("Add to Test"), tr("There is no task in this contest day yet."));
		return;
	}

	if (task->getTaskType() == Task::AnswersOnly) {
		QMessageBox::information(this, tr("Add to Test"),
		                         tr("Answers-only tasks take answer files, so sol.cpp cannot be added."));
		return;
	}

	const QString taskDir = Settings::dataPath() + task->getDirectoryName();
	const QString solutionPath = DataGenerator::sourceFile(taskDir, QStringLiteral("sol"));

	if (solutionPath.isEmpty()) {
		QMessageBox::warning(this, tr("Add to Test"), tr("generator/sol.cpp does not exist yet."));
		return;
	}

	QFile solutionFile(solutionPath);

	if (! solutionFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
		QMessageBox::warning(this, tr("Add to Test"),
		                     tr("Cannot read %1").arg(QDir::toNativeSeparators(solutionPath)));
		return;
	}

	QString source = QString::fromUtf8(solutionFile.readAll());
	solutionFile.close();

	if (source.trimmed().isEmpty()) {
		QMessageBox::warning(this, tr("Add to Test"), tr("generator/sol.cpp is empty."));
		return;
	}

	const bool needsFileIo = ! task->getStandardInputCheck() || ! task->getStandardOutputCheck();
	const bool opensFilesAlready = source.contains(QStringLiteral("freopen")) ||
	                               (! task->getInputFileName().isEmpty() &&
	                                source.contains(task->getInputFileName()));

	// A source without main() (a snippet, or a different language layout) is copied as-is.
	if (needsFileIo && ! opensFilesAlready && mainBodyOffset(source) >= 0)
		source = addFileIo(source, task->getStandardInputCheck() ? QString() : task->getInputFileName(),
		                   task->getStandardOutputCheck() ? QString() : task->getOutputFileName());

	QString sourceName = task->getSourceFileName().trimmed();

	if (sourceName.isEmpty())
		sourceName = task->getDirectoryName();

	QString folder = Settings::sourcePath();

	if (curContest && curContest->getRegionEnabled())
		folder += QStringLiteral("system") + QDir::separator();

	folder += QStringLiteral("std");

	if (task->getSubFolderCheck())
		folder += QDir::separator() + sourceName;

	const QString target = folder + QDir::separator() + sourceName + QStringLiteral(".cpp");

	if (! QDir().mkpath(folder)) {
		QMessageBox::warning(this, tr("Add to Test"),
		                     tr("Cannot create %1").arg(QDir::toNativeSeparators(folder)));
		return;
	}

	if (QFileInfo::exists(target) &&
	    QMessageBox::question(this, tr("Add to Test"),
	                          tr("%1 already exists. Replace it?").arg(QDir::toNativeSeparators(target)),
	                          QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
		return;

	const QByteArray data = source.toUtf8();
	QFile targetFile(target);

	if (! targetFile.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text) ||
	    targetFile.write(data) != data.size()) {
		QMessageBox::warning(this, tr("Add to Test"),
		                     tr("Cannot write %1").arg(QDir::toNativeSeparators(target)));
		return;
	}

	targetFile.close();

	if (curContest)
		curContest->refreshContestantList();

	emit contestModified();
	const QString message = tr("Added sol.cpp to %1").arg(QDir::toNativeSeparators(target));
	setStatus(message);
	emit statusChanged(message);
}

void DataWidget::clearInvalidFiles() {
	if (generateThread)
		return;

	Task *task = currentTask();

	if (! task) {
		QMessageBox::information(this, tr("Clear Invalid Files"),
		                         tr("There is no task in this contest day yet."));
		return;
	}

	QString error;
	const QStringList files =
	    DataGenerator::unusedFiles(Settings::dataPath() + task->getDirectoryName(), uiOptions(), task, &error);

	if (files.isEmpty()) {
		if (! error.isEmpty()) {
			QMessageBox::warning(this, tr("Clear Invalid Files"), error);
			return;
		}

		const QString message = tr("No file in data/ or down/ is left out of the test cases.");
		QMessageBox::information(this, tr("Clear Invalid Files"), message);
		setStatus(message);
		emit statusChanged(message);
		return;
	}

	QStringList names;

	for (const QString &path : files)
		names.append(QFileInfo(path).fileName());

	const QString shown =
	    names.mid(0, 8).join(QChar('\n')) + (names.size() > 8 ? QStringLiteral("\n…") : QString());
	const QMessageBox::StandardButton answer =
	    QMessageBox::question(this, tr("Clear Invalid Files"),
	                          tr("%1 file(s) in data/ and down/ are not used by the test cases. Delete them?")
	                                  .arg(files.size()) +
	                              QStringLiteral("\n\n") + shown,
	                          QMessageBox::Yes | QMessageBox::No, QMessageBox::No);

	if (answer != QMessageBox::Yes)
		return;

	int removed = 0;
	QStringList failed;

	for (const QString &path : files) {
		if (QFile::remove(path))
			removed++;
		else
			failed.append(QFileInfo(path).fileName());
	}

	const QString message = tr("Deleted %1 invalid file(s).").arg(removed);
	setStatus(message);
	emit statusChanged(message);

	if (! failed.isEmpty())
		QMessageBox::warning(
		    this, tr("Clear Invalid Files"),
		    tr("%1 file(s) could not be deleted. Remove them from data/ or down/ manually:").arg(failed.size()) +
		        QStringLiteral("\n\n") + failed.mid(0, 8).join(QChar('\n')) +
		        (failed.size() > 8 ? QStringLiteral("\n…") : QString()));
}

void DataWidget::openSourceFile(const QString &baseName) {
	Task *task = currentTask();

	if (! task) {
		QMessageBox::information(this, tr("Generate Data"), tr("There is no task in this contest day yet."));
		return;
	}

	const QString taskDir = Settings::dataPath() + task->getDirectoryName();

	if (! QDir().mkpath(DataGenerator::generatorDirectory(taskDir))) {
		QMessageBox::warning(this, tr("Generate Data"),
		                     tr("Cannot create %1").arg(QDir::toNativeSeparators(
		                         DataGenerator::generatorDirectory(taskDir))));
		return;
	}

	if (baseName == QStringLiteral("gen"))
		DataGenerator::ensureGeneratorTemplate(taskDir);
	else
		DataGenerator::ensureSolutionTemplate(taskDir);

	const QString path = DataGenerator::sourceFile(taskDir, baseName);

	if (path.isEmpty()) {
		QMessageBox::warning(this, tr("Generate Data"),
		                     tr("Cannot create %1").arg(QDir::toNativeSeparators(
		                         DataGenerator::generatorDirectory(taskDir) + QChar('/') + baseName +
		                         QStringLiteral(".cpp"))));
		return;
	}

	if (! QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(path).absoluteFilePath())))
		QMessageBox::warning(this, tr("Generate Data"), tr("Cannot open %1").arg(QDir::toNativeSeparators(path)));
}

void DataWidget::openDataFolder() {
	Task *task = currentTask();

	if (! task) {
		QMessageBox::information(this, tr("Generate Data"), tr("There is no task in this contest day yet."));
		return;
	}

	const QString directory = Settings::dataPath() + task->getDirectoryName() + QStringLiteral("/data");

	if (! QDir().mkpath(directory)) {
		QMessageBox::warning(this, tr("Generate Data"),
		                     tr("Cannot create %1").arg(QDir::toNativeSeparators(directory)));
		return;
	}

	if (! QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(directory).absoluteFilePath())))
		QMessageBox::warning(this, tr("Generate Data"), tr("Cannot open %1").arg(QDir::toNativeSeparators(directory)));
}

void DataWidget::openDownFolder() {
	Task *task = currentTask();

	if (! task) {
		QMessageBox::information(this, tr("Generate Data"), tr("There is no task in this contest day yet."));
		return;
	}

	const QString directory = Settings::dataPath() + task->getDirectoryName() + QStringLiteral("/down");

	if (! QDir().mkpath(directory)) {
		QMessageBox::warning(this, tr("Generate Data"),
		                     tr("Cannot create %1").arg(QDir::toNativeSeparators(directory)));
		return;
	}

	if (! QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(directory).absoluteFilePath())))
		QMessageBox::warning(this, tr("Generate Data"), tr("Cannot open %1").arg(QDir::toNativeSeparators(directory)));
}

void DataWidget::appendLog(const QString &line) {
	if (line.isEmpty())
		return;

	if (currentDetailRow < 0 || currentDetailRow >= rowDetails.size())
		return;

	rowDetails[currentDetailRow].append(line);
	refreshRowLabel(currentDetailRow / 2);
}

void DataWidget::setStatus(const QString &text) {
	if (! statusLabel)
		return;

	statusLabel->setText(text);
	statusLabel->setToolTip(text);
}
