/*
 * SPDX-FileCopyrightText: 2011-2018 Project Lemon, Zhipeng Jia
 * SPDX-FileCopyrightText: 2018-2019 Project LemonPlus, Dust1404
 * SPDX-FileCopyrightText: 2019-2022 Project LemonLime
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 */

#include "judgingdialog.h"
#include "ui_judgingdialog.h"
#include "base/LemonLog.hpp"
#include "base/LemonType.hpp"
#include "core/contest.h"
#include "core/contestant.h"
#include "core/subtaskdependencelib.h"
#include "core/task.h"
#include <QCoreApplication>
#include <QEventLoop>
#include <QMessageBox>
#include <QPalette>
#include <QProcess>
#include <QScrollBar>
#include <QTextBrowser>
#include <QTextDocument>
#include <QTextDocumentFragment>
#include <QTimer>

namespace {
	// Log lines are buffered and written in batches: judging can produce thousands of
	// lines per second when many contestants are judged in parallel, and inserting them
	// one by one keeps the GUI thread busy for a very long time.
	const int LOG_FLUSH_INTERVAL_MS = 40;
	const int MAX_PENDING_LOG_CHUNKS = 512;
	// Bound the document size so that the cost of re-laying out the log stays constant.
	const int MAX_LOG_BLOCKS = 20000;

	QTextCharFormat plainLogFormat(const QTextBrowser *viewer) {
		QTextCharFormat format;
		format.setFont(viewer->document()->defaultFont());
		format.setForeground(QBrush(viewer->palette().color(QPalette::Text)));
		return format;
	}
}

JudgingDialog::JudgingDialog(QWidget *parent) : QDialog(parent), ui(new Ui::JudgingDialog) {
	ui->setupUi(this);
	ui->progressBar->setValue(0);
	cursor = new QTextCursor(ui->logViewer->document());
	logFlushTimer = new QTimer(this);
	logFlushTimer->setSingleShot(true);
	logFlushTimer->setInterval(LOG_FLUSH_INTERVAL_MS);
	connect(logFlushTimer, &QTimer::timeout, this, &JudgingDialog::flushLog);
	connect(ui->cancelButton, &QPushButton::clicked, this, &JudgingDialog::stopJudgingSlot);
}

JudgingDialog::~JudgingDialog() {
	delete ui;
	delete cursor;
}

void JudgingDialog::prepareForJudging() {
	// Preparing a contest (checking contestant rules, creating scratch directories, ...)
	// runs on the GUI thread and can take a long time for large contests. Show and paint
	// the window first, otherwise it stays blank until the preparation phase is over.
	show();
	QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
	repaint();
}

void JudgingDialog::prepareAppLogging() {
	const QString error = Lemon::base::enableAppFileLogging();

	if (! error.isEmpty())
		QMessageBox::warning(this, tr("Warning"), tr("Unable to enable AppData logging: %1").arg(error));
}

void JudgingDialog::clearAppLogsAfterJudging() {
	if (! curContest->shouldAutoDeleteAppLogsAfterJudging())
		return;

	const QStringList failures = Lemon::base::clearAppLogFiles();

	if (! failures.isEmpty())
		QMessageBox::warning(this, tr("Warning"),
		                     tr("Failed to delete AppData log files: %1")
		                         .arg(failures.join(QStringLiteral("; "))));
}

void JudgingDialog::appendBlock(const QTextBlockFormat &blockFormat) {
	LogChunk chunk;
	chunk.startsBlock = true;
	chunk.blockFormat = blockFormat;
	pendingLog.append(chunk);

	if (pendingLog.size() >= MAX_PENDING_LOG_CHUNKS)
		flushLog();
	else if (! logFlushTimer->isActive())
		logFlushTimer->start();
}

void JudgingDialog::appendText(const QString &text, const QTextCharFormat &textFormat) {
	LogChunk chunk;
	chunk.text = text;
	chunk.textFormat = textFormat;
	pendingLog.append(chunk);

	if (pendingLog.size() >= MAX_PENDING_LOG_CHUNKS)
		flushLog();
	else if (! logFlushTimer->isActive())
		logFlushTimer->start();
}

