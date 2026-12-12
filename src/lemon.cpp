/*
 * SPDX-FileCopyrightText: 2011-2018 Project Lemon, Zhipeng Jia
 * SPDX-FileCopyrightText: 2018-2019 Project LemonPlus, Dust1404
 * SPDX-FileCopyrightText: 2019-2022 Project LemonLime
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 */

#include "lemon.h"
#include "ui_lemon.h"
#include "addcompilerwizard.h"
#include "addtaskdialog.h"
#include "base/LemonBase.hpp"
#include "base/LemonLog.hpp"
#include "base/LemonTranslator.hpp"
#include "base/compiler.h"
#include "base/settings.h"
#include "component/exportutil/exportutil.h"
#include "contestsettingsdialog.h"
#include "core/contest.h"
#include "core/contestant.h"
#include "core/datagenerator.h"
#include "core/daystorage.h"
#include "core/task.h"
#include "core/testcase.h"
#include "datawidget.h"
#include "daydialog.h"
#include "detaildialog.h"
#include "exportwidget.h"
#include "newcontestdialog.h"
#include "opencontestdialog.h"
#include "optionsdialog.h"
#include "statisticsbrowser.h"
#include "statementeditwidget.h"
#include "welcomedialog.h"
#include <QByteArrayView>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QDirIterator>
#include <QInputDialog>
#include <QLineEdit>
#include <QMessageBox>
#include <QProgressDialog>
#include <QSaveFile>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTextBrowser>
#include <QUrl>
#include <algorithm>
#include <chrono>
#define LEMON_MODULE_NAME "Lemon"

namespace {
bool copyOrRenameFile(const QString &source, const QString &target) {
	if (source.isEmpty() || target.isEmpty())
		return false;

	const QString sourceAbsolute = QFileInfo(source).absoluteFilePath();
	const QString targetAbsolute = QFileInfo(target).absoluteFilePath();

	if (sourceAbsolute == targetAbsolute)
		return QFileInfo::exists(targetAbsolute);

	if (! QFileInfo::exists(sourceAbsolute))
		return false;

	QDir().mkpath(QFileInfo(targetAbsolute).absolutePath());

	if (QFile::exists(targetAbsolute) && ! QFile::remove(targetAbsolute))
		return false;

	if (QFile::rename(sourceAbsolute, targetAbsolute))
		return true;

	if (! QFile::copy(sourceAbsolute, targetAbsolute))
		return false;

	QFile::remove(sourceAbsolute);
	return true;
}

bool installGraderFile(const QString &source, const QString &taskName,
                       const QString &targetName) {
	const QString target =
	    Settings::dataPath() + Settings::graderFilePath(taskName, targetName);
	return copyOrRenameFile(source, target);
}

auto writeDataFile(const QString &path, const QByteArray &data) -> bool {
	const QFileInfo info(path);

	if (! QDir().mkpath(info.absolutePath()))
		return false;

	QFile existing(path);

	if (existing.exists()) {
		const auto permissions = existing.permissions();

		if (! (permissions & QFileDevice::WriteOwner) || ! (permissions & QFileDevice::WriteUser))
			existing.setPermissions(permissions | QFileDevice::WriteOwner | QFileDevice::WriteUser);
	}

	QSaveFile atomicFile(path);
	bool tryDirectWrite = false;

	if (atomicFile.open(QFile::WriteOnly)) {
		if (atomicFile.write(data) == data.size()) {
			if (atomicFile.commit())
				return true;

			// Only fall back when the atomic rename was blocked (e.g. another handle
			// keeps the file open); never truncate in place after a write error.
			tryDirectWrite = atomicFile.error() == QFileDevice::RenameError ||
			                 atomicFile.error() == QFileDevice::PermissionsError;
		}

		atomicFile.cancelWriting();
	} else {
		// Try a direct overwrite for non-resource open failures (for example a
		// directory that forbids temporary files while the existing file is writable).
		tryDirectWrite = atomicFile.error() != QFileDevice::ResourceError &&
		                 atomicFile.error() != QFileDevice::WriteError;
	}

	if (! tryDirectWrite)
		return false;

	// The atomic replace can fail while other programs keep the file open or on file
	// systems without rename support; a plain overwrite still works in those cases.
	QFile file(path);

	if (! file.open(QFile::WriteOnly | QFile::Truncate))
		return false;

	if (file.write(data) != data.size())
		return false;

	return file.flush();
}
} // namespace

LemonLime::LemonLime(QWidget *parent) : QMainWindow(parent), ui(new Ui::LemonLime) {
	ui->setupUi(this);
	curContest = nullptr;
	settings = new Settings();
	ui->tabWidget->setVisible(false);
	ui->closeAction->setEnabled(false);
	ui->saveAction->setEnabled(false);
	ui->openFolderAction->setEnabled(false);
	ui->actionChangeContestName->setEnabled(false);
	ui->actionContestSettings->setEnabled(false);
	dataDirWatcher = nullptr;
	dataWatcherTimer = new QTimer(this);
	dataWatcherTimer->setSingleShot(true);
	dataWatcherTimer->setInterval(400);
	connect(dataWatcherTimer, &QTimer::timeout, this, &LemonLime::rebuildDataWatcher);
	settings->loadSettings();
	TaskMenu = new QMenu();
	signalMapper = new QSignalMapper();
	ui->summary->setSettings(settings);
	ui->taskEdit->setSettings(settings);
	ui->testCaseEdit->setSettings(settings);
	connect(this, &LemonLime::dataPathChanged, ui->taskEdit, &TaskEditWidget::dataPathChanged);
	connect(this, &LemonLime::dataPathChanged, ui->testCaseEdit, &TestCaseEditWidget::dataPathChanged);
	connect(this, &LemonLime::dataPathChanged, ui->exportWidget, &ExportWidget::scheduleRefresh);
	connect(ui->summary, &SummaryTree::currentItemChanged, this, &LemonLime::summarySelectionChanged);
	connect(ui->summary, &SummaryTree::taskAboutToBeDeleted, this, &LemonLime::releaseDataWatcher);
	connect(ui->summary, &SummaryTree::taskChanged, this, &LemonLime::resetDataWatcher);
	connect(ui->summary, &SummaryTree::taskChanged, this, [this] {
		if (ui->dataWidget)
			ui->dataWidget->refresh();
	});
	connect(ui->optionsAction, &QAction::triggered, this, &LemonLime::showOptionsDialog);
	connect(ui->actionContestSettings, &QAction::triggered, this, &LemonLime::showContestSettingsDialog);
	connect(ui->cleanupButton, &QPushButton::clicked, this, &LemonLime::cleanupButtonClicked);
	connect(ui->refreshButton, &QPushButton::clicked, this, &LemonLime::refreshButtonClicked);
	connect(ui->judgeButton, &QPushButton::clicked, ui->resultViewer, &ResultViewer::judgeSelected);
	connect(ui->judgeAllButton, &QPushButton::clicked, ui->resultViewer, &ResultViewer::judgeAll);
	connect(ui->judgeUnjudgedButton, &QPushButton::clicked, ui->resultViewer, &ResultViewer::judgeUnjudged);
	connect(ui->judgeAction, &QAction::triggered, ui->resultViewer, &ResultViewer::judgeSelected);
	connect(ui->judgeAllAction, &QAction::triggered, ui->resultViewer, &ResultViewer::judgeAll);
	connect(ui->judgeUnjudgedAction, &QAction::triggered, ui->resultViewer, &ResultViewer::judgeUnjudged);
	connect(ui->cleanupAction, &QAction::triggered, this, &LemonLime::cleanupButtonClicked);
	connect(ui->refreshAction, &QAction::triggered, this, &LemonLime::refreshButtonClicked);
	connect(ui->judgeGreyAction, &QAction::triggered, ui->resultViewer, &ResultViewer::judgeGrey);
	connect(ui->judgeMagentaAction, &QAction::triggered, ui->resultViewer, &ResultViewer::judgeMagenta);
	connect(ui->tabWidget, &QTabWidget::currentChanged, this, &LemonLime::tabIndexChanged);
	connect(ui->moveUpButton, &QToolButton::clicked, this, &LemonLime::moveUpTask);
	connect(ui->moveDownButton, &QToolButton::clicked, this, &LemonLime::moveDownTask);
	connect(ui->resultViewer, &ResultViewer::itemSelectionChanged, this, &LemonLime::viewerSelectionChanged);
	connect(ui->resultViewer, &ResultViewer::contestantDeleted, this, &LemonLime::contestantDeleted);
	connect(ui->statementEdit, &StatementEditWidget::pdfFileNameChanged, ui->exportWidget,
	        &ExportWidget::setDefaultStatementFile);
	connect(ui->dataWidget, &DataWidget::contestModified, this, [this] {
		if (! curContest)
			return;

		ui->summary->setContest(curContest);
		saveContest(curFile);
	});
	connect(ui->dataWidget, &DataWidget::statusChanged, this,
	        [this](const QString &message) { ui->statusBar->showMessage(message); });
	connect(ui->newAction, &QAction::triggered, this, &LemonLime::newAction);
	connect(ui->openAction, &QAction::triggered, this, &LemonLime::loadAction);
	connect(ui->saveAction, &QAction::triggered, this, &LemonLime::saveAction);
	connect(ui->openFolderAction, &QAction::triggered, this, &LemonLime::openFolderAction);
	connect(ui->closeAction, &QAction::triggered, this, &LemonLime::closeAction);
	connect(ui->addTasksAction, &QAction::triggered, this, &LemonLime::addTasksAction);
	connect(ui->addProblemTasksAction, &QAction::triggered, this, &LemonLime::addProblemTasksAction);
	connect(ui->exportAction, &QAction::triggered, this, &LemonLime::exportResult);
	connect(ui->actionExportStatistics, &QAction::triggered, this, &LemonLime::exportStatistics);
	connect(ui->aboutAction, &QAction::triggered, this, &LemonLime::aboutLemon);
	connect(ui->actionManual, &QAction::triggered, this, &LemonLime::actionManual);
	connect(ui->actionMore, &QAction::triggered, this, &LemonLime::actionMore);
	connect(ui->actionChangeContestName, &QAction::triggered, this, &LemonLime::changeContestName);
	connect(ui->actionNewDay, &QAction::triggered, this, &LemonLime::newDayAction);
	connect(ui->actionRemoveDay, &QAction::triggered, this, &LemonLime::removeDayAction);
	connect(ui->actionRenameProject, &QAction::triggered, this, &LemonLime::renameProjectAction);
	ui->actionNewDay->setEnabled(false);
	ui->actionRemoveDay->setEnabled(false);
	ui->actionRenameProject->setEnabled(false);
	ui->menuDays->setEnabled(false);
	connect(ui->exitAction, &QAction::triggered, this, &LemonLime::close);

	QSettings settings;
	QSize _size = settings.value("WindowSize", size()).toSize();
	resize(_size);

	autoSaveTimer.callOnTimeout([this]() {
		if (curContest)
			saveAction();
	});
	using namespace std::chrono_literals;
	autoSaveTimer.start(30s);
}

