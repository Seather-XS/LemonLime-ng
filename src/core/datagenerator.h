/*
 * SPDX-FileCopyrightText: 2026 Project LemonLime
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <QList>
#include <QMap>
#include <QObject>
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>
#include <atomic>

class Task;

class DataGenerator : public QObject {
	Q_OBJECT

  public:
	enum Stage { InputStage = 0, OutputStage = 1 };

	struct WrongSolution {
		enum Verdict {
			Accepted = 0,
			WrongAnswer,
			RuntimeError,
			TimeLimitExceeded,
			MemoryLimitExceeded,
			VerdictCount
		};

		QString name;
		QString sourcePath;
		int weight{100};
		// Bitmask of Verdict per test key ("data/<file name>"); a missing key means no restriction.
		QMap<QString, int> requirements;

		int requirementFor(const QString &testKey) const;
	};

	// Settings of one generated test case (one subtask when subtaskMode is on).
	struct TestPoint {
		int timeLimit{};   // milliseconds; 0 uses the task time limit
		int memoryLimit{}; // MiB; 0 uses the task memory limit
		int fullScore{};   // points; 0 shares the total score evenly
	};

	struct Options {
		enum class WriteMode { None, Overwrite, Append };

		QString taskDirectory;
		QString namePattern{QStringLiteral("<name><testid>")};
		QString sampleNamePattern{QStringLiteral("<name><testid>")};
		QString inputSuffix{QStringLiteral(".in")};
		QString outputSuffix{QStringLiteral(".ans")};
		QString sampleSuffix{QStringLiteral(".ans")};
		bool noInputFile{false};
		bool noOutputFile{false};
		bool disableSolutionTleMleCheck{false};
		bool interactionTask{false};
		QString interactorSource;
		QString interactorName;
		QString graderSource;
		QString sampleInteractorSource;
		QString sampleInteractorName;
		QString sampleGraderSource;
		QString interactionInputFileName;
		QString interactionOutputFileName;
		bool interactionStandardInput{false};
		bool interactionStandardOutput{false};
		bool subtaskMode{false};
		int caseCount{10};
		QList<int> subtaskCases;
		bool subtaskNaming{false};
		int sampleCount{0};
		// One entry per generated test case, in plan order; a list of another size is ignored.
		QList<TestPoint> testPoints;
		WriteMode writeMode{WriteMode::Overwrite};
		QList<int> onlyTests; // planned test indices to (re)generate; empty means all
		QStringList onlyTestNames; // file names of onlyTests, in the same order; empty means plan them
		QString compilerLocation;
		QString compilerArguments;
		QProcessEnvironment environment;
		int compileTimeLimit{10000};
		int runTimeLimit{60000};
		int solutionTimeLimit{1000};
		int solutionMemoryLimit{128};
		double extraTimeRatio{};
		QList<WrongSolution> wrongSolutions;
		int wrongThreshold{0}; // 0 means the sum of all weights
		int attemptLimit{0};   // max sets generated per test point; 0 means no limit
	};

	struct Group {
		QStringList inputs;
		QStringList outputs;
	};

	struct PlannedTest {
		int subtask{0};
		int testId{0};
		int groupIndex{-1};
		bool sample{false};
		QString fileName;
	};

	struct Result {
		bool ok{false};
		bool cancelled{false};
		QString error;
		QList<Group> groups;
		QStringList sampleAnswers;
		QStringList weakTests; // test points below the strength threshold; their data was removed

		int testCount() const;
	};

	struct FileStatus {
		QString path;
		int state{0};
		QStringList details;
	};

	explicit DataGenerator(QObject *parent = nullptr);

	void resetCancellation();
	void cancel();
	bool run(const Options &options, Result *result);

	static QString generatorDirectory(const QString &taskDirectory);

	static QString generatorTemplate();
	static QString solutionTemplate();
	static QString wrongTemplate(const QString &baseName);
	static bool ensureGeneratorTemplate(const QString &taskDirectory);
	static bool ensureSolutionTemplate(const QString &taskDirectory);
	static bool ensureWrongTemplate(const QString &taskDirectory, const QString &baseName);
	static bool removeWrongSolutionFiles(const QString &taskDirectory, const QString &baseName);
	static QString sourceFile(const QString &taskDirectory, const QString &baseName);

	static QString wrongVerdictName(int verdict);
	static int allWrongVerdicts();
	static QString testKey(const QString &folder, const QString &fileName);

	static QString configPath(const QString &taskDirectory);
	static bool loadConfig(const QString &taskDirectory, Options *options);
	static bool saveConfig(const QString &taskDirectory, const Options &options);

	static QList<FileStatus> loadStatuses(const QString &taskDirectory);
	static bool saveStatuses(const QString &taskDirectory, const QList<FileStatus> &statuses);

	static QList<PlannedTest> planTests(const Options &options, const QString &taskName, QString *error);

	// Number of generated test cases: the number of subtasks, or the test point count.
	static int testPointCount(const Options &options);

	// Files in data/ and down/ whose suffix matches the configured ones but that are used by
	// neither the test cases of the task nor the current plan; they can be deleted safely.
	// Returns an empty list and sets error when the current settings cannot be planned.
	static QStringList unusedFiles(const QString &taskDirectory, const Options &options, const Task *task,
	                               QString *error = nullptr);

	static void applyToTask(Task *task, const Result &result, int timeLimit, int memoryLimit, bool append,
	                        const QList<TestPoint> &testPoints = {});

  signals:
	void logMessage(const QString &message);
	void statusMessage(const QString &message);
	void fileStarted(int testIndex, int stage);
	void fileFinished(int testIndex, int stage, bool ok, const QString &detail);

  private:
	void log(const QString &message);
	void setStatus(const QString &message);
	bool checkWrongSolutions(const Options &options, const QList<QString> &executables, const QString &testKey,
	                         const QString &inputPath, const QString &answerPath, const QString &sandboxDir,
	                         const QProcessEnvironment &environment, int timeLimit, int memoryLimit,
	                         int *strength, int *total, QStringList *details);
	std::atomic<bool> cancellationRequested{false};
	bool compile(const Options &options, const QString &sourceFile, const QString &baseName,
	             const QStringList &otherBaseNames, const QString &sandbox, const std::atomic<bool> &stopFlag,
	             QString *error);
};
