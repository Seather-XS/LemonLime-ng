/*
 * SPDX-FileCopyrightText: 2011-2018 Project Lemon, Zhipeng Jia
 *                         2018-2019 Project LemonPlus, Dust1404
 *                         2019-2022 Project LemonLime
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 */

#pragma once

#include "base/LemonType.hpp"
#include "base/violation.h"

#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QStringList>

#define MagicNumber 0x20111127

class Task;
class Settings;
class Contestant;
class JudgingController;

struct ContestRepairReport {
	QStringList changes;
	QStringList unresolved;
};

class Contest : public QObject {
	Q_OBJECT
  public:
	explicit Contest(QObject *parent = nullptr);
	void setSettings(Settings *);
	void copySettings(Settings &);
	void setContestTitle(const QString &);
	const QString &getContestTitle() const;

	bool getRegionEnabled() const;
	bool shouldAutoDeleteAppLogsAfterJudging() const;
	bool getViolationCheck() const;
	bool isViolationCompilerEnabled(const QString &compilerName) const;
	bool isViolationCompilerSelected(const QString &compilerName) const;
	bool getNamingCheck() const;
	const QString &getNamingPattern() const;
	void setRegionEnabled(bool);
	void setViolationCheck(bool);
	void setViolationCompilers(const QStringList &compilerNames);
	void setNamingCheck(bool);
	void setNamingPattern(const QString &);
	const QString &getStatementPdfName() const;
	// Never-edited contests use "<day>"; a cleared name stays empty.
	QString statementPdfNamePattern() const;
	bool isStatementPdfNameSet() const;
	void setStatementPdfName(const QString &);
	void evaluateContestantRules();

	Task *getTask(int) const;
	void swapTask(int, int);
	const QList<Task *> &getTaskList() const;
	Contestant *getContestant(const QString &) const;
	QList<Contestant *> getContestantList() const;
	int getTotalTimeLimit() const;
	int getTotalScore() const;
	void addTask(Task *);
	void deleteTask(int);
	void refreshContestantList();
	void deleteContestant(const QString &);
	void writeToJson(QJsonObject &);
	void writeDayToJson(QJsonObject &);
	void writeStatusToJson(QJsonObject &);
	void readFromStream(QDataStream &);
	int readFromJson(const QJsonObject &);
	int readDayFromJson(const QJsonObject &);
	int readStatusFromJson(const QJsonObject &);
	const QStringList &getTaskReferences() const;
	ContestRepairReport repairBrokenConfiguration();

  private:
	QString contestTitle;
	bool regionEnabled{false};
	bool violationCheck{false};
	QStringList violationCompilers;
	bool violationCompilersConfigured{false};
	QVector<ViolationRule> legacyViolationRules;
	bool namingCheck{false};
	QString namingPattern;
	QString statementPdfName;
	bool statementPdfNameSet{false};
	Settings *settings{};
	QList<Task *> taskList;
	QMap<QString, Contestant *> contestantList;
	QStringList taskReferences;
	bool stopJudging{};
	void judge(Contestant *);
	void judge(const QVector<std::pair<Contestant *, int>> &, bool ignoreRules = false);
	void clearPath(const QString &);
	JudgingController *controller;
	int readMetadataFromJson(const QJsonObject &);
	int readContestantsFromJson(const QJsonObject &);

  public slots:
	void judge(const QList<std::pair<QString, QVector<int>>> &, bool ignoreRules = false);
	void judgeAll();
	void stopJudgingSlot();

  signals:
	void taskAddedForContestant();
	void taskDeletedForContestant(int);
	void taskAddedForViewer();
	void taskDeletedForViewer(int);
	void problemTitleChanged();
	void dialogAlert(QString);
	void singleCaseFinished(QString, int, int, int, int, int, int, qint64);
	void singleSubtaskDependenceFinished(int, int, int);
	void taskJudgingStarted(QString);
	void taskJudgingFinished();
	void taskJudgedDisplay(const QString &, const QList<QList<int>> &, const int);
	void contestantJudgingStart(QString);
	void contestantJudgingFinished();
	void contestantJudgedDisplay(const QString &, const int, const int);
	void contestantSkipped(const QString &name, const QString &title, const QString &message, int progress);
	void compileError(int, int);
	void stopJudgingSignal();
};