void JudgingDialog::flushLog() {
	if (pendingLog.isEmpty())
		return;

	logFlushTimer->stop();

	QScrollBar *bar = ui->logViewer->verticalScrollBar();
	const bool scrollToBottom = bar->value() == bar->maximum();

	// Building the batch in a detached document and moving it over in one piece is about
	// six times faster than appending to the document of a displayed QTextEdit block by
	// block, which is what makes the window freeze for big contests.
	QTextDocument staging;
	QTextCursor stagingCursor(&staging);
	bool stagingEmpty = true;
	QTextBlockFormat firstBlockFormat;
	bool hasFirstBlockFormat = false;

	for (const LogChunk &chunk : pendingLog) {
		if (chunk.startsBlock) {
			// Do not open a new block for the very first line, it would show up as a
			// blank line at every batch boundary.
			if (stagingEmpty) {
				stagingCursor.setBlockFormat(chunk.blockFormat);
				firstBlockFormat = chunk.blockFormat;
				hasFirstBlockFormat = true;
				stagingEmpty = false;
			} else {
				stagingCursor.insertBlock(chunk.blockFormat);
			}
		}

		if (! chunk.text.isEmpty())
			stagingCursor.insertText(chunk.text, chunk.textFormat);
	}

	pendingLog.clear();

	QTextDocument *document = ui->logViewer->document();
	cursor->movePosition(QTextCursor::End);

	// The fragment is merged into the block at the cursor, so open a fresh block first
	// unless the log is still empty.
	if (! document->isEmpty())
		cursor->insertBlock();

	if (hasFirstBlockFormat)
		cursor->setBlockFormat(firstBlockFormat);

	cursor->insertFragment(QTextDocumentFragment(&staging));

	if (document->blockCount() > MAX_LOG_BLOCKS) {
		// Drop the oldest half in one go; letting the document grow without bound makes
		// every further insertion slower.
		QTextCursor trim(document);
		trim.movePosition(QTextCursor::NextBlock, QTextCursor::KeepAnchor,
		                  document->blockCount() - MAX_LOG_BLOCKS / 2);
		trim.removeSelectedText();
	}

	if (scrollToBottom)
		bar->setValue(bar->maximum());
}

void JudgingDialog::sendNotify(QString head, QString body) {
#ifdef Q_OS_LINUX
	QString text = "notify-send";
	QStringList args;
	args.append(head);
	args.append(body);
	QProcess::execute(text, args);
#endif
}

void JudgingDialog::setContest(Contest *contest) {
	curContest = contest;
	connect(curContest, &Contest::dialogAlert, this, &JudgingDialog::dialogAlert);
	connect(curContest, &Contest::singleCaseFinished, this, &JudgingDialog::singleCaseFinished);
	connect(curContest, &Contest::singleSubtaskDependenceFinished, this,
	        &JudgingDialog::singleSubtaskDependenceFinished);
	connect(curContest, &Contest::taskJudgingStarted, this, &JudgingDialog::taskJudgingStarted);
	connect(curContest, &Contest::taskJudgedDisplay, this, &JudgingDialog::taskJudgedDisplay);
	connect(curContest, &Contest::contestantJudgingStart, this, &JudgingDialog::contestantJudgingStart);
	connect(curContest, &Contest::contestantJudgingFinished, this, &JudgingDialog::contestantJudgingFinished);
	connect(curContest, &Contest::contestantJudgedDisplay, this, &JudgingDialog::contestantJudgedDisplay);
	connect(curContest, &Contest::contestantSkipped, this, &JudgingDialog::contestantSkipped);
	connect(curContest, &Contest::compileError, this, &JudgingDialog::compileError);
	connect(this, &JudgingDialog::stopJudgingSignal, curContest, &Contest::stopJudgingSlot);
}

void JudgingDialog::judge(const QList<std::pair<QString, QVector<int>>> &lists, bool ignoreRules) {
	prepareAppLogging();
	stopJudging = false;
	int allTime = 0;
	int listsSize = lists.size();

	for (int i = 0; i < listsSize; i++) {
		for (int j : lists[i].second) {
			allTime += curContest->getTask(j)->getTotalTimeLimit();
		}
	}

	ui->progressBar->setMaximum(allTime);

	prepareForJudging();
	curContest->judge(lists, ignoreRules);
	flushLog();

	sendNotify(tr("Finished"), tr("Judge Finished - LemonLime"));
	clearAppLogsAfterJudging();
}