LemonLime::~LemonLime() {
	delete TaskMenu;
	delete ui;
}

void LemonLime::changeEvent(QEvent *event) {
	if (event->type() == QEvent::LanguageChange) {
		ui->retranslateUi(this);
		ui->resultViewer->refreshViewer();
		ui->statisticsBrowser->refresh();
	}
}

void LemonLime::closeEvent(QCloseEvent *) {
	ui->statementEdit->saveIfNeeded();

	if (curContest)
		saveContest(curFile);

	settings->saveSettings();
	QSettings settings;
	settings.setValue("WindowSize", size());
}

auto LemonLime::getSplashTime() -> int { return settings->getSplashTime(); }

void LemonLime::welcome() {
	if (settings->getCompilerList().empty()) {
		auto *wizard = new AddCompilerWizard(this);

		if (wizard->exec() == QDialog::Accepted) {
			QList<Compiler *> compilerList = wizard->getCompilerList();

			for (auto &i : compilerList)
				settings->addCompiler(i);
		}

		delete wizard;
	}

	auto *dialog = new WelcomeDialog(this);
	dialog->setRecentContest(settings->getRecentContest());

	if (dialog->exec() == QDialog::Accepted) {
		settings->setRecentContest(dialog->getRecentContest());

		if (dialog->getCurrentTab() == 0) {
			loadContest(dialog->getSelectedContest());
		} else {
			newContest(dialog->getContestTitle(), dialog->getSavingName(), dialog->getContestPath());
		}
	} else {
		settings->setRecentContest(dialog->getRecentContest());
	}

	delete dialog;
}

void LemonLime::insertWatchPath(const QString &curDir, QFileSystemWatcher *watcher) {
	watcher->addPath(curDir);
	QDir dir(curDir);
	QStringList list = dir.entryList(QDir::AllDirs | QDir::NoDotAndDotDot);

	for (int i = 0; i < list.size(); i++) {
		insertWatchPath(curDir + list[i] + QDir::separator(), watcher);
	}
}

void LemonLime::resetDataWatcher() {
	if (dataWatcherTimer)
		dataWatcherTimer->start();
}

void LemonLime::releaseDataWatcher() {
	delete dataDirWatcher;
	dataDirWatcher = nullptr;
}

void LemonLime::rebuildDataWatcher() {
	releaseDataWatcher();
	dataDirWatcher = new QFileSystemWatcher(this);
	insertWatchPath(Settings::dataPath(), dataDirWatcher);
	connect(dataDirWatcher, &QFileSystemWatcher::directoryChanged, this, &LemonLime::resetDataWatcher);
	connect(dataDirWatcher, &QFileSystemWatcher::fileChanged, this, &LemonLime::resetDataWatcher);
	emit dataPathChanged();
}

void LemonLime::refreshSummary() {
	if (! ui->summary->isEnabled())
		return;

	ui->summary->setContest(curContest);
}

void LemonLime::summarySelectionChanged() {
	if (! ui->summary->isEnabled())
		return;

	QTreeWidgetItem *curItem = ui->summary->currentItem();

	if (! curItem) {
		ui->taskEdit->setEditTask(nullptr);
		ui->editWidget->setCurrentIndex(0);
		return;
	}

	int index = ui->summary->indexOfTopLevelItem(curItem);

	if (index != -1) {
		ui->taskEdit->setEditTask(curContest->getTask(index));
		ui->editWidget->setCurrentIndex(1);
	} else {
		QTreeWidgetItem *parentItem = curItem->parent();
		int taskIndex = ui->summary->indexOfTopLevelItem(parentItem);
		int testCaseIndex = parentItem->indexOfChild(curItem);
		Task *curTask = curContest->getTask(taskIndex);
		TestCase *curTestCase = curTask->getTestCase(testCaseIndex);
		ui->testCaseEdit->setEditTestCase(curTestCase, curTask->getTaskType() == Task::Traditional ||
		                                                   curTask->getTaskType() == Task::Interaction ||
		                                                   curTask->getTaskType() == Task::Communication ||
		                                                   curTask->getTaskType() == Task::CommunicationExec);
		ui->editWidget->setCurrentIndex(2);
	}
}

void LemonLime::showOptionsDialog() {
	auto *dialog = new OptionsDialog(this);
	dialog->resetEditSettings(settings);

	if (dialog->exec() == QDialog::Accepted) {
		settings->copyFrom(dialog->getEditSettings());
		LemonLimeTranslator->InstallTranslation(settings->getUiLanguage());
		ui->testCaseEdit->setSettings(settings);

		if (curContest) {
			const QList<Task *> &taskList = curContest->getTaskList();

			for (auto *i : taskList)
				i->refreshCompilerConfiguration(settings);
		}
	}

	ui->resultViewer->refreshViewer();
	ui->statisticsBrowser->refresh();
	delete dialog;
}

void LemonLime::showContestSettingsDialog() {
	if (! curContest)
		return;

	auto *dialog = new ContestSettingsDialog(this);
	dialog->setSettings(settings);
	dialog->resetEditContest(curContest);

	if (dialog->exec() == QDialog::Accepted) {
		dialog->applyTo(curContest);
		refreshSummary();
		ui->resultViewer->refreshViewer();
		ui->statisticsBrowser->refresh();
		// Regions (and the other contest settings) change what the export tab offers.
		ui->exportWidget->scheduleRefresh();
		saveContest(curFile);
	}

	delete dialog;
}

void LemonLime::judgeExtButtonFlip(bool stat) {
	ui->judgeAllButton->setEnabled(stat);
	ui->judgeAllAction->setEnabled(stat);
	ui->judgeUnjudgedButton->setEnabled(stat);
	ui->judgeUnjudgedAction->setEnabled(stat);
	ui->judgeGreyAction->setEnabled(stat);
	ui->judgeMagentaAction->setEnabled(stat);
}

void LemonLime::refreshButtonClicked() {
	curContest->refreshContestantList();
	ui->resultViewer->refreshViewer();
	ui->statisticsBrowser->refresh();
	judgeExtButtonFlip(curContest && ! curContest->getContestantList().isEmpty());
	ui->cleanupAction->setEnabled(true);
	ui->refreshAction->setEnabled(true);
}

void removePath(const QString &path) {
	if (path.isEmpty())
		return;

	QDir dir(path);

	if (! dir.exists())
		return;

	dir.setFilter(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden);

	for (const auto &fi : dir.entryInfoList()) {
		if (fi.isFile() || fi.isSymLink())
			fi.dir().remove(fi.fileName());
		else
			removePath(fi.absoluteFilePath());
	}

	dir.rmpath(dir.absolutePath());
}

void copyPath(const QString &fromPath, const QString &toPath) {
	QDir dir(fromPath);

	if (! dir.exists())
		return;

	QString fpath = fromPath + QDir::separator();
	QString tpath = toPath + QDir::separator();
	dir.setFilter(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden);

	for (const auto &fi : dir.entryInfoList()) {
		QString fn = fpath + fi.fileName();
		QString tn = tpath + fi.fileName();

		if (fi.isFile() || fi.isSymLink())
			QFile::copy(fn, tn);
		else {
			QDir toDir(toPath);
			toDir.mkpath(fi.fileName());
			copyPath(fn, tn);
		}
	}
}

