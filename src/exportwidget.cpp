/*
 * SPDX-FileCopyrightText: 2026 Project LemonLime
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "exportwidget.h"
#include "base/LemonUtils.hpp"
#include "base/settings.h"
#include "core/contest.h"
#include "core/packagebuilder.h"
#include "core/task.h"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QEventLoop>
#include <QFileIconProvider>
#include <QFileInfo>
#include <QFontDatabase>
#include <QGroupBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStyle>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>

namespace {
	inline bool isDigitChar(QChar ch) { return ch.unicode() >= '0' && ch.unicode() <= '9'; }

	// Compares names so that "2.in" sorts before "10.in", and ties are kept stable for
	// leading zeros ("1.in" before "01.in").
	int naturalCompare(const QString &left, const QString &right) {
		int i = 0;
		int j = 0;

		while (i < left.size() && j < right.size()) {
			if (isDigitChar(left.at(i)) && isDigitChar(right.at(j))) {
				int leftEnd = i;
				int rightEnd = j;

				while (leftEnd < left.size() && isDigitChar(left.at(leftEnd)))
					++leftEnd;

				while (rightEnd < right.size() && isDigitChar(right.at(rightEnd)))
					++rightEnd;

				int leftStart = i;
				int rightStart = j;

				while (leftStart + 1 < leftEnd && left.at(leftStart) == QLatin1Char('0'))
					++leftStart;

				while (rightStart + 1 < rightEnd && right.at(rightStart) == QLatin1Char('0'))
					++rightStart;

				const int leftLength = leftEnd - leftStart;
				const int rightLength = rightEnd - rightStart;

				if (leftLength != rightLength)
					return leftLength < rightLength ? -1 : 1;

				for (int k = 0; k < leftLength; ++k) {
					const QChar a = left.at(leftStart + k);
					const QChar b = right.at(rightStart + k);

					if (a != b)
						return a < b ? -1 : 1;
				}

				const int leftRawLength = leftEnd - i;
				const int rightRawLength = rightEnd - j;

				if (leftRawLength != rightRawLength)
					return leftRawLength < rightRawLength ? -1 : 1;

				i = leftEnd;
				j = rightEnd;
				continue;
			}

			const QChar a = left.at(i).toLower();
			const QChar b = right.at(j).toLower();

			if (a != b)
				return a < b ? -1 : 1;

			++i;
			++j;
		}

		if (i < left.size())
			return 1;

		return j < right.size() ? -1 : 0;
	}

	class PackageItem : public QTreeWidgetItem {
	  public:
		using QTreeWidgetItem::QTreeWidgetItem;

		bool isFolder() const { return data(0, Qt::UserRole).toBool(); }
		void setFolder(bool value) { setData(0, Qt::UserRole, value); }

		bool operator<(const QTreeWidgetItem &other) const override {
			const bool left = isFolder();
			const bool right = other.data(0, Qt::UserRole).toBool();

			if (left != right)
				return left;

			return naturalCompare(text(0), other.text(0)) < 0;
		}
	};

	bool sameIcon(const QIcon &left, const QIcon &right) {
		if (left.isNull() || right.isNull())
			return false;

		const QImage leftImage = left.pixmap(32).toImage();
		const QImage rightImage = right.pixmap(32).toImage();
		return ! leftImage.isNull() && leftImage == rightImage;
	}
}

ExportWidget::ExportWidget(QWidget *parent) : QWidget(parent) {
	builder = new PackageBuilder(this);
	iconProvider = std::make_unique<QFileIconProvider>();
	buildUi();
	connect(builder, &PackageBuilder::logMessage, this, &ExportWidget::appendLog);
	connect(builder, &PackageBuilder::progressChanged, this, &ExportWidget::updateProgress);

	refreshTimer = new QTimer(this);
	refreshTimer->setSingleShot(true);
	refreshTimer->setInterval(250);
	connect(refreshTimer, &QTimer::timeout, this, &ExportWidget::refresh);

	treeTimer = new QTimer(this);
	treeTimer->setSingleShot(true);
	treeTimer->setInterval(0);
	connect(treeTimer, &QTimer::timeout, this, &ExportWidget::buildTreeStep);

}

ExportWidget::~ExportWidget() = default;

void ExportWidget::buildUi() {
	auto *layout = new QVBoxLayout(this);

	auto *topBar = new QHBoxLayout();
	typeLabel = new QLabel(tr("Package type:"), this);
	topBar->addWidget(typeLabel);
	kindBox = new QComboBox(this);
	kindBox->addItems(PackageBuilder::kindNames());
	topBar->addWidget(kindBox);
	topBar->addStretch();
	refreshButton = new QPushButton(tr("Refresh"), this);
	refreshButton->setToolTip(tr("List the files that will be packed."));
	exportButton = new QPushButton(tr("Export .zip"), this);
	topBar->addWidget(refreshButton);
	topBar->addWidget(exportButton);
	layout->addLayout(topBar);

	auto *outputBar = new QHBoxLayout();
	outputTitleLabel = new QLabel(tr("Output:"), this);
	outputBar->addWidget(outputTitleLabel);
	outputLabel = new QLabel(this);
	outputLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
	outputLabel->setStyleSheet(QStringLiteral("color: gray;"));
	outputBar->addWidget(outputLabel, 1);
	layout->addLayout(outputBar);

	optionsBox = new QGroupBox(tr("Options"), this);
	auto *optionsLayout = new QVBoxLayout(optionsBox);
	wrapBox = new QCheckBox(tr("Wrap everything in a folder named after the contest day file"), optionsBox);
	optionsLayout->addWidget(wrapBox);
	nestedBox = new QCheckBox(tr("Nest an inner zip named %1").arg(builder->innerArchiveName()), optionsBox);
	nestedBox->setToolTip(tr("The outer .zip will hold nothing but the inner zip; all the content lives inside it."));
	optionsLayout->addWidget(nestedBox);
	answersFolderBox = new QCheckBox(tr("Put everything inside an answers/ folder"), optionsBox);
	answersFolderBox->setChecked(true);
	answersFolderBox->setToolTip(
	    tr("Checked: everything sits under one answers/ folder inside the zip. Unchecked: the region "
	       "folders (or the contestant folders) stay at the top level."));
	optionsLayout->addWidget(answersFolderBox);
	perTaskBox = new QCheckBox(tr("Give each task its own folder"), optionsBox);
	perTaskBox->setChecked(true);
	optionsLayout->addWidget(perTaskBox);
	structureBox = new QCheckBox(tr("Keep the original folder structure (data/, graders/, ...)"), optionsBox);
	structureBox->setChecked(true);
	optionsLayout->addWidget(structureBox);
	samplesBox = new QCheckBox(tr("Also export the sample data (down/)"), optionsBox);
	optionsLayout->addWidget(samplesBox);
	luoguSampleFolderBox =
	    new QCheckBox(tr("Put the sample data in a folder with the same name as the zip"), optionsBox);
	optionsLayout->addWidget(luoguSampleFolderBox);
	luoguStatementBox = new QCheckBox(tr("Export the statement file(s)"), optionsBox);
	optionsLayout->addWidget(luoguStatementBox);
	auto *statementRow = new QHBoxLayout();
	statementLabel = new QLabel(tr("Statement files:"), optionsBox);
	statementRow->addWidget(statementLabel, 0, Qt::AlignTop);
	auto *statementColumn = new QVBoxLayout();
	statementList = new QListWidget(optionsBox);
	statementList->setObjectName(QStringLiteral("statementList"));
	statementList->setMaximumHeight(96);
	statementList->setSelectionMode(QAbstractItemView::NoSelection);
	statementColumn->addWidget(statementList);
	auto *statementButtons = new QHBoxLayout();
	statementAllButton = new QPushButton(tr("Select all"), optionsBox);
	statementAllButton->setObjectName(QStringLiteral("statementAllButton"));
	statementNoneButton = new QPushButton(tr("Clear"), optionsBox);
	statementNoneButton->setObjectName(QStringLiteral("statementNoneButton"));
	for (auto *button : {statementAllButton, statementNoneButton}) {
		button->setFlat(true);
		button->setAutoDefault(false);
		statementButtons->addWidget(button);
	}

	statementButtons->addStretch();
	statementColumn->addLayout(statementButtons);
	statementRow->addLayout(statementColumn, 1);
	optionsLayout->addLayout(statementRow);
	encryptBox = new QCheckBox(tr("Encrypt with a password"), optionsBox);
	optionsLayout->addWidget(encryptBox);
	passwordRowWidget = new QWidget(optionsBox);
	auto *passwordRow = new QHBoxLayout(passwordRowWidget);
	passwordRow->setContentsMargins(24, 0, 0, 0);
	passwordRow->addWidget(new QLabel(tr("Password:"), passwordRowWidget));
	passwordEdit = new QLineEdit(passwordRowWidget);
	passwordEdit->setEchoMode(QLineEdit::Password);
	passwordEdit->setEnabled(false);
	passwordRow->addWidget(passwordEdit, 1);
	showPasswordBox = new QCheckBox(tr("Show"), passwordRowWidget);
	showPasswordBox->setEnabled(false);
	passwordRow->addWidget(showPasswordBox);
	optionsLayout->addWidget(passwordRowWidget);

	regionPasswordToggle = new QToolButton(optionsBox);
	regionPasswordToggle->setObjectName(QStringLiteral("regionPasswordToggle"));
	regionPasswordToggle->setCheckable(true);
	regionPasswordToggle->setChecked(false);
	regionPasswordToggle->setAutoRaise(true);
	regionPasswordToggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
	regionPasswordToggle->setArrowType(Qt::RightArrow);
	optionsLayout->addWidget(regionPasswordToggle);

	regionPasswordPanel = new QWidget(optionsBox);
	auto *regionPanelLayout = new QVBoxLayout(regionPasswordPanel);
	regionPanelLayout->setContentsMargins(24, 0, 0, 0);
	regionPasswordGrid = new QGridLayout();
	regionPasswordGrid->setContentsMargins(0, 0, 0, 0);
	regionPasswordGrid->setColumnStretch(1, 1);
	regionPanelLayout->addLayout(regionPasswordGrid);
	regionPasswordShowBox = new QCheckBox(tr("Show passwords"), regionPasswordPanel);
	regionPanelLayout->addWidget(regionPasswordShowBox);
	regionPasswordPanel->setVisible(false);
	optionsLayout->addWidget(regionPasswordPanel);
	layout->addWidget(optionsBox);

	contentsBox = new QGroupBox(tr("Package contents"), this);
	auto *contentsLayout = new QVBoxLayout(contentsBox);
	contentTree = new QTreeWidget(contentsBox);
	contentTree->setColumnCount(2);
	contentTree->setRootIsDecorated(true);
	contentTree->setUniformRowHeights(true);
	contentTree->setAnimated(true);
	contentTree->setSortingEnabled(true);
	// QHeaderView defaults to descending order; list package paths ascending by default.
	contentTree->header()->setSortIndicator(0, Qt::AscendingOrder);
	contentTree->header()->setSortIndicatorShown(false);
	contentTree->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
	contentTree->header()->setSectionResizeMode(1, QHeaderView::Stretch);
	contentsLayout->addWidget(contentTree);
	layout->addWidget(contentsBox, 1);

	auto *statusBar = new QHBoxLayout();
	statusLabel = new QLabel(this);
	statusBar->addWidget(statusLabel);
	statusBar->addStretch();
	layout->addLayout(statusBar);

	progressBar = new QProgressBar(this);
	progressBar->setObjectName(QStringLiteral("exportProgressBar"));
	progressBar->setTextVisible(true);
	progressBar->setVisible(false);
	layout->addWidget(progressBar);

	logBox = new QGroupBox(tr("Export log"), this);
	auto *logLayout = new QVBoxLayout(logBox);
	logView = new QPlainTextEdit(logBox);
	logView->setReadOnly(true);
	logView->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
	logView->setMaximumHeight(140);
	logLayout->addWidget(logView);
	layout->addWidget(logBox);

	connect(kindBox, &QComboBox::currentIndexChanged, this, [this] { kindChanged(); });
	connect(refreshButton, &QPushButton::clicked, this, [this] {
		builder->clearCache();
		refresh();
	});
	connect(exportButton, &QPushButton::clicked, this, &ExportWidget::exportClicked);
	connect(wrapBox, &QCheckBox::toggled, this, [this] { optionsChanged(); });
	connect(nestedBox, &QCheckBox::toggled, this, [this] { optionsChanged(); });
	connect(answersFolderBox, &QCheckBox::toggled, this, [this] { optionsChanged(); });
	connect(perTaskBox, &QCheckBox::toggled, this, &ExportWidget::perTaskToggled);
	connect(structureBox, &QCheckBox::toggled, this, [this] { optionsChanged(); });
	connect(samplesBox, &QCheckBox::toggled, this, &ExportWidget::samplesToggled);
	connect(luoguSampleFolderBox, &QCheckBox::toggled, this, [this] { optionsChanged(); });
	connect(luoguStatementBox, &QCheckBox::toggled, this, [this] { optionsChanged(); });
	connect(statementList, &QListWidget::itemChanged, this, &ExportWidget::statementChanged);
	connect(statementAllButton, &QPushButton::clicked, this, [this] {
		statementSelectionCustomized = true;

		for (int i = 0; i < statementList->count(); i++)
			statementList->item(i)->setCheckState(Qt::Checked);
	});
	connect(statementNoneButton, &QPushButton::clicked, this, [this] {
		statementSelectionCustomized = true;

		for (int i = 0; i < statementList->count(); i++)
			statementList->item(i)->setCheckState(Qt::Unchecked);
	});
	connect(encryptBox, &QCheckBox::toggled, this, [this] { optionsChanged(); });
	connect(passwordEdit, &QLineEdit::textChanged, this, &ExportWidget::passwordChanged);
	connect(regionPasswordToggle, &QToolButton::toggled, this, [this](bool expanded) {
		regionPasswordPanel->setVisible(expanded && regionAnswersActive());
		regionPasswordToggle->setArrowType(expanded ? Qt::DownArrow : Qt::RightArrow);
	});
	connect(regionPasswordShowBox, &QCheckBox::toggled, this, [this](bool shown) {
		const auto mode = shown ? QLineEdit::Normal : QLineEdit::Password;

		for (auto *edit : regionPasswordEdits)
			edit->setEchoMode(mode);
	});
	connect(showPasswordBox, &QCheckBox::toggled, this, [this] {
		passwordEdit->setEchoMode(showPasswordBox->isChecked() ? QLineEdit::Normal : QLineEdit::Password);
	});

	retranslate();
}

void ExportWidget::retranslate() {
	typeLabel->setText(tr("Package type:"));
	outputTitleLabel->setText(tr("Output:"));
	optionsBox->setTitle(tr("Options"));
	wrapBox->setText(tr("Wrap everything in a folder named after the contest day file"));
	wrapBox->setToolTip(tr("Adds one more level: the .zip contains a <day>/ folder holding everything."));
	nestedBox->setToolTip(
	    tr("The outer .zip will hold nothing but the inner zip; all the content lives inside it."));
	answersFolderBox->setText(tr("Put everything inside an answers/ folder"));
	answersFolderBox->setToolTip(
	    tr("Checked: everything sits under one answers/ folder inside the zip. Unchecked: the region "
	       "folders (or the contestant folders) stay at the top level."));
	perTaskBox->setText(tr("Give each task its own folder"));
	structureBox->setText(tr("Keep the original folder structure (data/, graders/, ...)"));
	samplesBox->setText(tr("Also export the sample data (down/)"));
	samplesBox->setToolTip(tr("The sample data is taken from each task's down/ folder, keeping the structure."));
	luoguSampleFolderBox->setText(tr("Put the sample data in a folder with the same name as the zip"));
	luoguSampleFolderBox->setToolTip(
	    tr("Checked: <task>.zip holds a <task>/ folder with the sample files inside. Unchecked: the "
	       "sample files sit at the top level of the zip."));
	luoguStatementBox->setText(tr("Export the statement file(s)"));
	luoguStatementBox->setToolTip(
	    tr("Copies the statement files checked below next to the zips in dist/luogu/."));
	statementLabel->setText(tr("Statement files:"));
	statementList->setToolTip(tr("Which files under statement/ go into the package. Check none to leave the "
	                             "statement out (the PDF name is set in the Statement tab)."));
	statementAllButton->setText(tr("Select all"));
	statementNoneButton->setText(tr("Clear"));
	encryptBox->setText(tr("Encrypt with a password"));
	showPasswordBox->setText(tr("Show"));
	regionPasswordToggle->setText(tr("Region passwords"));
	regionPasswordShowBox->setText(tr("Show passwords"));
	regionPasswordKeys.clear();
	contentsBox->setTitle(tr("Package contents"));
	logBox->setTitle(tr("Export log"));
	refreshButton->setText(tr("Refresh"));
	refreshButton->setToolTip(tr("List the files that will be packed."));
	exportButton->setText(tr("Export .zip"));
	progressBar->setFormat(tr("%v / %m (%p%)"));
	contentTree->setHeaderLabels({tr("Path in package"), tr("Source on disk")});

	syncOptionWidgets();
}

void ExportWidget::syncOptionWidgets() {
	const bool testData = builder->kind() == PackageBuilder::TestDataPackage;
	const bool answers = builder->kind() == PackageBuilder::AnswersPackage;
	const bool luogu = builder->kind() == PackageBuilder::LuoguPackage;
	const bool regionAnswers = regionAnswersActive();

	perTaskBox->setVisible(testData);
	structureBox->setVisible((testData || regionAnswers) && ! luogu);
	samplesBox->setVisible(testData);
	luoguSampleFolderBox->setVisible(luogu);
	luoguStatementBox->setVisible(luogu);
	const bool showStatement = ! testData && ! answers;
	statementLabel->setVisible(showStatement);
	statementList->setVisible(showStatement);
	statementAllButton->setVisible(showStatement);
	statementNoneButton->setVisible(showStatement);
	statementList->setEnabled(! luogu || luoguStatementBox->isChecked());
	nestedBox->setVisible(! answers && ! luogu);
	answersFolderBox->setVisible(answers);
	wrapBox->setVisible(! luogu);
	encryptBox->setVisible(! regionAnswers && ! luogu);
	passwordRowWidget->setVisible(! regionAnswers && ! luogu);
	regionPasswordToggle->setVisible(regionAnswers);
	regionPasswordPanel->setVisible(regionAnswers && regionPasswordToggle->isChecked());
	exportButton->setText(luogu ? tr("Export") : tr("Export .zip"));

	if (answers)
		wrapBox->setText(tr("Also wrap everything in a folder named after the contest day file"));
	else
		wrapBox->setText(tr("Wrap everything in a folder named after the contest day file"));

	wrapBox->setToolTip(tr("Adds one more level: the .zip contains a <day>/ folder holding everything."));

	if (! answers) {
		nestedBox->setText(tr("Nest an inner zip named %1").arg(builder->innerArchiveName()));
		nestedBox->setToolTip(
		    tr("The outer .zip will hold nothing but the inner zip; all the content lives inside it."));
	}

	if (regionAnswers) {
		structureBox->setEnabled(true);
		structureBox->setText(tr("Put each region's answers.zip in its own folder"));
		structureBox->setToolTip(tr("Checked: the outer answers.zip holds <region>/answers.zip for every "
		                            "region. Unchecked: it holds answers_<region>.zip for every region."));
		QStringList keys;

		for (const auto &entry : regionEntries())
			keys.append(entry.first);

		if (keys != regionPasswordKeys)
			rebuildRegionPasswordRows();
	} else if (testData) {
		structureBox->setText(tr("Keep the original folder structure (data/, graders/, ...)"));
	}

	if (! testData)
		return;

	{
		QSignalBlocker blocker(perTaskBox);

		if (duplicatesLocked)
			perTaskBox->setChecked(true);

		perTaskBox->setEnabled(! duplicatesLocked);
		perTaskBox->setToolTip(duplicatesLocked
		                           ? tr("Some tasks use the same data file names, so every task must "
		                                "keep its own folder.")
		                           : tr("Each task gets its own folder inside the package."));
	}

	{
		QSignalBlocker blocker(structureBox);

		if (samplesBox->isChecked())
			structureBox->setChecked(true);

		structureBox->setEnabled(! samplesBox->isChecked());
		structureBox->setToolTip(samplesBox->isChecked()
		                             ? tr("The sample data keeps the folder structure, so this cannot be "
		                                  "turned off.")
		                             : tr("Keeps data/, graders/ and down/ inside each task folder."));
	}
}

void ExportWidget::changeEvent(QEvent *event) {
	if (event->type() == QEvent::LanguageChange) {
		const int index = kindBox->currentIndex();
		QSignalBlocker blocker(kindBox);
		kindBox->clear();
		kindBox->addItems(PackageBuilder::kindNames());
		kindBox->setCurrentIndex(index);
		retranslate();
		refresh();
	}

	QWidget::changeEvent(event);
}

void ExportWidget::setContest(Contest *contest) {
	curContest = contest;
	scheduleRefresh();
}

void ExportWidget::setDayFile(const QString &filePath) {
	dayFile = filePath;
	builder->setDayFile(filePath);
	scheduleRefresh();
}

void ExportWidget::setDefaultStatementFile(const QString &fileName) {
	const QString name = QFileInfo(fileName).fileName();

	if (name.isEmpty() || name == defaultStatementFile)
		return;

	defaultStatementFile = name;

	if (! statementSelectionCustomized)
		statementSelectionInitialized = false;

	reloadStatementFiles();
	syncOptions();
	scheduleRefresh();
}

static QString statementNameOf(const QString &text, const QString &missingSuffix) {
	const int marker = text.indexOf(missingSuffix);
	return marker < 0 ? text : text.left(marker).trimmed();
}

void ExportWidget::reloadStatementFiles() {
	const QStringList previous = statementSelectionInitialized ? checkedStatementFiles() : QStringList();
	const QDir statementDir(QDir(builder->dayRoot()).absoluteFilePath(Settings::statementPath()));
	QStringList names;

	if (statementDir.exists()) {
		const QFileInfoList found =
		    statementDir.entryInfoList(QDir::Files | QDir::NoDotAndDotDot, QDir::Name);

		for (const QFileInfo &info : found)
			names << info.fileName();
	}

	std::sort(names.begin(), names.end(), [](const QString &left, const QString &right) {
		const bool leftPdf = left.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive);
		const bool rightPdf = right.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive);

		if (leftPdf != rightPdf)
			return leftPdf;

		return naturalCompare(left, right) < 0;
	});

	const QString fallback = defaultStatementFile;
	const QString missingSuffix = QStringLiteral(" (") + tr("missing") + QChar(')');

	if (! fallback.isEmpty() && ! names.contains(fallback))
		names.prepend(fallback + missingSuffix);

	QSignalBlocker blocker(statementList);
	statementList->clear();

	for (const QString &name : names) {
		auto *item = new QListWidgetItem(name, statementList);
		item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
		const QString real = statementNameOf(name, missingSuffix);
		const bool checked = statementSelectionInitialized ? previous.contains(real)
		                                                   : real == fallback;
		item->setCheckState(checked ? Qt::Checked : Qt::Unchecked);
	}

	statementSelectionInitialized = true;
	builder->setStatementFiles(checkedStatementFiles());
}

auto ExportWidget::checkedStatementFiles() const -> QStringList {
	const QString missingSuffix = QStringLiteral(" (") + tr("missing") + QChar(')');
	QStringList files;

	for (int row = 0; row < statementList->count(); row++) {
		const QListWidgetItem *item = statementList->item(row);

		if (item->checkState() != Qt::Checked)
			continue;

		const QString name = statementNameOf(item->text(), missingSuffix);

		if (! name.isEmpty() && ! files.contains(name))
			files.append(name);
	}

	return files;
}

auto ExportWidget::missingStatementFiles() const -> QStringList {
	const QDir statementDir(QDir(builder->dayRoot()).absoluteFilePath(Settings::statementPath()));
	QStringList missing;

	for (const QString &name : checkedStatementFiles())
		if (! QFileInfo(statementDir.absoluteFilePath(name)).isFile())
			missing.append(name);

	return missing;
}

void ExportWidget::statementChanged() {
	statementSelectionCustomized = true;
	builder->setStatementFiles(checkedStatementFiles());
	scheduleRefresh();
}

bool ExportWidget::regionAnswersActive() const {
	return curContest && curContest->getRegionEnabled() &&
	       builder->kind() == PackageBuilder::AnswersPackage;
}

auto ExportWidget::regionEntries() const -> QList<QPair<QString, QString>> {
	QList<QPair<QString, QString>> entries;

	if (! curContest || ! curContest->getRegionEnabled())
		return entries;

	for (const QString &region : builder->regionNames())
		entries.append({region, region});

	if (builder->hasRegionlessContestants())
		entries.append({QString(), tr("(no region)")});

	return entries;
}

void ExportWidget::rebuildRegionPasswordRows() {
	while (QLayoutItem *item = regionPasswordGrid->takeAt(0)) {
		delete item->widget();
		delete item;
	}

	regionPasswordKeys.clear();
	regionPasswordChecks.clear();
	regionPasswordEdits.clear();

	int row = 0;

	for (const auto &entry : regionEntries()) {
		const QString key = entry.first;
		auto *check = new QCheckBox(entry.second, regionPasswordPanel);
		auto *edit = new QLineEdit(regionPasswordPanel);
		edit->setEchoMode(regionPasswordShowBox->isChecked() ? QLineEdit::Normal : QLineEdit::Password);
		regionPasswordGrid->addWidget(check, row, 0);
		regionPasswordGrid->addWidget(edit, row, 1);
		++row;

		const QString stored = regionPasswords.value(key);
		{
			QSignalBlocker checkBlocker(check);
			QSignalBlocker editBlocker(edit);
			check->setChecked(! stored.isEmpty());
			edit->setText(stored);
			edit->setEnabled(! stored.isEmpty());
		}

		regionPasswordKeys.append(key);
		regionPasswordChecks.insert(key, check);
		regionPasswordEdits.insert(key, edit);

		connect(check, &QCheckBox::toggled, this, [this, key, edit](bool enabled) {
			edit->setEnabled(enabled);

			if (enabled) {
				edit->setFocus();
				regionPasswords.insert(key, edit->text());
			} else {
				regionPasswords.remove(key);
			}

			syncOptions();
		});
		connect(edit, &QLineEdit::textChanged, this, [this, key, edit] {
			if (regionPasswordChecks.value(key) && regionPasswordChecks.value(key)->isChecked())
				regionPasswords.insert(key, edit->text());

			syncOptions();
		});
	}
}

void ExportWidget::collectRegionPasswords() {
	regionPasswords.clear();

	for (auto it = regionPasswordChecks.begin(); it != regionPasswordChecks.end(); ++it) {
		if (! it.value()->isChecked())
			continue;

		const QLineEdit *edit = regionPasswordEdits.value(it.key());
		regionPasswords.insert(it.key(), edit ? edit->text() : QString());
	}
}

auto ExportWidget::regionsWithoutPassword() const -> QStringList {
	QStringList missing;

	for (auto it = regionPasswordChecks.begin(); it != regionPasswordChecks.end(); ++it) {
		const QLineEdit *edit = regionPasswordEdits.value(it.key());

		if (it.value()->isChecked() && (! edit || edit->text().isEmpty()))
			missing.append(it.value()->text());
	}

	return missing;
}

void ExportWidget::showEvent(QShowEvent *event) {
	QWidget::showEvent(event);

	if (needsRefresh || builder->fileState() != cachedFileState)
		scheduleRefresh();
	else
		syncOptionWidgets();
}

void ExportWidget::scheduleRefresh() {
	needsRefresh = true;

	if (! isVisible())
		return;

	refreshTimer->start();
}

void ExportWidget::appendLog(const QString &line) {
	logView->appendPlainText(line);
}

void ExportWidget::kindChanged() {
	builder->setKind(PackageBuilder::kindAt(kindBox->currentIndex()));
	scheduleRefresh();
}

void ExportWidget::optionsChanged() {
	const bool encrypt = encryptBox->isChecked();
	passwordEdit->setEnabled(encrypt);
	showPasswordBox->setEnabled(encrypt);
	syncOptions();
	syncOptionWidgets();
	scheduleRefresh();
}

void ExportWidget::passwordChanged() { syncOptions(); }

void ExportWidget::perTaskToggled() {
	if (! perTaskBox->isChecked() && builder->hasDuplicateTaskFiles()) {
		QMessageBox::warning(this, tr("Export"),
		                     tr("Some tasks use the same data file names, so they cannot share one folder."),
		                     QMessageBox::Ok);
		QSignalBlocker blocker(perTaskBox);
		perTaskBox->setChecked(true);
	}

	optionsChanged();
}

void ExportWidget::samplesToggled() { optionsChanged(); }

void ExportWidget::syncOptions() {
	const bool answers = builder->kind() == PackageBuilder::AnswersPackage;
	const bool regionAnswers = regionAnswersActive();
	builder->setWrapInFolder(wrapBox->isChecked());
	builder->setNestedZip(answers ? false : nestedBox->isChecked());
	builder->setAnswersFolder(answers && answersFolderBox->isChecked());
	builder->setRegionSubfolders(structureBox->isChecked());
	builder->setOneFolderPerTask(perTaskBox->isChecked());
	builder->setKeepStructure(structureBox->isChecked());
	builder->setIncludeSamples(samplesBox->isChecked());
	builder->setLuoguSampleFolder(luoguSampleFolderBox->isChecked());
	builder->setLuoguStatement(luoguStatementBox->isChecked());
	builder->setStatementFiles(checkedStatementFiles());
	builder->setEncryptionMethod(PackageBuilder::Aes256Encryption);
	// With regions the outer answers.zip stays unencrypted; every region zip is encrypted on its own.
	builder->setPassword(! regionAnswers && encryptBox->isChecked() ? passwordEdit->text() : QString());
	builder->setRegionPasswords(regionAnswers ? regionPasswords : QHash<QString, QString>());
}

auto ExportWidget::folderNode(QTreeWidgetItem *root, const QString &path) -> QTreeWidgetItem * {
	if (path.isEmpty())
		return root;

	QHash<QString, QTreeWidgetItem *> &nodes = folderNodes[root];

	if (nodes.contains(path))
		return nodes.value(path);

	const int slash = path.lastIndexOf(QChar('/'));
	const QString parentPath = slash < 0 ? QString() : path.left(slash);
	const QString name = slash < 0 ? path : path.mid(slash + 1);

	QTreeWidgetItem *parent = folderNode(root, parentPath);
	auto *node = parent ? new PackageItem(parent, {name, QString()})
	                    : new PackageItem(contentTree, {name, QString()});
	node->setFolder(true);
	node->setIcon(0, folderIcon);
	nodes.insert(path, node);
	++folderTotal;
	return node;
}

auto ExportWidget::archiveNode(const QString &path) -> QTreeWidgetItem * {
	const int slash = path.lastIndexOf(QChar('/'));
	const QString parentPath = slash < 0 ? QString() : path.left(slash);
	const QString name = slash < 0 ? path : path.mid(slash + 1);
	QTreeWidgetItem *parent = folderNode(nullptr, parentPath);
	auto *node = parent ? new PackageItem(parent, {name, QString()})
	                    : new PackageItem(contentTree, {name, QString()});
	node->setFolder(false);
	node->setIcon(0, fileIconFor(name));
	return node;
}

auto ExportWidget::fileIconFor(const QString &fileName) -> QIcon {
	const QString suffix = QFileInfo(fileName).suffix().toLower();
	auto cached = fileTypeIcons.find(suffix);

	if (cached != fileTypeIcons.end())
		return cached.value();

	QIcon icon;

	if (! suffix.isEmpty() && iconProvider)
		icon = iconProvider->icon(QFileInfo(QStringLiteral("lemon.") + suffix));

	if (icon.isNull() || sameIcon(icon, unknownFileIcon))
		icon = fallbackFileIcon;

	fileTypeIcons.insert(suffix, icon);
	return icon;
}

void ExportWidget::buildTreeStep() {
	constexpr int perStep = 500;
	int done = 0;

	while (pendingIndex < pendingNodes.size() && done < perStep) {
		const PendingNode &pending = pendingNodes.at(pendingIndex);
		const int slash = pending.path.lastIndexOf(QChar('/'));

		if (pending.folder) {
			folderNode(pending.root, pending.path);
		} else {
			QTreeWidgetItem *parent = folderNode(pending.root, slash < 0 ? QString() : pending.path.left(slash));
			const QString name = slash < 0 ? pending.path : pending.path.mid(slash + 1);
			auto *node = parent ? new PackageItem(parent, {name, QString()})
			                    : new PackageItem(contentTree, {name, QString()});
			node->setFolder(false);
			node->setIcon(0, fileIconFor(name));
			node->setText(1, QDir::toNativeSeparators(pending.source));
			++fileTotal;
		}

		++pendingIndex;
		++done;
	}

	if (pendingIndex < pendingNodes.size()) {
		statusLabel->setText(tr("Listing... %1 file(s)").arg(fileTotal));
		treeTimer->start();
		return;
	}

	finishTree();
}

void ExportWidget::finishTree() {
	pendingNodes.clear();
	pendingIndex = 0;
	statusLabel->setText(tr("%1 file(s), %2 folder(s)").arg(fileTotal).arg(folderTotal));
	exportButton->setEnabled(fileTotal > 0);

	contentTree->setSortingEnabled(true);

	contentTree->collapseAll();
}

void ExportWidget::updateProgress(int done, int total, const QString &current) {
	if (! exporting)
		return;

	const int maximum = qMax(1, total);
	const int value = qBound(0, done, maximum);
	progressBar->setRange(0, maximum);
	progressBar->setValue(value);
	progressBar->setVisible(true);

	if (! current.isEmpty())
		progressBar->setToolTip(QDir::toNativeSeparators(current));

	// Repainting once per percent keeps huge packages fast while the bar still moves smoothly.
	const int percent = value >= maximum ? 100 : int(qint64(value) * 100 / maximum);

	if (percent <= lastProgressPercent)
		return;

	lastProgressPercent = percent;
	QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
}

void ExportWidget::refresh() {
	if (exporting) {
		needsRefresh = true;
		return;
	}

	refreshTimer->stop();
	needsRefresh = false;
	treeTimer->stop();
	pendingNodes.clear();
	pendingIndex = 0;
	folderNodes.clear();
	fileTotal = 0;
	folderTotal = 0;
	contentTree->clear();
	logView->clear();
	progressBar->setVisible(false);
	progressBar->setRange(0, 100);
	progressBar->setValue(0);

	if (! curContest) {
		outputLabel->clear();
		statusLabel->setText(tr("No contest"));
		exportButton->setEnabled(false);
		syncOptionWidgets();
		return;
	}

	unknownFileIcon = iconProvider->icon(QFileIconProvider::File);
	fallbackFileIcon = QIcon(QStringLiteral(":/icon/file.svg"));

	if (fallbackFileIcon.pixmap(16).isNull())
		fallbackFileIcon = contentTree->style()->standardIcon(QStyle::SP_FileIcon);

	fileTypeIcons.clear();
	folderIcon = contentTree->style()->standardIcon(QStyle::SP_DirIcon);
	contentTree->setSortingEnabled(false);

	syncOptions();
	builder->setContest(curContest);
	duplicatesLocked =
	    builder->kind() == PackageBuilder::TestDataPackage && builder->hasDuplicateTaskFiles();
	syncOptionWidgets();
	reloadStatementFiles();
	syncOptions();

	const QString outputTarget = builder->defaultOutputFile();
	builder->setOutputFile(outputTarget);

	if (builder->kind() == PackageBuilder::LuoguPackage)
		outputLabel->setText(QDir::toNativeSeparators(outputTarget) + QDir::separator());
	else
		outputLabel->setText(QDir::toNativeSeparators(outputTarget));

	cachedFileState = builder->fileState();

	const PackageBuilder::Plan plan = builder->collectItems();

	for (const PackageBuilder::Item &item : plan.items) {
		PendingNode pending;
		pending.root = nullptr;
		pending.path = item.archivePath;
		pending.source = item.sourcePath;
		pending.folder = item.isDirectory;
		pendingNodes.append(pending);
	}

	for (const PackageBuilder::NestedArchive &archive : plan.archives) {
		QTreeWidgetItem *root = archiveNode(archive.name);

		for (const PackageBuilder::Item &item : archive.items) {
			PendingNode pending;
			pending.root = root;
			pending.path = item.archivePath;
			pending.source = item.sourcePath;
			pending.folder = item.isDirectory;
			pendingNodes.append(pending);
		}
	}

	exportButton->setEnabled(! pendingNodes.isEmpty());

	if (pendingNodes.isEmpty()) {
		finishTree();
		return;
	}

	buildTreeStep();

	if (builder->kind() == PackageBuilder::ContestantPackage ||
	    (builder->kind() == PackageBuilder::LuoguPackage && builder->luoguStatement())) {
		const QStringList missing = missingStatementFiles();

		if (! missing.isEmpty())
			appendLog(tr("These statement files are missing; export them in the Statement tab first if "
			             "you need them: %1")
			              .arg(missing.join(QStringLiteral(", "))));
	}
}

void ExportWidget::exportClicked() {
	if (! curContest)
		return;

	collectRegionPasswords();
	syncOptions();

	if (regionAnswersActive()) {
		const QStringList missing = regionsWithoutPassword();

		if (! missing.isEmpty()) {
			QMessageBox::warning(
			    this, tr("Export"),
			    tr("Fill in a password for these regions, or untick them: %1")
			        .arg(missing.join(QStringLiteral("、"))),
			    QMessageBox::Ok);
			return;
		}
	} else if (encryptBox->isChecked() && passwordEdit->text().isEmpty()) {
		QMessageBox::warning(this, tr("Export"), tr("Please type a password first."), QMessageBox::Ok);
		return;
	}

	refresh();

	const bool luogu = builder->kind() == PackageBuilder::LuoguPackage;
	const QString target = builder->defaultOutputFile();
	const QStringList missing = builder->kind() == PackageBuilder::ContestantPackage ||
	                                    (luogu && luoguStatementBox->isChecked())
	                                ? missingStatementFiles()
	                                : QStringList();

	if (! missing.isEmpty()) {
		const auto answer = QMessageBox::question(
		    this, tr("Export"),
		    tr("These statement files do not exist yet, so the package will not contain them:\n%1\n"
		       "Export anyway?")
		        .arg(missing.join(QChar('\n'))),
		    QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes);

		if (answer != QMessageBox::Yes)
			return;
	}

	exporting = true;
	lastProgressPercent = -1;
	exportButton->setEnabled(false);
	progressBar->setToolTip(QString());
	progressBar->setRange(0, 0); // Busy until the first entry count arrives.
	progressBar->setVisible(true);
	QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);

	QApplication::setOverrideCursor(Qt::WaitCursor);
	const bool ok = builder->build();
	QApplication::restoreOverrideCursor();

	exporting = false;

	if (! ok) {
		progressBar->setVisible(false);
		QMessageBox::warning(this, tr("Export"), tr("Export failed: %1").arg(builder->lastError()),
		                     QMessageBox::Ok);
		refresh();
		return;
	}

	QMessageBox doneBox(QMessageBox::Information, tr("Export"),
	                    tr("Export is done") + QChar('\n') + QDir::toNativeSeparators(target),
	                    QMessageBox::NoButton, this);
	QPushButton *openFileButton =
	    luogu ? nullptr : doneBox.addButton(tr("Open file"), QMessageBox::ActionRole);
	QPushButton *openFolderButton =
	    doneBox.addButton(luogu ? tr("Open folder") : tr("Open containing folder"),
	                      QMessageBox::ActionRole);
	doneBox.addButton(QMessageBox::Ok);
	doneBox.exec();

	if (openFileButton && doneBox.clickedButton() == openFileButton) {
		if (! QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(target).absoluteFilePath())))
			QMessageBox::warning(this, tr("Export"),
			                     tr("Cannot open %1").arg(QDir::toNativeSeparators(target)),
			                     QMessageBox::Ok);
	} else if (doneBox.clickedButton() == openFolderButton) {
		if (luogu) {
			if (! QDesktopServices::openUrl(QUrl::fromLocalFile(target)))
				QMessageBox::warning(this, tr("Export"),
				                     tr("Cannot open %1").arg(QDir::toNativeSeparators(target)),
				                     QMessageBox::Ok);
		} else {
			Lemon::common::RevealInFileManager(target);
		}
	}

	progressBar->setVisible(false);
	progressBar->reset();
	exportButton->setEnabled(true);
}