void JudgingDialog::judgeAll() {
	prepareAppLogging();
	stopJudging = false;
	ui->progressBar->setMaximum(curContest->getTotalTimeLimit() * curContest->getContestantList().size());

	prepareForJudging();
	curContest->judgeAll();
	flushLog();

	sendNotify(tr("Judge All: Finished"), tr("Judge Finished - LemonLime"));
	clearAppLogsAfterJudging();
	accept();
}

void JudgingDialog::singleCaseFinished(QString contestantName, int progress, int x, int y, int result,
                                       int scoreGot, int timeUsed, qint64 memoryUsed) {
	QTextBlockFormat blockFormat;
	blockFormat.setLeftMargin(30);
	appendBlock(blockFormat);
	QTextCharFormat preCharFormat;
	QTextCharFormat charFormat;
	QTextCharFormat addcharFormat;
	QTextCharFormat scorecharFormat;
	preCharFormat.setFontPointSize(9);
	charFormat.setFontPointSize(9);
	addcharFormat.setFontPointSize(7);
	addcharFormat.setForeground(QBrush(Qt::darkGray));
	scorecharFormat.setFontPointSize(8);
	QString text;
	QString addtext = "";
	QString scoretext = "";

	switch (ResultState(result)) {
		case CorrectAnswer:
			text = tr("Correct answer");

			if (timeUsed >= 0)
				addtext += tr(" %1 ms").arg(timeUsed);

			if (memoryUsed >= 0)
				addtext += tr(" %1 MiB").arg(1.00 * memoryUsed / 1024.00 / 1024.00);

			if (scoreGot > 0)
				scoretext = tr("  %1 %2").arg(scoreGot).arg(scoreGot == 1 ? tr("Pt") : tr("Pts"));

			charFormat.setForeground(QBrush(Qt::darkGreen));
			scorecharFormat.setForeground(QBrush(Qt::darkCyan));
			scorecharFormat.setFontWeight(QFont::Bold);
			break;

		case PartlyCorrect:
			text = tr("Partly correct");

			if (timeUsed >= 0)
				addtext += tr(" %1 ms").arg(timeUsed);

			if (memoryUsed >= 0)
				addtext += tr(" %1 MiB").arg(1.00 * memoryUsed / 1024.00 / 1024.00);

			if (scoreGot > 0) {
				scoretext = tr("  %1 %2").arg(scoreGot).arg(scoreGot == 1 ? tr("Pt") : tr("Pts"));
				scorecharFormat.setForeground(QBrush(Qt::darkCyan));
				scorecharFormat.setFontWeight(QFont::Bold);
			} else {
				scoretext = tr("  %1 %2").arg(qAbs(scoreGot)).arg(qAbs(scoreGot) == 1 ? tr("Pt") : tr("Pts"));
				scorecharFormat.setForeground(QBrush(Qt::darkYellow));
			}

			charFormat.setForeground(QBrush(Qt::darkCyan));
			break;

		case WrongAnswer:
			text = tr("Wrong answer");
			charFormat.setForeground(QBrush(Qt::red));
			break;

		case PresentationError:
			text = tr("Presentation Error");
			charFormat.setForeground(QBrush(QColor::fromRgb(255, 128, 0)));
			break;

		case TimeLimitExceeded:
			text = tr("Time limit exceeded");
			charFormat.setForeground(QBrush(Qt::darkYellow));
			break;

		case MemoryLimitExceeded:
			text = tr("Memory limit exceeded");
			charFormat.setForeground(QBrush(Qt::darkBlue));
			break;

		case OutputLimitExceeded:
			text = tr("Output Limit Exceeded");
			charFormat.setForeground(QBrush(QColor::fromRgb(128, 0, 255)));
			break;

		case RunTimeError:
			text = tr("Run time error");
			charFormat.setForeground(QBrush(Qt::darkMagenta));
			break;

		case Skipped:
			text = tr("Skipped");
			charFormat.setForeground(QBrush(Qt::lightGray));
			preCharFormat.setFontPointSize(4);
			charFormat.setFontPointSize(4);
			addcharFormat.setFontPointSize(2);
			scorecharFormat.setFontPointSize(3);
			break;

		case CannotStartProgram:
			text = tr("Cannot start program");
			charFormat.setForeground(QBrush(Qt::darkRed));
			charFormat.setBackground(QBrush(Qt::lightGray));
			break;

		case FileError:
			text = tr("File error");
			charFormat.setForeground(QBrush(Qt::darkYellow));
			charFormat.setBackground(QBrush(Qt::lightGray));
			break;

		case InteractorError:
			text = tr("Interactor error");
			charFormat.setForeground(QBrush(Qt::white));
			charFormat.setBackground(QBrush(Qt::darkBlue));
			break;

		case InvalidSpecialJudge:
			text = tr("Invalid special judge");
			charFormat.setForeground(QBrush(Qt::white));
			charFormat.setBackground(QBrush(Qt::darkRed));
			break;

		case SpecialJudgeTimeLimitExceeded:
			text = tr("Special judge time limit exceeded");
			charFormat.setForeground(QBrush(Qt::white));
			charFormat.setBackground(QBrush(Qt::darkYellow));
			break;

		case SpecialJudgeRunTimeError:
			text = tr("Special judge run time error");
			charFormat.setForeground(QBrush(Qt::white));
			charFormat.setBackground(QBrush(Qt::darkMagenta));
			break;
	}

	appendText(tr("Contestant %3 Test case %1.%2: ").arg(x + 1).arg(y + 1).arg(contestantName),
	           preCharFormat);
	appendText(text, charFormat);

	if (addtext.length() > 0)
		appendText(addtext, addcharFormat);

	if (scoretext.length() > 0)
		appendText(scoretext, scorecharFormat);

	ui->progressBar->setValue(ui->progressBar->value() + progress);
}