void LemonLime::cleanupButtonClicked() {
	QString text;
	text += tr("Are you sure to Clean up Files?") + "<br>";
	QMessageBox::StandardButton res =
	    QMessageBox::warning(this, tr("Clean up Files"), text, QMessageBox::Yes | QMessageBox::No,
	                         QMessageBox::No);

	if (res == QMessageBox::Yes) {
		const bool organizeStructure =
		    QMessageBox::question(this, tr("Clean up Files"), tr("Organize file structure?"),
		                          QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes;
		QDir basDir(Settings::sourcePath());
		basDir.setFilter(QDir::Dirs | QDir::NoDotAndDotDot);
		QFileInfoList basDirLis = basDir.entryInfoList();
		int tarcnt = basDirLis.size();
		QString backupFolder = "answers_bak_%1";
		int backupNum = 0;
		QDir tempBackupLoca;

		while (tempBackupLoca.exists(backupFolder.arg(backupNum)))
			backupNum++;

		backupFolder = backupFolder.arg(backupNum);
		text = tr("Making backup files to dir <br> `%1'?").arg(backupFolder) + "<br>";
		QMessageBox::StandardButton doBackup = QMessageBox::information(
		    this, tr("Clean up Files"), text, QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes);

		if (doBackup == QMessageBox::Yes) {
			QDir bkLoca;

			if (bkLoca.exists(backupFolder)) {
				QMessageBox::information(this, tr("Clean up Files"),
				                         tr("Aborted: `%1' already exist.").arg(backupFolder));
				return;
			}

			if (! bkLoca.mkpath(backupFolder)) {
				QMessageBox::information(this, tr("Clean up Files"),
				                         tr("Aborted: Cannot make dir `%1'.").arg(backupFolder));
				return;
			}

			bkLoca = QDir(backupFolder);
			auto *bkProcess = new QProgressDialog(tr("Making Backup..."), "", 0, 0, this);
			bkProcess->setWindowModality(Qt::WindowModal);
			bkProcess->setWindowFlags(windowFlags() | Qt::FramelessWindowHint);
			bkProcess->setMinimumDuration(0);
			bkProcess->setCancelButton(nullptr);
			bkProcess->setRange(0, tarcnt);
			bkProcess->setValue(0);
			QCoreApplication::processEvents();
			basDir.setFilter(QDir::Dirs | QDir::NoDotAndDotDot);

			for (const auto &conDirWho : basDir.entryInfoList()) {
				bkLoca.mkpath(conDirWho.fileName());
				copyPath(conDirWho.path() + QDir::separator() + conDirWho.fileName(),
				         bkLoca.path() + QDir::separator() + conDirWho.fileName());
				bkProcess->setValue(bkProcess->value() + 1);
				QCoreApplication::processEvents();
			}

			delete bkProcess;
		}

		auto *process = new QProgressDialog(tr("Cleaning"), "", 0, 0, this);
		process->setWindowModality(Qt::WindowModal);
		process->setWindowFlags(windowFlags() | Qt::FramelessWindowHint);
		process->setMinimumDuration(0);
		process->setCancelButton(nullptr);
		process->setRange(0, 5);
		process->setValue(0);
		process->setLabelText(tr("Working on it..."));
		QCoreApplication::processEvents();
		process->setRange(0, tarcnt + 5);
		process->setValue(0);
		process->setModal(true);
		process->setLabelText(tr("Fetching Data..."));
		QCoreApplication::processEvents();
		QSet<QString> tarNameSet;
		QSet<QString> nameSet;
		QMap<QString, int> typeSet;
		QMap<QString, QString> origSet;
		QList<Task *> taskList = curContest->getTaskList();
		process->setValue(1);
		process->setLabelText(tr("Initing..."));
		QCoreApplication::processEvents();

		for (int i = 0; i < taskList.size(); i++) {
			QString taskName = taskList[i]->getSourceFileName();
			typeSet[taskName] = i;
			nameSet.insert(taskName);

			if (taskList[i]->getTaskType() == Task::AnswersOnly) {
				for (auto *j : taskList[i]->getTestCaseList()) {
					for (const auto &k : j->getInputFiles()) {
						QString temp = QFileInfo(k).completeBaseName();
						tarNameSet.insert(temp);
						origSet[temp] = taskName;
					}
				}
			} else if (taskList[i]->getTaskType() == Task::Communication ||
			           taskList[i]->getTaskType() == Task::CommunicationExec) {
				QStringList sourcePaths = taskList[i]->getSourceFilesPath();

				for (const auto &j : sourcePaths) {
					QString temp = QFileInfo(j).completeBaseName();
					tarNameSet.insert(temp);
					origSet[temp] = taskName;
				}
			} else {
				tarNameSet.insert(taskName);
				origSet[taskName] = taskName;
			}
		}

		process->setValue(5);
		process->setLabelText(tr("Now Cleaning..."));
		QCoreApplication::processEvents();
		basDir.setFilter(QDir::Dirs | QDir::NoDotAndDotDot);
		int failedMoveCount = 0;
		int failedRemovalCount = 0;

		for (const auto &conDirWho : basDir.entryInfoList()) {
			QDir contestantDir(conDirWho.filePath());
			if (organizeStructure) {
				for (const auto &taskName : nameSet)
					contestantDir.mkpath(taskName);
			}

			QList<QPair<QString, Task *>> codeFiles;
			QList<QString> filesToRemove;
			QDirIterator fileIterator(conDirWho.filePath(), QDir::Files | QDir::Hidden | QDir::System,
			                          QDirIterator::Subdirectories);
			while (fileIterator.hasNext()) {
				const QString filePath = fileIterator.next();
				const QFileInfo fileInfo(filePath);
				const QString baseName = fileInfo.completeBaseName();
				Task *task = nullptr;

				if (!fileInfo.suffix().isEmpty() &&
				    fileInfo.suffix().compare(QStringLiteral("exe"), Qt::CaseInsensitive) != 0 &&
				    tarNameSet.contains(baseName)) {
					const QString taskName = origSet.value(baseName);
					const int taskIndex = typeSet.value(taskName, -1);
					if (taskIndex >= 0) {
						task = taskList[taskIndex];
						const Task::TaskType taskType = task->getTaskType();
						if (taskType == Task::AnswersOnly) {
							if (fileInfo.suffix().compare(task->getAnswerFileExtension(),
							                              Qt::CaseInsensitive) != 0)
								task = nullptr;
						} else if (taskType == Task::Traditional || taskType == Task::Interaction ||
						           taskType == Task::Communication || taskType == Task::CommunicationExec) {
							const bool isInputOrOutput = fileInfo.fileName() == task->getInputFileName() ||
							                             fileInfo.fileName() == task->getOutputFileName();
							bool hasValidSourceExtension = false;
							for (const auto *compiler : settings->getCompilerList()) {
								if (task->getCompilerConfiguration(compiler->getCompilerName()) ==
								    QStringLiteral("disable"))
									continue;
								for (const auto &extension : compiler->getSourceExtensions()) {
									if (fileInfo.suffix().compare(extension, Qt::CaseInsensitive) == 0) {
										hasValidSourceExtension = true;
										break;
									}
								}
								if (hasValidSourceExtension)
									break;
							}
							if (isInputOrOutput || !hasValidSourceExtension)
								task = nullptr;
						} else {
							task = nullptr;
						}
					}
				}

				if (!task)
					filesToRemove.append(filePath);
				else
					codeFiles.append(qMakePair(filePath, task));
			}

			for (const auto &filePath : filesToRemove) {
				if (!QFile::remove(filePath) && QFileInfo::exists(filePath))
					failedRemovalCount++;
			}

			if (organizeStructure) {
				for (const auto &codeFile : codeFiles) {
					const QString targetDirectory =
					    conDirWho.filePath() + QDir::separator() + codeFile.second->getSourceFileName();
					const QString targetPath =
					    targetDirectory + QDir::separator() + QFileInfo(codeFile.first).fileName();
					if (codeFile.first == targetPath)
						continue;
					if (QFileInfo::exists(targetPath) || !QFile::rename(codeFile.first, targetPath))
						failedMoveCount++;
				}

				QDirIterator directoryIterator(conDirWho.filePath(), QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot,
				                               QDirIterator::Subdirectories);
				QStringList directories;
				while (directoryIterator.hasNext())
					directories.append(directoryIterator.next());
				std::sort(directories.begin(), directories.end(),
				          [](const QString &left, const QString &right) { return left.size() > right.size(); });
				for (const auto &directory : directories) {
					if (QFileInfo(directory).path() == conDirWho.filePath() &&
					    nameSet.contains(QFileInfo(directory).fileName()))
						continue;
					QDir().rmdir(directory);
				}

			}

			process->setValue(process->value() + 1);
			QCoreApplication::processEvents();
		}

		if (failedMoveCount > 0 || failedRemovalCount > 0) {
			QStringList warnings;
			if (failedMoveCount > 0)
				warnings.append(tr("Could not move %1 code file(s); they were left in place.").arg(failedMoveCount));
			if (failedRemovalCount > 0)
				warnings.append(tr("Could not remove %1 file(s) with invalid extensions.").arg(failedRemovalCount));
			QMessageBox::warning(this, tr("Clean up Files"), warnings.join(QLatin1Char('\n')));
		}

		delete process;
		text = tr("Finished.") + "<br>";
		QMessageBox::information(this, tr("Clean up Files"), text);
	} else {
		QMessageBox::information(this, tr("Clean up Files"), tr("Aborted"));
	}
}

void LemonLime::tabIndexChanged(int index) {
	if (index != 1) {
		judgeExtButtonFlip(false);
		ui->judgeAction->setEnabled(false);
		ui->judgeButton->setEnabled(false);
		ui->cleanupAction->setEnabled(false);
		ui->refreshAction->setEnabled(false);

		if (index == 2) {
			ui->statisticsBrowser->refresh();
		}
	} else {
		QList<QTableWidgetSelectionRange> selectionRange = ui->resultViewer->selectedRanges();

		if (! selectionRange.empty()) {
			ui->judgeAction->setEnabled(true);
			ui->judgeButton->setEnabled(true);
		} else {
			ui->judgeAction->setEnabled(false);
			ui->judgeButton->setEnabled(false);
		}

		judgeExtButtonFlip(curContest && ! curContest->getContestantList().isEmpty());
		ui->cleanupAction->setEnabled(true);
		ui->refreshAction->setEnabled(true);
	}
}

void LemonLime::moveUpTask() {
	QTreeWidgetItem *curItem = ui->summary->currentItem();

	if (! curItem)
		return;

	int index = ui->summary->indexOfTopLevelItem(curItem);
	curContest->swapTask(index - 1, index);
	ui->summary->setContest(curContest);
	ui->resultViewer->refreshViewer();
	ui->statisticsBrowser->refresh();
	curItem = ui->summary->topLevelItem(index - 1);

	if (! curItem)
		curItem = ui->summary->topLevelItem(index);

	if (curItem)
		ui->summary->setCurrentItem(curItem);
}

void LemonLime::moveDownTask() {
	QTreeWidgetItem *curItem = ui->summary->currentItem();

	if (! curItem)
		return;

	int index = ui->summary->indexOfTopLevelItem(curItem);
	curContest->swapTask(index + 1, index);
	ui->summary->setContest(curContest);
	ui->resultViewer->refreshViewer();
	ui->statisticsBrowser->refresh();
	curItem = ui->summary->topLevelItem(index + 1);

	if (! curItem)
		curItem = ui->summary->topLevelItem(index);

	if (curItem)
		ui->summary->setCurrentItem(curItem);
}

void LemonLime::viewerSelectionChanged() {
	QList<QTableWidgetSelectionRange> selectionRange = ui->resultViewer->selectedRanges();

	if (! selectionRange.empty()) {
		ui->judgeButton->setEnabled(true);
		ui->judgeAction->setEnabled(true);
	} else {
		ui->judgeButton->setEnabled(false);
		ui->judgeAction->setEnabled(false);
	}
}

void LemonLime::contestantDeleted() {
	judgeExtButtonFlip(curContest && ! curContest->getContestantList().isEmpty());
	ui->cleanupAction->setEnabled(true);
	ui->refreshAction->setEnabled(true);
}

void LemonLime::saveContest(const QString &fileName) {
	if (fileName.isEmpty())
		return;

	const QString target = QFileInfo(fileName).absoluteFilePath();

	bool projectTarget = ! projectFile.isEmpty() && target == QFileInfo(projectFile).absoluteFilePath();

	if (! projectTarget && QFileInfo::exists(target)) {
		QFile probe(target);

		if (probe.open(QFile::ReadOnly)) {
			const QJsonObject object = QJsonDocument::fromJson(probe.readAll()).object();
			projectTarget = DayProject::isProjectObject(object);
		}
	}

	if (projectTarget) {
		LOG("Refused to overwrite a project file:", target);
		ui->statusBar->showMessage(tr("Save Failed"), 1000);
		WARN(target, "Save Failed");
		return;
	}

	QApplication::setOverrideCursor(Qt::WaitCursor);
	QString error;
	const bool saved = DayStorage::save(target, curContest, &error);
	QApplication::restoreOverrideCursor();

	if (! saved) {
		QMessageBox::warning(this, tr("Error"),
		                     error.isEmpty() ? tr("Cannot save file %1").arg(target) : error,
		                     QMessageBox::Close);
		ui->statusBar->showMessage(tr("Save Failed"), 1000);
		WARN(target, "Save Failed");
		return;
	}

	ui->statusBar->showMessage(tr("Saved"), 1000);
}

void LemonLime::loadContest(const QString &filePath) {
	bool isProject = false;

	{
		QFile probe(filePath);

		if (probe.open(QFile::ReadOnly)) {
			char firstChar;
			probe.peek(&firstChar, 1);

			if (firstChar == '[' || firstChar == '{') {
				QJsonParseError err;
				const QJsonObject obj = QJsonDocument::fromJson(probe.readAll(), &err).object();
				isProject = (err.error == 0 && DayProject::isProjectObject(obj));
			}
		}
	}

	if (isProject) {
		loadProject(filePath);
		return;
	}

	curProject = DayProject();
	projectFile.clear();
	curDayIndex = 0;
	loadDay(QFileInfo(filePath).absoluteFilePath());
}

void LemonLime::loadProject(const QString &path) {
	QFile file(path);

	if (! file.open(QFile::ReadOnly)) {
		QMessageBox::warning(this, tr("Error"),
		                     tr("Cannot open file %1").arg(QFileInfo(path).fileName()), QMessageBox::Close);
		return;
	}

	QJsonParseError err;
	const QByteArray contents = file.readAll();
	// Close before any UI flow: creating a contest day rewrites this file, and an
	// open read handle prevents the atomic replace on Windows.
	file.close();
	const QJsonObject obj = QJsonDocument::fromJson(contents, &err).object();

	if (err.error != 0 || ! DayProject::isProjectObject(obj)) {
		QMessageBox::warning(this, tr("Error"),
		                     tr("File %1 is broken").arg(QFileInfo(path).fileName()), QMessageBox::Close);
		return;
	}

	curProject = DayProject::fromJson(obj);
	projectFile = QFileInfo(path).absoluteFilePath();
	curDayIndex = -1;

	chooseDay();
}

void LemonLime::migrateLayout() {
	const QString oldData = QStringLiteral("data");
	const QString oldSource = QStringLiteral("source");
	const QString newData = QStringLiteral("problem");
	const QString newSource = QStringLiteral("answers");

	if (QDir(oldSource).exists()) {
		if (! QDir(newSource).exists())
			QDir().rename(oldSource, newSource);
		else {
			QDir().mkpath(newSource);
			copyPath(oldSource, newSource);
			removePath(oldSource);
		}
	}

	if (QDir(oldData).exists()) {
		QDir().mkpath(newData);

		for (const QFileInfo &fi : QDir(oldData).entryInfoList(QDir::NoDotAndDotDot | QDir::AllEntries)) {
			if (fi.isDir()) {
				const QString target =
				    newData + QDir::separator() + fi.fileName() + QDir::separator() + QStringLiteral("data");
				QDir().mkpath(target);

				for (const QFileInfo &f : QDir(fi.absoluteFilePath()).entryInfoList(QDir::Files))
					if (! QFile::exists(target + QDir::separator() + f.fileName()))
						QFile::copy(f.absoluteFilePath(), target + QDir::separator() + f.fileName());
			} else {
				const QString target = newData + QDir::separator() + fi.fileName();

				if (! QFile::exists(target))
					QFile::copy(fi.absoluteFilePath(), target);
			}
		}

		removePath(oldData);
		LOG("Legacy data/ migrated to problem/");
	}

	const int repairedItems = repairBrokenConfiguration();

	if (repairedItems > 0) {
		saveContest(curFile);
		ui->statusBar->showMessage(tr("Repaired %1 broken configuration item(s)").arg(repairedItems), 5000);
	}
}

int LemonLime::repairBrokenConfiguration() {
	if (! curContest)
		return 0;

	const ContestRepairReport report = curContest->repairBrokenConfiguration();

	for (const QString &change : report.changes)
		LOG("Repaired configuration:", change);

	for (const QString &item : report.unresolved)
		WARN("Unresolved configuration item:", item);

	if (! report.changes.isEmpty())
		LOG("Repaired", report.changes.size(), "broken configuration item(s)");

	return report.changes.size();
}

void LemonLime::loadDay(const QString &filePath) {
	if (curContest)
		closeAction();

	auto *loaded = new Contest(this);
	const QString name = QFileInfo(filePath).fileName();

	auto abort = [this, loaded]() {
		delete loaded;
		curContest = nullptr;
		curFile.clear();
	};

	QApplication::setOverrideCursor(Qt::WaitCursor);
	loaded->setSettings(settings);
	QString error;
	bool migrated = false;
	const bool loadedOk = DayStorage::load(filePath, loaded, &error, &migrated);
	QApplication::restoreOverrideCursor();

	if (! loadedOk) {
		QMessageBox::warning(this, tr("Error"),
		                     error.isEmpty() ? tr("File %1 is broken").arg(name) : error,
		                     QMessageBox::Close);
		abort();
		return;
	}

	curContest = loaded;
	const QString absolutePath = QFileInfo(filePath).absoluteFilePath();
	curFile = absolutePath;
	QDir::setCurrent(QFileInfo(absolutePath).path());
	migrateLayout();
	if (migrated)
		ui->statusBar->showMessage(tr("Legacy contest format migrated"), 3000);
	QDir().mkdir(Settings::dataPath());
	QDir().mkdir(Settings::sourcePath());
	QDir().mkdir(Settings::importPath());
	QDir().mkpath(Settings::statementPath());
	Settings::ensureDistDirs();
	Settings::ensureDayFolderOrdering(QDir::currentPath());

	for (auto *task : curContest->getTaskList()) {
		const QString base = task->getSourceFileName().isEmpty() ? task->getProblemTitle()
		                                                        : task->getSourceFileName();
		Settings::ensureTaskDirs(base);

		if (task->getTaskType() == Task::Interaction)
			task->prepareInteraction();
	}

	ui->summary->setContest(curContest);
	ui->resultViewer->setContest(curContest);
	ui->resultViewer->refreshViewer();
	ui->statisticsBrowser->setContest(curContest);
	ui->statisticsBrowser->refresh();
	ui->tabWidget->setVisible(true);
	resetDataWatcher();
	ui->closeAction->setEnabled(true);
	ui->openFolderAction->setEnabled(true);
	ui->saveAction->setEnabled(true);
	ui->addTasksAction->setEnabled(true);
	ui->addProblemTasksAction->setEnabled(true);
	ui->exportAction->setEnabled(true);
	ui->actionExportStatistics->setEnabled(true);
	ui->actionChangeContestName->setEnabled(true);
	ui->actionContestSettings->setEnabled(true);
	ui->actionNewDay->setEnabled(! projectFile.isEmpty());
	ui->actionRemoveDay->setEnabled(! projectFile.isEmpty());
	ui->actionRenameProject->setEnabled(true);
	ui->cleanupAction->setEnabled(false);
	ui->refreshAction->setEnabled(false);
	refreshDayMenu();

	if (projectFile.isEmpty())
		setWindowTitle(tr("LemonLime-ng - %1").arg(curContest->getContestTitle()));
	else
		setWindowTitle(
		    tr("LemonLime-ng - %1 / %2").arg(curProject.title, curContest->getContestTitle()));

	ui->tabWidget->setCurrentIndex(0);
	const QString dayTitle =
	    (projectFile.isEmpty() || curDayIndex < 0 || curDayIndex >= curProject.days.size())
	        ? QString()
	        : curProject.days[curDayIndex].title;
	const QString projectTitle =
	    projectFile.isEmpty() ? curContest->getContestTitle() : curProject.title;
	ui->statementEdit->setDayContext(curContest, QFileInfo(curFile).completeBaseName(), dayTitle,
	                                 projectTitle);
	ui->statementEdit->reload();
	ui->dataWidget->setSettings(settings);
	ui->dataWidget->setContest(curContest);
	ui->exportWidget->setDayFile(curFile);
	ui->exportWidget->setContest(curContest);
	ui->exportWidget->setDefaultStatementFile(ui->statementEdit->pdfFileName());
	QApplication::restoreOverrideCursor();
	LOG("Contest -", curContest->getContestTitle(), "loaded successfully");
}

void LemonLime::newContest(const QString &title, const QString &savingName, const QString &path) {
	QString projectFileName = savingName.trimmed();
	if (projectFileName.isEmpty() || projectFileName.contains(QLatin1Char('/')) ||
	    projectFileName.contains(QLatin1Char('\\'))) {
		QMessageBox::warning(this, tr("New Contest"), tr("The saving name cannot contain path separators."),
		                     QMessageBox::Close);
		return;
	}

	if (! projectFileName.endsWith(QStringLiteral(".conf"), Qt::CaseInsensitive))
		projectFileName += QStringLiteral(".conf");

	if (! QDir(path).exists() && ! QDir().mkpath(path)) {
		QMessageBox::warning(this, tr("Error"), tr("Cannot make contest path"), QMessageBox::Close);
		return;
	}

	if (curContest)
		closeAction();

	curProject = DayProject();
	curProject.title = title;
	projectFile = QDir(path).absoluteFilePath(projectFileName);
	curDayIndex = -1;

	if (! saveProjectFile()) {
		projectFile.clear();
		return;
	}

	QStringList recentContest = settings->getRecentContest();
	recentContest.append(QDir::toNativeSeparators(projectFile));
	settings->setRecentContest(recentContest);
	LOG("New Contest -", title);

	chooseDay(true);
}

void LemonLime::newAction() {
	auto *dialog = new NewContestDialog(this);

	if (dialog->exec() == QDialog::Accepted) {
		newContest(dialog->getContestTitle(), dialog->getSavingName(), dialog->getContestPath());
	}

	delete dialog;
}

void LemonLime::closeAction() {
	ui->statementEdit->saveIfNeeded();
	saveContest(curFile);
	releaseDataWatcher();
	ui->summary->setContest(nullptr);
	ui->taskEdit->setEditTask(nullptr);
	ui->resultViewer->setContest(nullptr);
	ui->statisticsBrowser->setContest(nullptr);
	ui->exportWidget->setContest(nullptr);
	ui->dataWidget->setContest(nullptr);
	delete curContest;
	curContest = nullptr;
	ui->tabWidget->setCurrentIndex(0);
	ui->tabWidget->setVisible(false);
	ui->closeAction->setEnabled(false);
	ui->openFolderAction->setEnabled(false);
	ui->saveAction->setEnabled(false);
	ui->addTasksAction->setEnabled(false);
	ui->addProblemTasksAction->setEnabled(false);
	ui->exportAction->setEnabled(false);
	ui->actionExportStatistics->setEnabled(false);
	ui->actionChangeContestName->setEnabled(false);
	ui->actionContestSettings->setEnabled(false);
	ui->actionNewDay->setEnabled(false);
	ui->actionRemoveDay->setEnabled(false);
	ui->actionRenameProject->setEnabled(false);
	ui->menuDays->setEnabled(false);
	ui->cleanupAction->setEnabled(false);
	ui->refreshAction->setEnabled(false);
	setWindowTitle(tr("LemonLime-ng"));
}

void LemonLime::saveAction() { saveContest(curFile); }

void LemonLime::openFolderAction() { QDesktopServices::openUrl(QUrl::fromLocalFile(QDir::currentPath())); }

void LemonLime::loadAction() {
	auto *dialog = new OpenContestDialog(this);
	dialog->setRecentContest(settings->getRecentContest());
	QStringList recentContest = dialog->getRecentContest();

	if (dialog->exec() == QDialog::Accepted) {
		QString selectedContest = dialog->getSelectedContest();

		for (int i = 0; i < recentContest.size(); i++) {
			if (recentContest[i] == selectedContest) {
				recentContest.removeAt(i);
				break;
			}
		}

		recentContest.prepend(selectedContest);
		loadContest(selectedContest);
	}

	settings->setRecentContest(recentContest);
	delete dialog;
}

void LemonLime::getFiles(const QString &path, const QStringList &filters, QMap<QString, QString> &files) {
	QDir dir(path);

	if (! filters.isEmpty())
		dir.setNameFilters(filters);

	QFileInfoList list = dir.entryInfoList(QDir::Files);

	for (auto &i : list) {
		files.insert(i.completeBaseName(), i.fileName());
	}
}

void LemonLime::addTask(const QString &title, const QList<std::pair<QString, QString>> &testCases,
                        int fullScore, int timeLimit, int memoryLimit) {
	Task *newTask = new Task;
	newTask->setProblemTitle(title);
	newTask->setSourceFileName(title);
	newTask->setInputFileName(title + ".in");
	newTask->setOutputFileName(title + ".out");
	newTask->refreshCompilerConfiguration(settings);
	newTask->setAnswerFileExtension(settings->getDefaultOutputFileExtension());
	curContest->addTask(newTask);
	Settings::ensureTaskDirs(title);
	DataGenerator::ensureSolutionTemplate(Settings::dataPath() + newTask->getDirectoryName());

	for (const auto &testCase : testCases) {
		auto *newTestCase = new TestCase;
		newTestCase->setFullScore(fullScore);
		newTestCase->setTimeLimit(timeLimit);
		newTestCase->setMemoryLimit(memoryLimit);
		newTestCase->addSingleCase(title + QDir::separator() + QStringLiteral("data") + QDir::separator() +
		                               testCase.first,
		                           title + QDir::separator() + QStringLiteral("data") + QDir::separator() +
		                               testCase.second);
		newTask->addTestCase(newTestCase);
	}
}

void LemonLime::addTaskWithScoreScale(const QString &title,
                                      const QList<std::pair<QString, QString>> &testCases, int sumScore,
                                      int timeLimit, int memoryLimit, Task::TaskType taskType,
                                      Task::ComparisonMode comparisonMode,
                                      const QString &interactorSource, const QString &graderSource,
                                      const QString &checkerSource) {
	Task *newTask = new Task;
	newTask->setProblemTitle(title);
	newTask->setSourceFileName(title);
	newTask->setInputFileName(title + ".in");
	newTask->setOutputFileName(title + ".out");
	newTask->refreshCompilerConfiguration(settings);
	newTask->setAnswerFileExtension(settings->getDefaultOutputFileExtension());
	curContest->addTask(newTask);
	Settings::ensureTaskDirs(title);
	DataGenerator::ensureSolutionTemplate(Settings::dataPath() + newTask->getDirectoryName());

	newTask->setComparisonMode(comparisonMode);

	if (comparisonMode == Task::TestlibSpecialJudgeMode) {
		if (! checkerSource.isEmpty())
			installGraderFile(checkerSource, title, QStringLiteral("e_%1.cpp").arg(title));

		newTask->prepareSpecialJudge();
	}

	if (taskType == Task::AnswersOnly) {
		newTask->setTaskType(Task::AnswersOnly);
	} else if (taskType == Task::Interaction) {
		newTask->setTaskType(Task::Interaction);

		if (! interactorSource.isEmpty())
			installGraderFile(interactorSource, title, title + QStringLiteral(".h"));

		if (! graderSource.isEmpty())
			installGraderFile(graderSource, title, title + QStringLiteral("_grader.cpp"));

		newTask->prepareInteraction();
	}

	int scorePer = sumScore / testCases.size();
	int scoreLos = sumScore - scorePer * testCases.size();

	for (int i = 0; i < testCases.size(); i++) {
		auto *newTestCase = new TestCase;
		newTestCase->setFullScore(scorePer + static_cast<int>(i < scoreLos));
		newTestCase->setTimeLimit(timeLimit);
		newTestCase->setMemoryLimit(memoryLimit);
		newTestCase->addSingleCase(title + QDir::separator() + QStringLiteral("data") + QDir::separator() +
		                               testCases[i].first,
		                           title + QDir::separator() + QStringLiteral("data") + QDir::separator() +
		                               testCases[i].second);
		newTask->addTestCase(newTestCase);
	}
}

auto LemonLime::compareFileName(const std::pair<QString, QString> &a, const std::pair<QString, QString> &b)
    -> bool {
	return (a.first.length() < b.first.length()) ||
	       (a.first.length() == b.first.length() && QString::localeAwareCompare(a.first, b.first) < 0);
}

void LemonLime::addTasksAction() {
	QStringList list = QDir(Settings::importPath()).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
	QSet<QString> nameSet;
	QList<Task *> taskList = curContest->getTaskList();

	for (auto &i : taskList) {
		nameSet.insert(i->getSourceFileName());
	}

	QStringList nameList;
	QList<QList<std::pair<QString, QString>>> testCases;

	for (int i = 0; i < list.size(); i++) {
		if (! nameSet.contains(list[i])) {
			QStringList filters;
			filters = settings->getInputFileExtensions();

			if (filters.isEmpty())
				filters << "in";

			for (int j = 0; j < filters.size(); j++) {
				filters[j] = QString("*.") + filters[j];
			}

			QMap<QString, QString> inputFiles;
			getFiles(Settings::importPath() + list[i], filters, inputFiles);
			filters = settings->getOutputFileExtensions();

			if (filters.isEmpty())
				filters << "out" << "ans";

			for (int j = 0; j < filters.size(); j++) {
				filters[j] = QString("*.") + filters[j];
			}

			QMap<QString, QString> outputFiles;
			getFiles(Settings::importPath() + list[i], filters, outputFiles);
			QList<std::pair<QString, QString>> cases;
			QStringList baseNameList = inputFiles.keys();

			for (int j = 0; j < baseNameList.size(); j++) {
				if (outputFiles.contains(baseNameList[j])) {
					cases.append(std::make_pair(inputFiles[baseNameList[j]], outputFiles[baseNameList[j]]));
				}
			}

			std::sort(cases.begin(), cases.end(), compareFileName);

			if (! cases.isEmpty()) {
				nameList.append(list[i]);
				testCases.append(cases);
			}
		}
	}

	if (nameList.isEmpty()) {
		QMessageBox::warning(this, tr("LemonLime"), tr("No task found"), QMessageBox::Ok);
		return;
	}

	auto *dialog = new AddTaskDialog(this);
	dialog->setSourceRoot(Settings::importPath());
	dialog->resize(dialog->sizeHint());

	for (int i = 0; i < nameList.size(); i++) {
		dialog->addTask(nameList[i], qMax(100, testCases[i].size()), settings->getDefaultTimeLimit(),
		                settings->getDefaultMemoryLimit());
	}

	if (dialog->exec() == QDialog::Accepted) {
		for (int i = 0; i < nameList.size(); i++) {
			const QString taskName = nameList[i];
			const QString targetDir =
			    Settings::dataPath() + taskName + QDir::separator() + QStringLiteral("data");
			QDir().mkpath(targetDir);

			for (const auto &item : testCases[i]) {
				const QStringList names{item.first, item.second};

				for (const QString &fileName : names) {
					const QString source =
					    Settings::importPath() + taskName + QDir::separator() + fileName;
					const QString target = targetDir + QDir::separator() + fileName;

					if (! QFile::exists(source))
						continue;

					if (QFile::exists(target))
						QFile::remove(target);

					if (! QFile::rename(source, target)) {
						QFile::copy(source, target);
						QFile::remove(source);
					}
				}
			}

			const Task::TaskType taskType = dialog->getTaskType(i);
			const Task::ComparisonMode comparisonMode = dialog->getComparisonMode(i);
			const QString interactorSource = dialog->getInteractorSource(i);
			const QString graderSource = dialog->getGraderSource(i);
			const QString checkerSource = dialog->getCheckerSource(i);

			addTaskWithScoreScale(taskName, testCases[i], dialog->getFullScore(i), dialog->getTimeLimit(i),
			                      dialog->getMemoryLimit(i), taskType, comparisonMode, interactorSource,
			                      graderSource, checkerSource);

			QDir(Settings::importPath() + taskName).removeRecursively();
		}
	}

	ui->summary->setContest(curContest);
}

void LemonLime::addProblemTasksAction() {
	if (! curContest)
		return;

	QStringList inputFilters = settings->getInputFileExtensions();

	if (inputFilters.isEmpty())
		inputFilters << QStringLiteral("in");

	QStringList outputFilters = settings->getOutputFileExtensions();

	if (outputFilters.isEmpty())
		outputFilters << QStringLiteral("out") << QStringLiteral("ans");

	for (QString &filter : inputFilters)
		filter.prepend(QStringLiteral("*."));

	for (QString &filter : outputFilters)
		filter.prepend(QStringLiteral("*."));

	QMap<QString, Task *> tasksByDir;

	for (auto *task : curContest->getTaskList())
		tasksByDir.insert(task->getDirectoryName().toLower(), task);

	struct PendingTask {
		QString name;
		Task *task{nullptr};
		QList<std::pair<QString, QString>> cases;
		Task::TaskType taskType{Task::Traditional};
		Task::ComparisonMode comparisonMode{Task::IgnoreSpacesMode};
		QString interactorSource;
		QString graderSource;
		QString checkerSource;
	};

	QList<PendingTask> pendingTasks;
	const QStringList taskDirs =
	    QDir(Settings::dataPath()).entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);

	for (const QString &taskName : taskDirs) {
		const QString dataDir =
		    Settings::dataPath() + taskName + QDir::separator() + QStringLiteral("data");

		if (! QDir(dataDir).exists())
			continue;

		QMap<QString, QString> inputFiles;
		QMap<QString, QString> outputFiles;
		getFiles(dataDir, inputFilters, inputFiles);
		getFiles(dataDir, outputFilters, outputFiles);

		QList<std::pair<QString, QString>> cases;

		for (const QString &baseName : inputFiles.keys())
			if (outputFiles.contains(baseName))
				cases.append(std::make_pair(inputFiles.value(baseName), outputFiles.value(baseName)));

		std::sort(cases.begin(), cases.end(), compareFileName);

		if (cases.isEmpty())
			continue;

		PendingTask pending;
		pending.name = taskName;
		pending.task = tasksByDir.value(taskName.toLower(), nullptr);
		pending.cases = cases;

		const auto resolveStored = [](const QString &stored) {
			return stored.isEmpty() ? QString()
			                        : QFileInfo(Settings::dataPath() + stored).absoluteFilePath();
		};

		if (pending.task) {
			pending.taskType = pending.task->getTaskType();
			pending.comparisonMode = pending.task->getComparisonMode();

			if (pending.taskType == Task::Interaction) {
				pending.interactorSource = resolveStored(pending.task->getInteractor());
				pending.graderSource = resolveStored(pending.task->getGrader());
			}

			if (pending.comparisonMode == Task::TestlibSpecialJudgeMode)
				pending.checkerSource = resolveStored(pending.task->getSpecialJudge());
		} else {
			const QString header =
			    QFileInfo(Settings::dataPath() +
			              Settings::graderFilePath(taskName, taskName + QStringLiteral(".h")))
			        .absoluteFilePath();
			const QString grader =
			    QFileInfo(Settings::dataPath() +
			              Settings::graderFilePath(taskName,
			                                       taskName + QStringLiteral("_grader.cpp")))
			        .absoluteFilePath();

			if (QFileInfo::exists(header) && QFileInfo::exists(grader)) {
				pending.taskType = Task::Interaction;
				pending.interactorSource = header;
				pending.graderSource = grader;
			}
		}

		pendingTasks.append(pending);
	}

	if (pendingTasks.isEmpty()) {
		QMessageBox::information(this, tr("Configure Tasks from problem/"),
		                         tr("No task or data file needs to be added."));
		return;
	}

	auto *dialog = new AddTaskDialog(this);
	dialog->setSourceRoot(QDir(Settings::dataPath()).absolutePath());
	dialog->resize(dialog->sizeHint());

	for (int i = 0; i < pendingTasks.size(); i++) {
		const PendingTask &pending = pendingTasks[i];
		dialog->addTask(pending.name, qMax(100, pending.cases.size()),
		                settings->getDefaultTimeLimit(), settings->getDefaultMemoryLimit());
		dialog->setTaskConfiguration(i, pending.taskType, pending.comparisonMode,
		                             pending.interactorSource, pending.graderSource,
		                             pending.checkerSource);
	}

	if (dialog->exec() != QDialog::Accepted) {
		delete dialog;
		return;
	}

	QStringList configuredTasks;
	QMap<QString, int> configuredCases;

	for (int i = 0; i < pendingTasks.size(); i++) {
		const PendingTask &pending = pendingTasks[i];
		const Task::TaskType taskType = dialog->getTaskType(i);
		const Task::ComparisonMode comparisonMode = dialog->getComparisonMode(i);
		const QString interactorSource = dialog->getInteractorSource(i);
		const QString graderSource = dialog->getGraderSource(i);
		const QString checkerSource = dialog->getCheckerSource(i);
		Task *task = pending.task;
		const bool newTask = ! task;

		if (! task) {
			addTaskWithScoreScale(pending.name, pending.cases, dialog->getFullScore(i),
			                      dialog->getTimeLimit(i), dialog->getMemoryLimit(i), taskType,
			                      comparisonMode, interactorSource, graderSource, checkerSource);
			task = curContest->getTaskList().last();
		} else {
			while (! task->getTestCaseList().isEmpty())
				task->deleteTestCase(0);

			task->setProblemTitle(pending.name);
			task->setSourceFileName(pending.name);
			task->setInputFileName(pending.name + QStringLiteral(".in"));
			task->setOutputFileName(pending.name + QStringLiteral(".out"));
			task->setTaskType(taskType);
			task->setComparisonMode(comparisonMode);
			task->setAnswerFileExtension(settings->getDefaultOutputFileExtension());
			task->setInteractor(QString());
			task->setInteractorName(QString());
			task->setGrader(QString());
			task->setSpecialJudge(QString());

			if (taskType == Task::Interaction) {
				if (! interactorSource.isEmpty())
					installGraderFile(interactorSource, pending.name, pending.name + QStringLiteral(".h"));

				if (! graderSource.isEmpty())
					installGraderFile(graderSource, pending.name,
					                 pending.name + QStringLiteral("_grader.cpp"));

				task->prepareInteraction();
			}

			if (comparisonMode == Task::TestlibSpecialJudgeMode) {
				if (! checkerSource.isEmpty())
					installGraderFile(checkerSource, pending.name,
					                 QStringLiteral("e_%1.cpp").arg(pending.name));

				task->prepareSpecialJudge();
			}
		}

		task->setDefaultTimeLimit(dialog->getTimeLimit(i));
		task->setDefaultMemoryLimit(dialog->getMemoryLimit(i));

		if (! newTask) {
			const int scorePer = dialog->getFullScore(i) / pending.cases.size();
			const int scoreLoss = dialog->getFullScore(i) - scorePer * pending.cases.size();

			for (int j = 0; j < pending.cases.size(); j++) {
				auto *testCase = new TestCase;
				testCase->setFullScore(scorePer + static_cast<int>(j < scoreLoss));
				testCase->setTimeLimit(dialog->getTimeLimit(i));
				testCase->setMemoryLimit(dialog->getMemoryLimit(i));
				testCase->addSingleCase(pending.name + QDir::separator() + QStringLiteral("data") +
				                            QDir::separator() + pending.cases[j].first,
				                        pending.name + QDir::separator() + QStringLiteral("data") +
				                            QDir::separator() + pending.cases[j].second);
				task->addTestCase(testCase);
			}
		}

		configuredTasks.append(pending.name);
		configuredCases.insert(pending.name, pending.cases.size());
	}

	delete dialog;

	ui->summary->setContest(curContest);
	QStringList lines;

	if (! configuredTasks.isEmpty())
		lines.append(tr("Configured tasks: %1").arg(configuredTasks.join(QStringLiteral(", "))));

	for (auto it = configuredCases.constBegin(); it != configuredCases.constEnd(); ++it)
		lines.append(tr("Configured %1 test case(s) for %2").arg(it.value()).arg(it.key()));

	QMessageBox::information(this, tr("Configure Tasks from problem/"), lines.join(QChar('\n')));
}

