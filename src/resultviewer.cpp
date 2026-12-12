/*
 * SPDX-FileCopyrightText: 2011-2018 Project Lemon, Zhipeng Jia
 * SPDX-FileCopyrightText: 2018-2019 Project LemonPlus, Dust1404
 * SPDX-FileCopyrightText: 2019-2022 Project LemonLime
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 */

#include "resultviewer.h"
#include "base/LemonLog.hpp"
#include "base/LemonType.hpp"
#include "base/settings.h"
#include "core/contest.h"
#include "core/contestant.h"
#include "core/task.h"
#include "detaildialog.h"
#include "judgingdialog.h"
#include <QApplication>
#include <QAbstractButton>
#include <QCheckBox>
#include <QDir>
#include <QGridLayout>
#include <QHeaderView>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QPainter>
#include <QStyledItemDelegate>
#include <QtGlobal>
#include <algorithm>

#define LEMON_MODULE_NAME "ResultViewer"

namespace {
	// The Windows 11 style paints item backgrounds as rounded boxes and replaces the score
	// colour with the highlight fill when a cell is selected. Lemon keeps the score colours
	// and washes the whole selection with translucent white instead, so this delegate draws
	// the square background itself and lets Qt paint the text on top.
	class SquareScoreDelegate : public QStyledItemDelegate {
	  public:
		using QStyledItemDelegate::QStyledItemDelegate;

		void paint(QPainter *painter, const QStyleOptionViewItem &option,
		           const QModelIndex &index) const override {
			const QBrush background = index.data(Qt::BackgroundRole).value<QBrush>();
			const bool hasBackground = background.style() != Qt::NoBrush;
			const bool selected = option.state & QStyle::State_Selected;

			QStyleOptionViewItem textOption = option;

			if (selected) {
				const QColor base = hasBackground ? background.color()
				                                 : option.palette.color(QPalette::Base);
				painter->fillRect(option.rect, base);
				painter->fillRect(option.rect, selectionWash(option.palette, base));
				textOption.palette.setColor(QPalette::Text,
				                            option.palette.color(QPalette::HighlightedText));
				textOption.state &= ~QStyle::State_Selected;
			} else if (hasBackground) {
				painter->fillRect(option.rect, background);
			}

			if (hasBackground)
				textOption.state &= ~QStyle::State_MouseOver;

			QStyledItemDelegate::paint(painter, textOption, index);
		}

	  protected:
		void initStyleOption(QStyleOptionViewItem *option, const QModelIndex &index) const override {
			QStyledItemDelegate::initStyleOption(option, index);
			// paint() has already filled the square background; letting the base
			// implementation restore the item brush would cover the selection wash.
			option->backgroundBrush = QBrush(Qt::NoBrush);
		}

	  private:
		static QColor selectionWash(const QPalette &palette, const QColor &base) {
			if (base.lightness() < 128) {
				QColor wash(Qt::white);
				wash.setAlpha(15);
				return wash;
			}

			QColor wash = palette.highlight().color();
			wash.setAlpha(72);
			return wash;
		}
	};
} // namespace

static bool shouldApplyDarkFrame() {
	const QPalette &defaultPalette = QApplication::palette();
	return defaultPalette.color(QPalette::WindowText).lightness() >
	       defaultPalette.color(QPalette::Window).lightness();
}

ResultViewer::ResultViewer(QWidget *parent) : QTableWidget(parent) {
	setItemDelegate(new SquareScoreDelegate(this));
	curContest = nullptr;
	deleteContestantAction = new QAction(tr("Delete"), this);
	detailInformationAction = new QAction(tr("Details"), this);
	judgeSelectedAction = new QAction(tr("Judge"), this);
	judgeIgnoreLimitsAction = new QAction(tr("Ignore Restrictions and Rejudge"), this);
	deleteContestantKeyAction = new QAction(this);
	deleteContestantKeyAction->setShortcut(QKeySequence::Delete);
	deleteContestantKeyAction->setShortcutContext(Qt::WidgetShortcut);
	addAction(deleteContestantKeyAction);
	connect(deleteContestantAction, &QAction::triggered, this, &ResultViewer::deleteContestant);
	connect(detailInformationAction, &QAction::triggered, this, &ResultViewer::detailInformation);
	connect(judgeSelectedAction, &QAction::triggered, this, &ResultViewer::judgeSelected);
	connect(judgeIgnoreLimitsAction, &QAction::triggered, this, &ResultViewer::judgeIgnoreLimits);
	connect(deleteContestantKeyAction, &QAction::triggered, this, &ResultViewer::deleteContestant);
	connect(this, &ResultViewer::cellDoubleClicked, this, &ResultViewer::detailInformation);
}