void JudgingDialog::dialogAlert(const QString &msg) {
	QTextBlockFormat blockFormat;
	blockFormat.setLeftMargin(30);
	appendBlock(blockFormat);
	QTextCharFormat format;
	format.setFontPointSize(9);
	format.setForeground(QBrush(Qt::gray));
	appendText(msg, format);
}

void JudgingDialog::singleSubtaskDependenceFinished(int x, int y, int status) {
	QTextBlockFormat blockFormat;
	blockFormat.setLeftMargin(30);
	appendBlock(blockFormat);
	QTextCharFormat charFormat;
	QTextCharFormat ratioFormat;
	charFormat.setFontPointSize(9);
	ratioFormat.setFontPointSize(9);
	QString text = statusRankingText(status);

	if (status >= maxDependValue) {
		charFormat.setForeground(QBrush(Qt::lightGray));
		ratioFormat.setForeground(QBrush(Qt::green));
	} else if (status < 0) {
		charFormat.setForeground(QBrush(Qt::red));
		ratioFormat.setForeground(QBrush(Qt::red));
		ratioFormat.setFontWeight(QFont::Bold);
	} else {
		charFormat.setForeground(QBrush(Qt::darkYellow));
		ratioFormat.setForeground(QBrush(Qt::darkYellow));
		ratioFormat.setFontWeight(QFont::Bold);
	}

	appendText(tr("Subtask Dependence %1: #%2: ").arg(x + 1).arg(y), charFormat);
	appendText(text, ratioFormat);
}

void JudgingDialog::taskJudgingStarted(const QString &taskName) {
	QTextBlockFormat blockFormat;
	blockFormat.setLeftMargin(15);
	appendBlock(blockFormat);
	QTextCharFormat charFormat;
	charFormat.setFontPointSize(10);
	appendText(tr("Start judging task %1").arg(taskName), charFormat);
}