void LemonLime::exportResult() { ExportUtil::exportResult(this, curContest); }

void LemonLime::exportStatistics() { StatisticsBrowser::exportStatistics(this, curContest); }

void LemonLime::changeContestName() {
	if (! curContest) {
		QMessageBox::warning(this, tr("Change Contest Day Title"), tr("No Contest Yet"));
		return;
	}

	bool confirmed = false;
	QString newName = QInputDialog::getText(this, tr("Change Contest Day Title"),
	                                        tr("Write the name you want."), QLineEdit::Normal,
	                                        tr("New Name"), &confirmed);

	if (! confirmed) {
		QMessageBox::warning(this, tr("Change Contest Day Title"), tr("The name did not changes."));
		return;
	}

	curContest->setContestTitle(newName);

	if (! projectFile.isEmpty() && curDayIndex >= 0 && curDayIndex < curProject.days.size()) {
		curProject.days[curDayIndex].title = newName;
		saveProjectFile();
		refreshDayMenu();
	}

	if (projectFile.isEmpty())
		setWindowTitle(tr("LemonLime-ng - %1").arg(curContest->getContestTitle()));
	else
		setWindowTitle(
		    tr("LemonLime-ng - %1 / %2").arg(curProject.title, curContest->getContestTitle()));

	ui->resultViewer->refreshViewer();
	ui->statisticsBrowser->refresh();
	saveContest(curFile);
}