void ResultViewer::changeEvent(QEvent *event) {
	if (event->type() == QEvent::LanguageChange) {
		deleteContestantAction->setText(QApplication::translate("ResultViewer", "Delete", nullptr));
		detailInformationAction->setText(QApplication::translate("ResultViewer", "Details", nullptr));
		judgeSelectedAction->setText(QApplication::translate("ResultViewer", "Judge", nullptr));
		judgeIgnoreLimitsAction->setText(
		    QApplication::translate("ResultViewer", "Ignore Restrictions and Rejudge", nullptr));
	}
}

void ResultViewer::showEvent(QShowEvent *event) {
	QTableWidget::showEvent(event);

	if (needsRefresh)
		refreshViewer();
}

void ResultViewer::contextMenuEvent(QContextMenuEvent *) {
	QList<QTableWidgetSelectionRange> selectionRange = selectedRanges();

	if (selectionRange.empty())
		return;

	auto *contextMenu = new QMenu(this);

	if (selectionRange.size() == 1 && selectionRange[0].rowCount() == 1) {
		contextMenu->addAction(detailInformationAction);
		contextMenu->setDefaultAction(detailInformationAction);
	}

	if (! selectionRange.empty()) {
		contextMenu->addAction(judgeSelectedAction);

		judgeIgnoreLimitsAction->setEnabled(curContest && (curContest->getViolationCheck() ||
		                                                   curContest->getNamingCheck()));
		contextMenu->addAction(judgeIgnoreLimitsAction);
	}

	contextMenu->addAction(deleteContestantAction);
	contextMenu->exec(QCursor::pos());
	delete contextMenu;
}

void ResultViewer::setContest(Contest *contest) {
	if (curContest) {
		disconnect(curContest, &Contest::taskAddedForViewer, this, &ResultViewer::refreshViewer);
		disconnect(curContest, &Contest::taskDeletedForViewer, this, &ResultViewer::refreshViewer);
		disconnect(curContest, &Contest::problemTitleChanged, this, &ResultViewer::refreshViewer);
		disconnect(curContest, &Contest::taskJudgingFinished, this, &ResultViewer::refreshViewer);
		disconnect(curContest, &Contest::contestantSkipped, this, &ResultViewer::refreshViewer);
	}

	curContest = contest;

	if (! curContest)
		return;

	connect(curContest, &Contest::taskAddedForViewer, this, &ResultViewer::refreshViewer);
	connect(curContest, &Contest::taskDeletedForViewer, this, &ResultViewer::refreshViewer);
	connect(curContest, &Contest::problemTitleChanged, this, &ResultViewer::refreshViewer);
	connect(curContest, &Contest::taskJudgingFinished, this, &ResultViewer::refreshViewer);
	connect(curContest, &Contest::contestantSkipped, this, &ResultViewer::refreshViewer);
}

int ResultViewer::taskColumnBase() const {
	return (curContest && curContest->getRegionEnabled()) ? 4 : 3;
}

