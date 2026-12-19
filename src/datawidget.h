/*
 * SPDX-FileCopyrightText: 2026 Project LemonLime
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "core/datagenerator.h"
#include <QString>
#include <QWidget>

class Contest;
class Settings;
class Task;
class QCheckBox;
class QFrame;
class QRadioButton;
class QGroupBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QSpinBox;
class QTableWidget;
class QThread;
class QTimer;

class DataWidget : public QWidget {
	Q_OBJECT

  public:
	explicit DataWidget(QWidget *parent = nullptr);
	~DataWidget();
	void changeEvent(QEvent *) override;
	void showEvent(QShowEvent *) override;
	bool eventFilter(QObject *watched, QEvent *event) override;

	void setContest(Contest *);
	void setSettings(Settings *);
	void refresh();

  signals:
	void contestModified();
	void statusChanged(const QString &message);

  private slots:
	void taskSelectionChanged();
	void generateClicked();
	void wrongGenerateClicked();
	void cancelGeneration();
	void openGeneratorFile();
	void openSolutionFile();
	void editInteractionHeader();
	void editInteractionGrader();
	void editSampleGrader();
	void editSampleCode();
	void migrateInteractionHeader();
	void addToTestClicked();
	void clearInvalidFiles();
	void generateFinished();
	void openDataFolder();
	void openDownFolder();
	void saveConfig();
	void fileStarted(int testIndex, int stage);
	void fileFinished(int testIndex, int stage, bool ok, const QString &detail);
	void updateGenerateButton();
	void showResultMenu(const QPoint &pos);

  private:
	void buildUi();
	void retranslate();
	void appendLog(const QString &line);
	void setStatus(const QString &text);
	void updateParameterState();
	void rebuildResultTable(bool force = false);
	void refreshRowLabel(int planIndex);
	void setRowStatus(int fileRow, int status);
	int planIndexAt(const QModelIndex &index) const;
	void applyStoredStatuses();
	void saveResultStatuses();
	void resetRowStates();
	void resetPlanStates(const QList<int> &indices);
	void startGeneration(bool useWrongs);
	void regenerateTests(const QList<int> &indices, bool useWrongs);
	QList<int> selectedPlanIndices() const;
	void setWrongControlsEnabled(bool enabled);
	void rebuildWrongTable();
	void updateWrongTotals();
	void newWrongSolution();
	void removeWrongSolution();
	void renameWrongSolution(int row);
	void editWrongRequirements(int row);
	void editWrongSource(int row);
	void modifyTestPointSettings();
	QString wrongSourceBase(const DataGenerator::WrongSolution &wrong) const;
	int wrongWeightSum() const;
	QStringList columnLabels() const;
	void openSourceFile(const QString &baseName);
	void openInteractionFile(const QString &path);
	void updateInteractionButtons(Task *task, bool idle);
	DataGenerator::Options uiOptions() const;
	void loadConfigFor(Task *task);
	void flushConfig();
	void scheduleSaveConfig();
	Task *currentTask() const;
	Task *taskForDirectory(const QString &directory) const;
	bool collectOptions(Task *task, DataGenerator::Options *options, QString *error,
	                    bool includeWrongs = true);

	Contest *curContest{};
	Settings *settings{};
	DataGenerator *generator{};

	QListWidget *taskList{};
	QLineEdit *patternEdit{};
	QLineEdit *caseCountEdit{};
	QLineEdit *samplePatternEdit{};
	QCheckBox *subtaskBox{};
	QLabel *caseCountLabel{};
	QLabel *sampleCountLabel{};
	QCheckBox *subtaskNamingBox{};
	QSpinBox *sampleSpin{};
	QLineEdit *inputSuffixEdit{};
	QLineEdit *outputSuffixEdit{};
	QLineEdit *sampleSuffixEdit{};
	QCheckBox *noInputBox{};
	QCheckBox *noOutputBox{};
	QCheckBox *disableSolutionTleMleBox{};
	QRadioButton *overwriteBox{};
	QRadioButton *appendBox{};
	QPushButton *generateButton{};
	QPushButton *configButton{};
	QPushButton *viewDataButton{};
	QPushButton *viewDownButton{};
	QPushButton *wrongGenerateButton{};
	QPushButton *runningGenerateButton{};
	QPushButton *editGeneratorButton{};
	QPushButton *editSolutionButton{};
	QPushButton *addToTestButton{};
	QPushButton *clearInvalidButton{};
	QFrame *interactionPanel{};
	QPushButton *editHeaderButton{};
	QPushButton *editInteractorButton{};
	QPushButton *editSampleGraderButton{};
	QPushButton *editSampleCodeButton{};
	QPushButton *migrateHeaderButton{};
	QGroupBox *taskBox{};
	QWidget *rightPanel{};
	QGroupBox *wrongBox{};
	QTableWidget *wrongTable{};
	QPushButton *newWrongButton{};
	QPushButton *removeWrongButton{};
	QSpinBox *wrongThresholdSpin{};
	QLabel *wrongThresholdLabel{};
	QLabel *wrongTotalLabel{};
	QGroupBox *resultBox{};
	QLabel *statusLabel{};
	QTableWidget *resultTable{};

	QList<DataGenerator::WrongSolution> wrongs;
	QList<DataGenerator::TestPoint> testPoints;
	QString testPointsSignature;

	QList<DataGenerator::PlannedTest> plan;
	QList<int> rowStates;
	QList<QStringList> rowDetails;
	QList<QString> rowPaths;
	QList<QLabel *> planStatusLabels;
	QList<QList<int>> rowPlans;
	QList<int> planToRow;
	int currentDetailRow{-1};
	QString planSignature;

	QThread *generateThread{};
	bool generateOk{false};
	bool generationCancelling{false};
	bool lastUseWrongs{false};
	bool pendingPartial{false};
	QList<int> pendingIndices;
	QString pendingTaskDirectory;
	QString configTask;
	QTimer *configTimer{};
	bool loadingConfig{false};
	int wrongTotal{-1};
	int wrongThresholdIntent{-1};
	bool wrongThresholdUserSet{false};
	DataGenerator::Options pendingOptions;
	DataGenerator::Result pendingResult;
};