bool LemonLime::saveProjectFile() {
	if (projectFile.isEmpty())
		return false;

	const QByteArray data = QJsonDocument(curProject.toJson()).toJson(QJsonDocument::Compact);

	if (! writeDataFile(projectFile, data)) {
		QMessageBox::warning(this, tr("Error"), tr("Cannot write file %1").arg(projectFile),
		                     QMessageBox::Close);
		return false;
	}

	return true;
}

void LemonLime::refreshDayMenu() {
	ui->menuDays->clear();
	dayActions.clear();

	if (projectFile.isEmpty()) {
		ui->menuDays->setEnabled(false);
		return;
	}

	if (curProject.days.isEmpty()) {
		ui->menuDays->setEnabled(false);
		ui->actionNewDay->setEnabled(true);
		ui->openFolderAction->setEnabled(true);
		ui->actionRenameProject->setEnabled(true);
		return;
	}

	ui->menuDays->setEnabled(true);

	for (int i = 0; i < curProject.days.size(); i++) {
		QAction *action = ui->menuDays->addAction(curProject.days[i].title);
		action->setCheckable(true);
		action->setChecked(i == curDayIndex);
		connect(action, &QAction::triggered, this, [this, i]() { switchDay(i); });
		dayActions.append(action);
	}
}

void LemonLime::switchDay(int index) {
	if (index < 0 || index >= curProject.days.size() || index == curDayIndex)
		return;

	openDay(index);
}