void ResultViewer::refreshViewer() {
	if (! isVisible() && parentWidget()) {
		needsRefresh = true;
		return;
	}

	needsRefresh = false;
	clear();
	setRowCount(0);
	setColumnCount(0);

	if (! curContest)
		return;

	const bool withRegion = curContest->getRegionEnabled();
	QStringList headerList;
	headerList << tr("Rank") << tr("Name");

	if (withRegion)
		headerList << tr("Region");

	headerList << tr("Total Score");
	QList<Task *> taskList = curContest->getTaskList();
	Settings setting;
	curContest->copySettings(setting);
	ColorTheme colors = setting.getCurrentColorTheme();

	if (shouldApplyDarkFrame()) {
		colors.invertLightness();
		LOG("Auto dark mode has been set");
	}

	for (auto &i : taskList) {
		headerList << i->getProblemTitle();
	}

	headerList << tr("Total Used Time (s)") << tr("Judging Time");
	setColumnCount(taskList.size() + 5 + (withRegion ? 1 : 0));
	setHorizontalHeaderLabels(headerList);
	horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
	QList<Contestant *> contestantList = curContest->getContestantList();
	QList<std::pair<int, QString>> sortList;
	QList<int> fullScore;
	int sfullScore = curContest->getTotalScore();

	for (auto &i : taskList) {
		fullScore.append(i->getTotalScore());
	}

	setRowCount(contestantList.size());

	const int regionShift = withRegion ? 1 : 0;
	const int base = taskColumnBase();
	const int scoreColumn = 2 + regionShift;
	const int timeColumn = taskList.size() + 3 + regionShift;
	const int judgingTimeColumn = taskList.size() + 4 + regionShift;

	for (int i = 0; i < contestantList.size(); i++) {
		setItem(i, 0, new QTableWidgetItem());
		setItem(i, 1, new QTableWidgetItem(contestantList[i]->getContestantName()));

		if (withRegion)
			setItem(i, 2, new QTableWidgetItem(contestantList[i]->getRegion()));

		setItem(i, scoreColumn, new QTableWidgetItem());

		for (int j = 0; j < taskList.size(); j++) {
			setItem(i, j + base, new QTableWidgetItem());
			int score = contestantList[i]->getTaskScore(j);

			if (score != -1) {
				item(i, j + base)->setData(Qt::DisplayRole, score);
				QColor bg = QColor::fromHsl(0, 0, 255);

				if (contestantList[i]->getDisqualifyState() == Contestant::ViolationDisqualified) {
					bg = QColor(200, 60, 60);
				} else if (contestantList[i]->getDisqualifyState() == Contestant::NamingDisqualified) {
					bg = QColor(160, 90, 200);
				} else if (taskList[j]->getTaskType() != Task::AnswersOnly &&
				           contestantList[i]->getCompileState(j) != CompileSuccessfully) {
					if (contestantList[i]->getCompileState(j) == NoValidSourceFile)
						bg = colors.getColorNf();
					else
						bg = colors.getColorCe();
				} else
					bg = colors.getColorPer(score, fullScore[j]);

				item(i, j + base)->setBackground(bg);
			} else {
				item(i, j + base)->setText(tr("Invalid"));
			}
		}

		setItem(i, timeColumn, new QTableWidgetItem());
		setItem(i, judgingTimeColumn, new QTableWidgetItem());
		int totalScore = contestantList[i]->getTotalScore();
		int totalUsedTime = contestantList[i]->getTotalUsedTime();
		QDateTime judgingTime = contestantList[i]->getJudingTime();

		if (totalScore != -1) {
			item(i, scoreColumn)->setData(Qt::DisplayRole, totalScore);

			if (contestantList[i]->getDisqualifyState() == Contestant::ViolationDisqualified) {
				item(i, scoreColumn)->setBackground(QColor(200, 60, 60));
			} else if (contestantList[i]->getDisqualifyState() == Contestant::NamingDisqualified) {
				item(i, scoreColumn)->setBackground(QColor(160, 90, 200));
			} else
				item(i, scoreColumn)->setBackground(colors.getColorGrand(totalScore, sfullScore));

			QFont font;
			font.setBold(true);
			item(i, scoreColumn)->setFont(font);

			item(i, timeColumn)->setData(Qt::DisplayRole, double(totalUsedTime) / 1000);

			if (judgingTime.isValid())
				item(i, judgingTimeColumn)
				    ->setData(Qt::DisplayRole, judgingTime.toString("yyyy-MM-dd hh:mm:ss"));
			else
				item(i, judgingTimeColumn)->setText(tr("Invalid"));

			sortList.append(std::make_pair(-totalScore, contestantList[i]->getContestantName()));
		} else {
			item(i, scoreColumn)->setText(tr("Invalid"));
			item(i, timeColumn)->setText(tr("Invalid"));
			item(i, judgingTimeColumn)->setText(tr("Invalid"));
		}
	}

	std::sort(sortList.begin(), sortList.end());
	QMap<QString, int> rankList;

	for (int i = 0; i < sortList.size(); i++) {
		if (i > 0 && sortList[i].first == sortList[i - 1].first) {
			rankList.insert(sortList[i].second, rankList[sortList[i - 1].second]);
		} else {
			rankList.insert(sortList[i].second, i);
		}
	}

	for (int i = 0; i < rowCount(); i++) {
		if (rankList.contains(contestantList[i]->getContestantName())) {
			item(i, 0)->setData(Qt::DisplayRole, rankList[contestantList[i]->getContestantName()] + 1);
		} else {
			item(i, 0)->setText(tr("Invalid"));
		}
	}

	for (int i = 0; i < rowCount(); i++) {
		for (int j = 0; j < columnCount(); j++) {
			item(i, j)->setTextAlignment(Qt::AlignHCenter | Qt::AlignVCenter);
		}
	}

	sortByColumn(0, Qt::AscendingOrder);
}