void JudgingDialog::taskJudgedDisplay(const QString &taskName, const QList<QList<int>> &scoreList,
                                      const int mxScore) {
	QTextBlockFormat blockFormat;
	blockFormat.setLeftMargin(15);
	appendBlock(blockFormat);
	QTextCharFormat charFormat;
	QTextCharFormat scoreFormat;
	charFormat.setFontPointSize(10);
	scoreFormat.setFontPointSize(10);
	scoreFormat.setFontWeight(QFont::Bold);
	scoreFormat.setForeground(QBrush(Qt::darkCyan));
	int allScore = 0;

	for (const auto &i : scoreList) {
		int miScore = 2147483647;

		for (auto j : i) {
			if (j >= 0)
				miScore = qMin(miScore, j);

			if (miScore <= 0)
				break;
		}

		allScore += miScore;
	}

	appendText(tr("Score of Task %1 : ").arg(taskName), charFormat);
	appendText(tr("%1 / %2\n").arg(allScore).arg(mxScore), scoreFormat);
}

void JudgingDialog::contestantJudgingStart(const QString &contestantName) {
	if (contestantName == lastContestant)
		return;

	lastContestant = contestantName;
	QTextBlockFormat blockFormat;
	blockFormat.setLeftMargin(15);
	appendBlock(blockFormat);
	appendText(tr("Start judging contestant %1").arg(contestantName), plainLogFormat(ui->logViewer));
}

void JudgingDialog::contestantJudgingFinished() {
	QTextBlockFormat blockFormat;
	appendBlock(blockFormat);
	appendBlock(blockFormat);
}

void JudgingDialog::contestantJudgedDisplay(const QString &contestantName, const int score,
                                            const int mxScore) {
	QTextBlockFormat blockFormat;
	blockFormat.setLeftMargin(15);
	appendBlock(blockFormat);
	QTextCharFormat charFormat;
	QTextCharFormat scoreFormat;
	charFormat.setFontPointSize(12);
	scoreFormat.setFontPointSize(12);
	scoreFormat.setFontWeight(QFont::Bold);
	scoreFormat.setForeground(QBrush(Qt::darkCyan));
	appendText(tr("Total score of %1 : ").arg(contestantName), charFormat);
	appendText(tr("%1 / %2\n").arg(score).arg(mxScore), scoreFormat);
}

void JudgingDialog::contestantSkipped(const QString &contestantName, const QString &, const QString &,
                                      int progress) {
	QTextBlockFormat blockFormat;
	blockFormat.setLeftMargin(15);
	appendBlock(blockFormat);
	appendText(QStringLiteral("%1 ").arg(contestantName), plainLogFormat(ui->logViewer));
	appendText(Contestant::disqualifiedText(), plainLogFormat(ui->logViewer));
	ui->progressBar->setValue(ui->progressBar->value() + progress);
}

void JudgingDialog::compileError(int progress, int compileState) {
	QTextBlockFormat blockFormat;
	blockFormat.setLeftMargin(30);
	appendBlock(blockFormat);
	QTextCharFormat charFormat;
	charFormat.setFontPointSize(9);
	QString text;

	switch (CompileState(compileState)) {
		case NoValidSourceFile:
			text = tr("Cannot find valid source file");
			charFormat.setForeground(QBrush(Qt::white));
			charFormat.setBackground(QBrush(Qt::black));
			break;

		case NoValidGraderFile:
			text = tr("Main grader (grader.*) cannot be found");
			charFormat.setForeground(QBrush(Qt::white));
			charFormat.setBackground(QBrush(Qt::red));
			break;

		case CompileError:
			text = tr("Compile error");
			charFormat.setForeground(QBrush(Qt::red));
			charFormat.setBackground(QBrush(Qt::black));
			break;

		case CompileTimeLimitExceeded:
			text = tr("Compile time limit exceeded");
			charFormat.setForeground(QBrush(Qt::yellow));
			charFormat.setBackground(QBrush(Qt::black));
			break;

		case InvalidCompiler:
			text = tr("Invalid compiler");
			charFormat.setForeground(QBrush(Qt::magenta));
			charFormat.setBackground(QBrush(Qt::black));
			break;

		case CompileSuccessfully:
			text = tr("Compile Successfully");
			charFormat.setForeground(QBrush(Qt::lightGray));
			break;
	}

	appendText(text, charFormat);
	ui->progressBar->setValue(ui->progressBar->value() + progress);
}

void JudgingDialog::stopJudgingSlot() {
	stopJudging = true;
	emit stopJudgingSignal();
}

void JudgingDialog::reject() { stopJudgingSlot(); }