void LemonLime::openDay(int index) {
	if (projectFile.isEmpty() || index < 0 || index >= curProject.days.size())
		return;

	curDayIndex = index;
	loadDay(curProject.dayPath(QFileInfo(projectFile).absolutePath(), index));
}

bool LemonLime::createDay(const QString &title, const QString &fileName) {
	if (projectFile.isEmpty() || fileName.isEmpty())
		return false;

	if (fileName.contains(QLatin1Char('/')) || fileName.contains(QLatin1Char('\\'))) {
		QMessageBox::warning(this, tr("New Contest Day"),
		                     tr("The folder name cannot contain path separators."), QMessageBox::Close);
		return false;
	}

	const QDir root(QFileInfo(projectFile).absolutePath());
	const QString dayDir = root.absoluteFilePath(fileName);

	for (const DayEntry &existing : curProject.days) {
		if (QFileInfo(existing.file).path() == fileName) {
			QMessageBox::warning(this, tr("New Contest Day"),
			                     tr("A contest day with this folder already exists."), QMessageBox::Close);
			return false;
		}
	}

	if (QFileInfo::exists(dayDir)) {
		QMessageBox::warning(this, tr("New Contest Day"),
		                     tr("The folder already exists. Remove it or choose another folder."),
		                     QMessageBox::Close);
		return false;
	}

	if (! QDir().mkpath(dayDir)) {
		QMessageBox::warning(this, tr("Error"), tr("Cannot make contest path"), QMessageBox::Close);
		return false;
	}

	if (curContest)
		closeAction();

	DayEntry entry;
	entry.title = title;
	entry.file = fileName + QStringLiteral("/day.conf");

	if (! QDir::setCurrent(dayDir)) {
		QMessageBox::warning(this, tr("Error"),
		                     tr("Cannot switch to contest folder %1").arg(dayDir), QMessageBox::Close);
		return false;
	}

	curProject.days.append(entry);

	if (! saveProjectFile()) {
		curProject.days.removeLast();
		QDir::setCurrent(root.absolutePath());
		QDir(dayDir).removeRecursively();
		return false;
	}

	curDayIndex = curProject.days.size() - 1;

	{
		QDir().mkdir(Settings::dataPath());
		QDir().mkdir(Settings::sourcePath());
		auto *blank = new Contest(this);
		blank->setSettings(settings);
		blank->setContestTitle(title);
		curContest = blank;
		curFile = root.absoluteFilePath(entry.file);
		saveContest(curFile);
		curContest = nullptr;
		delete blank;
	}

	loadDay(root.absoluteFilePath(entry.file));
	return true;
}