void ResultViewer::judgeSelected() {
	QList<std::pair<QString, QVector<int>>> judgeList = selectedJudgeList();

	if (judgeList.isEmpty())
		return;

	auto *dialog = new JudgingDialog(this);
	dialog->setModal(true);
	dialog->setContest(curContest);
	dialog->show();
	dialog->judge(judgeList);
	delete dialog;
	refreshViewer();
}

void ResultViewer::judgeIgnoreLimits() {
	if (! curContest)
		return;

	QList<std::pair<QString, QVector<int>>> judgeList = selectedJudgeList();

	if (judgeList.isEmpty())
		return;

	const int taskCount = curContest->getTaskList().size();
	QVector<int> allTasks;

	for (int j = 0; j < taskCount; j++)
		allTasks.push_back(j);

	QList<std::pair<QString, QVector<int>>> wholeList;

	for (const auto &i : judgeList)
		wholeList.append(std::make_pair(i.first, allTasks));

	judgeList = wholeList;

	QMessageBox messageBox(QMessageBox::Warning, tr("Ignore Restrictions and Rejudge"),
	                       tr("Please make sure the contestants' code will not harm your judging machine "
	                          "before continuing to rejudge. Ignore the restrictions and rejudge?"),
	                       QMessageBox::NoButton, this);
	QPushButton *okButton = messageBox.addButton(tr("OK"), QMessageBox::AcceptRole);
	QPushButton *cancelButton = messageBox.addButton(tr("Cancel"), QMessageBox::RejectRole);
	messageBox.setDefaultButton(cancelButton);
	messageBox.exec();

	if (messageBox.clickedButton() != static_cast<QAbstractButton *>(okButton))
		return;

	auto *dialog = new JudgingDialog(this);
	dialog->setModal(true);
	dialog->setContest(curContest);
	dialog->show();
	dialog->judge(judgeList, true);
	delete dialog;
	refreshViewer();
}

auto ResultViewer::selectedJudgeList() -> QList<std::pair<QString, QVector<int>>> {
	QList<QTableWidgetSelectionRange> selectionRange = selectedRanges();
	QMap<QString, QSet<int>> mapping;
	QList<Task *> taskList = curContest->getTaskList();
	int taskSize = taskList.size();
	const int base = taskColumnBase();

	for (auto &i : selectionRange) {
		for (int j = i.topRow(); j <= i.bottomRow(); j++) {
			for (int k = i.leftColumn(); k <= i.rightColumn(); k++) {
				if (base <= k && k < base + taskSize)
					mapping[item(j, 1)->text()].insert(k - base);
				else {
					for (int a = 0; a < taskSize; a++)
						mapping[item(j, 1)->text()].insert(a);
				}
			}
		}
	}

	QList<std::pair<QString, QVector<int>>> judgeList;

	for (QMap<QString, QSet<int>>::const_iterator i = mapping.constBegin(); i != mapping.constEnd(); ++i) {
		judgeList.append(std::make_pair(i.key(), QVector<int>(i.value().constBegin(), i.value().constEnd())));
	}

	return judgeList;
}

void ResultViewer::judgeAll() {
	auto *dialog = new JudgingDialog(this);
	dialog->setModal(true);
	dialog->setContest(curContest);
	dialog->show();
	dialog->judgeAll();
	delete dialog;
	refreshViewer();
}

void ResultViewer::judgeUnjudged() {
	QMap<QString, QVector<int>> mapping;
	QList<Contestant *> contestantList = curContest->getContestantList();
	QList<Task *> taskList = curContest->getTaskList();
	int contestantSize = contestantList.size();
	int taskSize = taskList.size();

	const int base = taskColumnBase();

	for (int i = 0; i < contestantSize; i++) {
		for (int j = 0; j < taskSize; j++) {
			if (item(i, j + base)->text() == tr("Invalid")) {
				mapping[item(i, 1)->text()].push_back(j);
			}
		}
	}

	QList<std::pair<QString, QVector<int>>> judgeList;

	for (QMap<QString, QVector<int>>::const_iterator i = mapping.constBegin(); i != mapping.constEnd(); ++i) {
		judgeList.push_back({i.key(), i.value()});
	}

	auto *dialog = new JudgingDialog(this);
	dialog->setModal(true);
	dialog->setContest(curContest);
	dialog->show();
	dialog->judge(judgeList);
	delete dialog;
	refreshViewer();
}

void ResultViewer::judgeGrey() {
	QMap<QString, QVector<int>> mapping;
	QList<Contestant *> contestantList = curContest->getContestantList();
	QList<Task *> taskList = curContest->getTaskList();
	int contestantSize = contestantList.size();
	int taskSize = taskList.size();

	for (int i = 0; i < contestantSize; i++) {
		for (int j = 0; j < taskSize; j++) {
			if (contestantList[i]->getCompileState(j) == NoValidSourceFile) {
				mapping[contestantList[i]->getContestantName()].push_back(j);
			}
		}
	}

	QList<std::pair<QString, QVector<int>>> judgeList;

	for (QMap<QString, QVector<int>>::const_iterator i = mapping.constBegin(); i != mapping.constEnd(); ++i) {
		judgeList.append(std::make_pair(i.key(), i.value()));
	}

	auto *dialog = new JudgingDialog(this);
	dialog->setModal(true);
	dialog->setContest(curContest);
	dialog->show();
	dialog->judge(judgeList);
	delete dialog;
	refreshViewer();
}

void ResultViewer::judgeMagenta() {
	QMap<QString, QVector<int>> mapping;
	QList<Contestant *> contestantList = curContest->getContestantList();
	QList<Task *> taskList = curContest->getTaskList();
	int contestantSize = contestantList.size();
	int taskSize = taskList.size();

	for (int i = 0; i < contestantSize; i++) {
		for (int j = 0; j < taskSize; j++) {
			if (taskList[j]->getTaskType() != Task::AnswersOnly &&
			    contestantList[i]->getCompileState(j) != CompileSuccessfully &&
			    contestantList[i]->getCompileState(j) != NoValidSourceFile &&
			    contestantList[i]->getCompileState(j) != NoValidGraderFile) {
				mapping[contestantList[i]->getContestantName()].push_back(j);
			}
		}
	}

	QList<std::pair<QString, QVector<int>>> judgeList;

	for (QMap<QString, QVector<int>>::const_iterator i = mapping.constBegin(); i != mapping.constEnd(); ++i) {
		judgeList.append(std::make_pair(i.key(), i.value()));
	}

	auto *dialog = new JudgingDialog(this);
	dialog->setModal(true);
	dialog->setContest(curContest);
	dialog->show();
	dialog->judge(judgeList);
	delete dialog;
	refreshViewer();
}

void ResultViewer::clearPath(const QString &curDir) {
	QDir dir(curDir);
	QStringList fileList = dir.entryList(QDir::Files);

	for (int i = 0; i < fileList.size(); i++) {
		dir.remove(fileList[i]);
	}

	QStringList dirList = dir.entryList(QDir::AllDirs | QDir::NoDotAndDotDot);

	for (int i = 0; i < dirList.size(); i++) {
		clearPath(curDir + dirList[i] + QDir::separator());
		dir.rmdir(dirList[i]);
	}
}

void ResultViewer::deleteContestant() {
	auto *messageBox = new QMessageBox(QMessageBox::Warning, tr("LemonLime"),
	                                   QString("<span style=\"font-size:large\">") +
	                                       tr("Are you sure to delete selected contestant(s)?") + "</span>",
	                                   QMessageBox::Ok | QMessageBox::Cancel, this);
	auto *checkBox = new QCheckBox(tr("Delete data in the disk as well"));
	messageBox->setCheckBox(checkBox);

	if (messageBox->exec() != QMessageBox::Ok)
		return;

	QList<QTableWidgetSelectionRange> selectionRange = selectedRanges();

	for (auto &i : selectionRange) {
		for (int j = i.topRow(); j <= i.bottomRow(); j++) {
			curContest->deleteContestant(item(j, 1)->text());

			if (checkBox->isChecked()) {
				if (Contestant *contestant = curContest->getContestant(item(j, 1)->text())) {
					const QString folder = contestant->getSourceFolder();
					clearPath(folder + QDir::separator());
					QDir parent(QFileInfo(folder).absolutePath());
					parent.rmdir(QFileInfo(folder).fileName());
				}
			}
		}
	}

	delete checkBox;
	delete messageBox;
	refreshViewer();
	emit contestantDeleted();
}

void ResultViewer::detailInformation() {
	QList<QTableWidgetSelectionRange> selectionRange = selectedRanges();
	int index = selectionRange[0].topRow();
	auto *dialog = new DetailDialog(this);
	dialog->setModal(true);
	dialog->refreshViewer(curContest, curContest->getContestant(item(index, 1)->text()));
	connect(dialog, &DetailDialog::rejudgeSignal, this, &ResultViewer::refreshViewer);
	dialog->showDialog();
	delete dialog;
}