bool LemonLime::chooseDay(bool preferNew) {
	if (projectFile.isEmpty())
		return false;

	while (true) {
		DayDialog dialog(this);
		dialog.setContext(QFileInfo(projectFile).absolutePath(), curProject.days, curDayIndex);

		if (preferNew)
			dialog.preferNewTab();

		preferNew = false;

		if (dialog.exec() != QDialog::Accepted) {
			refreshDayMenu();
			return false;
		}

		if (dialog.isDeleteRequested()) {
			deleteDayAt(dialog.getSelectedIndex());
			continue;
		}

		if (dialog.isNewDay())
			return createDay(dialog.getDayTitle(), dialog.getDayFileName());

		openDay(dialog.getSelectedIndex());
		return true;
	}
}

void LemonLime::deleteDayAt(int index, bool deleteFiles) {
	if (projectFile.isEmpty() || index < 0 || index >= curProject.days.size())
		return;

	const DayEntry entry = curProject.days.at(index);
	const QDir root(QFileInfo(projectFile).absolutePath());
	const QString dayDir = root.absoluteFilePath(QFileInfo(entry.file).path());
	const QString normalizedDayDir =
	    QDir::fromNativeSeparators(QDir::cleanPath(QFileInfo(dayDir).absoluteFilePath()));
	const QString currentDir = QDir::fromNativeSeparators(QDir::cleanPath(QDir::currentPath()));
	const QString dayDirPrefix = normalizedDayDir.endsWith(QLatin1Char('/'))
	                                 ? normalizedDayDir
	                                 : normalizedDayDir + QLatin1Char('/');
#ifdef Q_OS_WIN
	const Qt::CaseSensitivity pathCase = Qt::CaseInsensitive;
#else
	const Qt::CaseSensitivity pathCase = Qt::CaseSensitive;
#endif
	const bool workingInDayDir = currentDir.compare(normalizedDayDir, pathCase) == 0 ||
	                             currentDir.startsWith(dayDirPrefix, pathCase);
	const bool wasCurrent = index == curDayIndex || workingInDayDir;

	if (curContest && wasCurrent)
		closeAction();

	if (wasCurrent && ! QDir::setCurrent(root.absolutePath())) {
		QMessageBox::warning(this, tr("Error"),
		                     tr("Cannot switch to contest folder %1").arg(root.absolutePath()),
		                     QMessageBox::Close);
		openDay(index);
		return;
	}

	if (deleteFiles) {
		QDir dir(dayDir);

		if (dir.exists() && QDir::cleanPath(dayDir) != QDir::cleanPath(root.absolutePath()) &&
		    ! dir.removeRecursively()) {
			QMessageBox::warning(this, tr("Error"),
			                     tr("Cannot remove contest day folder %1").arg(dayDir), QMessageBox::Close);

			if (wasCurrent)
				openDay(index);

			return;
		}
	}

	curProject.days.removeAt(index);
	saveProjectFile();

	if (curProject.days.isEmpty()) {
		curDayIndex = -1;
		curFile.clear();
		refreshDayMenu();
		return;
	}

	if (wasCurrent) {
		curDayIndex = qBound(0, index, curProject.days.size() - 1);
		openDay(curDayIndex);
	} else {
		if (index < curDayIndex)
			curDayIndex -= 1;

		refreshDayMenu();
	}
}

void LemonLime::newDay() {
	if (projectFile.isEmpty()) {
		QMessageBox::warning(this, tr("New Contest Day"), tr("Please create or open a contest first"));
		return;
	}

	chooseDay(true);
}

void LemonLime::newDayAction() { newDay(); }

void LemonLime::removeDay() {
	if (projectFile.isEmpty() || curDayIndex < 0 || curDayIndex >= curProject.days.size())
		return;

	const DayEntry entry = curProject.days[curDayIndex];
	const QMessageBox::StandardButton ret = QMessageBox::question(
	    this, tr("Remove Contest Day"),
	    tr("Remove contest day \"%1\"?\n\nYes: also delete its files.\nNo: remove it from the "
	       "contest only.")
	        .arg(entry.title),
	    QMessageBox::Yes | QMessageBox::No | QMessageBox::Cancel, QMessageBox::No);

	if (ret == QMessageBox::Cancel)
		return;

	deleteDayAt(curDayIndex, ret == QMessageBox::Yes);

	if (curProject.days.isEmpty())
		chooseDay(true);
}

void LemonLime::renameProject() {
	if (projectFile.isEmpty()) {
		changeContestName();
		return;
	}

	bool confirmed = false;
	const QString newName = QInputDialog::getText(this, tr("Rename Contest"),
	                                              tr("Write the name you want."), QLineEdit::Normal,
	                                              curProject.title, &confirmed);

	if (! confirmed || newName.trimmed().isEmpty())
		return;

	curProject.title = newName.trimmed();
	saveProjectFile();

	if (curContest)
		setWindowTitle(
		    tr("LemonLime-ng - %1 / %2").arg(curProject.title, curContest->getContestTitle()));

	refreshDayMenu();
}

void LemonLime::removeDayAction() { removeDay(); }

void LemonLime::renameProjectAction() { renameProject(); }

void LemonLime::aboutLemon() {
	QString text;
	text += "<h2>Project LemonLime-ng</h2>";
	text +=
	    "<h3>" +
	    tr("Version: %1").arg(QString(LEMON_VERSION_STRING) + QString(":") + QString(LEMON_VERSION_BUILD)) +
	    "</h3>";
	text += tr("This is a tiny judging environment for OI contest based on Project LemonPlus.") + "<br>";
	text += tr("Based on Project Lemon version 1.2 Beta by Zhipeng Jia, 2011") + "<br>";
	text += tr("Based on Project LemonPlus by Dust1404, 2019") + "<br>";
	text += tr("Update by iotang and Coelacanthus") + "<br><br>";
	text += tr("Build Info: %1").arg(QString(LEMON_BUILD_INFO_STR)) + "<br>";
	text += tr("Build Extra Info: %1").arg(QString(LEMON_BUILD_EXTRA_INFO_STR)) + "<br>";
	text += tr("Build Date: %1").arg(QString(__DATE__) + QString(", ") + QString(__TIME__)) + "<br>";
	text += tr("This program is under the <a href=\"http://www.gnu.org/licenses/gpl-3.0.html\">GPLv3</a> "
	           "license") +
	        "<br>";
	QMessageBox::about(this, tr("About LemonLime-ng"), text);
}

void LemonLime::actionManual() {
	QFile embeddedManual(QStringLiteral(":/manual/llngmanual.pdf"));

	if (! embeddedManual.exists()) {
		QMessageBox::information(this, tr("Manual"), tr("This build does not include the offline manual."));
		return;
	}

	const QString defaultName = QDir(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation))
	                                .filePath(QStringLiteral("LemonLime-ng-Manual.pdf"));
	QString fileName = QFileDialog::getSaveFileName(this, tr("Manual"), defaultName, tr("PDF files (*.pdf)"));

	if (fileName.isEmpty())
		return;

	if (! fileName.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive))
		fileName += QStringLiteral(".pdf");

	const auto showExportError = [this](const QString &details) {
		QMessageBox::critical(this, tr("Manual"), tr("Could not export the manual: %1").arg(details));
	};

	if (! embeddedManual.open(QIODevice::ReadOnly)) {
		showExportError(embeddedManual.errorString());
		return;
	}

	const QByteArray manualData = embeddedManual.readAll();

	if (embeddedManual.error() != QFileDevice::NoError) {
		showExportError(embeddedManual.errorString());
		return;
	}

	QSaveFile output(fileName);

	if (! output.open(QIODevice::WriteOnly)) {
		showExportError(output.errorString());
		return;
	}

	if (output.write(manualData) != manualData.size()) {
		showExportError(output.errorString());
		return;
	}

	if (! output.commit()) {
		showExportError(output.errorString());
		return;
	}

	if (! QDesktopServices::openUrl(QUrl::fromLocalFile(fileName)))
		QMessageBox::warning(this, tr("Manual"),
		                     tr("The manual was exported to %1, but could not be opened automatically.")
		                         .arg(fileName));
}

void LemonLime::actionMore() {
	QDesktopServices::openUrl(QUrl(QString("https://github.com/Project-LemonLime/Project_LemonLime")));
}
