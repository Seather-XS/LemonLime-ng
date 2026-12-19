/*
 * SPDX-FileCopyrightText: 2026 Project LemonLime
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "core/datagenerator.h"
#include "base/ProcessUtil.hpp"
#include "base/settings.h"
#include "core/processrunner.h"
#include "core/task.h"
#include "core/testcase.h"
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QStringList>
#include <QTemporaryDir>
#include <filesystem>
#include <system_error>
#include <utility>

namespace {
	constexpr int prefixPatternDefaultsVersion = 1;

	QString twoDigits(int value) { return QStringLiteral("%1").arg(value, 2, 10, QChar('0')); }

	QString executableSuffix() {
#ifdef Q_OS_WIN32
		return QStringLiteral(".exe");
#else
		return {};
#endif
	}

	const QStringList &sourceSuffixes() {
		static const QStringList suffixes = {QStringLiteral(".cpp"), QStringLiteral(".cc"),
		                                     QStringLiteral(".cxx"), QStringLiteral(".c")};
		return suffixes;
	}

	QString findSource(const QString &directory, const QString &baseName) {
		for (const QString &suffix : sourceSuffixes()) {
			const QString path = directory + QChar('/') + baseName + suffix;

			if (QFileInfo::exists(path))
				return path;
		}

		return {};
	}

	QStringList extraSources(const QString &directory, const QString &baseName, const QStringList &otherBaseNames) {
		QStringList names;

		for (const QString &suffix : sourceSuffixes()) {
			const QStringList files =
			    QDir(directory).entryList({QStringLiteral("*") + suffix}, QDir::Files, QDir::Name);

			for (const QString &name : files) {
				const QString base = name.left(name.length() - suffix.length());
				bool excluded = base.compare(baseName, Qt::CaseInsensitive) == 0;

				// Wrong solutions are programs of their own and are always compiled on demand, so
				// they must never be linked into gen/sol even when they are not being checked.
				if (base.startsWith(QStringLiteral("wrong_"), Qt::CaseInsensitive))
					excluded = true;

				for (const QString &other : otherBaseNames)
					if (base.compare(other, Qt::CaseInsensitive) == 0)
						excluded = true;

				if (excluded)
					continue;

				names.append(name);
			}
		}

		return names;
	}

	QStringList splitArguments(const QString &text) {
		return text.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
	}

	// Compiled generator programs are cached in the task's generator folder, so an unchanged
	// program is not rebuilt on every generation. Bump the version when the fingerprint or the
	// layout of the cache changes.
	constexpr int compileCacheFormatVersion = 1;

	QString compileCacheDirectory(const QString &taskDirectory) {
		return DataGenerator::generatorDirectory(taskDirectory) + QStringLiteral("/.cache");
	}

	QString compileCacheFile(const QString &cacheDirectory, const QString &baseName, const QString &suffix) {
		return cacheDirectory + QChar('/') + baseName + suffix;
	}

	void appendFileFingerprint(QByteArray *manifest, const QString &directory, const QString &fileName) {
		QByteArray digest;
		QFile file(directory + QChar('/') + fileName);

		if (file.open(QIODevice::ReadOnly)) {
			QCryptographicHash hash(QCryptographicHash::Sha256);
			hash.addData(&file);
			digest = hash.result().toHex();
		}

		manifest->append(fileName.toUtf8());
		manifest->append(':');
		manifest->append(digest);
		manifest->append('\n');
	}

	// Fingerprint of everything that decides the compiled program: the toolchain, the compiler
	// arguments and the sources and headers the arguments are built from.
	QString compileFingerprint(const DataGenerator::Options &options, const QString &sourceFile,
	                           const QStringList &extras) {
		const QFileInfo source(sourceFile);
		const QString directory = source.absolutePath();
		const QFileInfo compiler(options.compilerLocation);

		QByteArray manifest = QByteArrayLiteral("lemon-generator-build/") +
		                      QByteArray::number(compileCacheFormatVersion) + '\n';
		manifest += QDir::fromNativeSeparators(compiler.absoluteFilePath()).toUtf8();
		manifest += ' ';
		manifest += QByteArray::number(compiler.size());
		manifest += ' ';
		manifest += QByteArray::number(compiler.lastModified().toMSecsSinceEpoch());
		manifest += '\n';

		for (const QString &argument : splitArguments(options.compilerArguments))
			manifest += argument.toUtf8() + '\n';

		QStringList inputs = extras;
		inputs.prepend(source.fileName());

		const QFileInfoList headers =
		    QDir(directory).entryInfoList({QStringLiteral("*.h"), QStringLiteral("*.hpp"), QStringLiteral("*.hh"),
		                                   QStringLiteral("*.hxx"), QStringLiteral("*.inl")},
		                                  QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot, QDir::Name);

		for (const QFileInfo &header : headers)
			if (! inputs.contains(header.fileName(), Qt::CaseInsensitive))
				inputs.append(header.fileName());

		inputs.sort();

		for (const QString &fileName : std::as_const(inputs))
			appendFileFingerprint(&manifest, directory, fileName);

		return QString::fromLatin1(QCryptographicHash::hash(manifest, QCryptographicHash::Sha256).toHex());
	}

	bool reuseCachedBuild(const QString &cacheDirectory, const QString &baseName, const QString &fingerprint,
	                      const QString &destination) {
		const QString cached = compileCacheFile(cacheDirectory, baseName, executableSuffix());
		QFile stamp(compileCacheFile(cacheDirectory, baseName, QStringLiteral(".fingerprint")));

		if (! QFileInfo(cached).isFile() || ! stamp.open(QIODevice::ReadOnly | QIODevice::Text))
			return false;

		if (QString::fromUtf8(stamp.readAll()).trimmed() != fingerprint)
			return false;

		QFile::remove(destination);

		if (! QFile::copy(cached, destination))
			return false;

		QFile::setPermissions(destination, QFile::permissions(destination) | QFileDevice::ExeOwner |
		                                     QFileDevice::ExeGroup | QFileDevice::ExeOther);
		return true;
	}

	void storeCachedBuild(const QString &cacheDirectory, const QString &baseName, const QString &executable,
	                      const QString &fingerprint) {
		if (! QDir().mkpath(cacheDirectory))
			return;

		const QString cached = compileCacheFile(cacheDirectory, baseName, executableSuffix());
		const QString stampPath = compileCacheFile(cacheDirectory, baseName, QStringLiteral(".fingerprint"));

		// Drop the stamp first, so an interrupted update never pairs it with another binary.
		QFile::remove(stampPath);
		QFile::remove(cached);

		if (! QFile::copy(executable, cached))
			return;

		const QByteArray data = fingerprint.toUtf8() + '\n';
		QSaveFile stamp(stampPath);

		if (! stamp.open(QIODevice::WriteOnly) || stamp.write(data) != data.size() || ! stamp.commit())
			QFile::remove(cached);
	}

	QProcessEnvironment mergedEnvironment(const QProcessEnvironment &compilerEnvironment) {
		QProcessEnvironment environment = compilerEnvironment;
		const QProcessEnvironment system = QProcessEnvironment::systemEnvironment();

		for (const QString &key : system.keys()) {
			if (environment.contains(key)) {
				if (key.compare(QStringLiteral("PATH"), Qt::CaseInsensitive) != 0)
					continue;

#ifdef Q_OS_WIN32
				environment.insert(key, environment.value(key) + QChar(';') + system.value(key));
#else
				environment.insert(key, environment.value(key) + QChar(':') + system.value(key));
#endif
			} else {
				environment.insert(key, system.value(key));
			}
		}

		return environment;
	}

	struct ProcessOutcome {
		bool started{false};
		bool finished{false};
		bool cancelled{false};
		int exitCode{-1};
		QByteArray output;
		QByteArray errorOutput;
	};

	ProcessOutcome runProcess(const QString &program, const QStringList &arguments,
	                          const QString &workingDirectory, const QProcessEnvironment &environment,
	                          int timeLimit, const QString &inputFile, const QString &outputFile,
	                          const std::atomic<bool> &stopFlag) {
		ProcessOutcome outcome;
		QProcess process;
		Lemon::common::suppressConsoleWindow(process);
		process.setProcessChannelMode(QProcess::SeparateChannels);
		process.setProcessEnvironment(environment);
		process.setWorkingDirectory(workingDirectory);

		if (! inputFile.isEmpty())
			process.setStandardInputFile(inputFile);

		if (! outputFile.isEmpty())
			process.setStandardOutputFile(outputFile);

		process.start(program, arguments);

		while (! process.waitForStarted(50)) {
			if (stopFlag.load()) {
				process.kill();
				process.waitForFinished(2000);
				outcome.cancelled = true;
				return outcome;
			}

			if (process.state() == QProcess::Running)
				break;

			if (process.state() != QProcess::Starting) {
				outcome.errorOutput = process.errorString().toUtf8();
				return outcome;
			}
		}

		outcome.started = true;
		QElapsedTimer timer;
		timer.start();

		while (true) {
			if (stopFlag.load()) {
				process.kill();
				process.waitForFinished(2000);
				outcome.cancelled = true;
				break;
			}

			const int remaining = timeLimit - static_cast<int>(timer.elapsed());

			if (remaining <= 0)
				break;

			if (process.waitForFinished(qMin(remaining, 50)) || process.state() == QProcess::NotRunning) {
				outcome.finished = true;
				break;
			}
		}

		if (! outcome.finished && stopFlag.load())
			outcome.cancelled = true;

		if (! outcome.finished && ! outcome.cancelled) {
			process.kill();
			process.waitForFinished(2000);
		}

		if (outcome.cancelled)
			return outcome;

		outcome.exitCode = process.exitCode();
		outcome.output = process.readAllStandardOutput();
		outcome.errorOutput = process.readAllStandardError();
		return outcome;
	}

	// Files of the directory whose name ends with one of the suffixes and is not in keep.
	// Names are compared case-insensitively, so a differently capitalised file is not listed.
	QStringList suffixedFiles(const QString &directory, const QStringList &suffixes, const QSet<QString> &keep) {
		QStringList files;
		const QDir dir(directory);

		for (const QFileInfo &info : dir.entryInfoList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot)) {
			const QString name = info.fileName();

			if (keep.contains(name.toLower()))
				continue;

			for (const QString &suffix : suffixes) {
				if (! suffix.isEmpty() && name.endsWith(suffix, Qt::CaseInsensitive)) {
					files.append(info.absoluteFilePath());
					break;
				}
			}
		}

		return files;
	}

	// The name inside data/ that a stored test case path points at, so a file a test case uses is
	// never treated as unused. Unrecognised forms fall back to the bare file name.
	QString dataFileName(const QString &taskName, const QString &stored) {
		const QString path = QDir::fromNativeSeparators(stored);

		if (path.isEmpty())
			return {};

		const QString marker = taskName + QStringLiteral("/data/");
		const int at = taskName.isEmpty() ? -1 : path.indexOf(marker);

		if (at >= 0)
			return path.mid(at + marker.size());

		QString rest = path;

		if (rest.startsWith(QStringLiteral("data/")))
			rest = rest.mid(5);

		return QFileInfo(rest).fileName();
	}

	std::filesystem::path nativePath(const QString &path) {
#if defined(Q_OS_WIN)
		return std::filesystem::path(path.toStdWString());
#else
		return std::filesystem::path(QFile::encodeName(path).constData());
#endif
	}

	int touchFiles(const QString &directory) {
		int touched = 0;
		QDirIterator iterator(directory, QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot,
		                      QDirIterator::Subdirectories);

		while (iterator.hasNext()) {
			std::error_code error;
			std::filesystem::last_write_time(nativePath(iterator.next()),
			                                 std::filesystem::file_time_type::clock::now(), error);

			if (! error)
				++touched;
		}

		return touched;
	}

	QString firstLines(const QByteArray &text, int maxLength = 4000) {
		const QString trimmed = QString::fromLocal8Bit(text).trimmed();
		return trimmed.length() <= maxLength ? trimmed : trimmed.left(maxLength) + QStringLiteral(" …");
	}

	// The judge runs on Linux: data files must only contain LF line endings,
	// so CRLF (and a lone CR) written on Windows is turned into LF.
	QByteArray toUnixLineEndings(const QByteArray &data) {
		if (! data.contains('\r'))
			return data;

		const int size = static_cast<int>(data.size());
		QByteArray converted;
		converted.reserve(size);

		for (int i = 0; i < size; i++) {
			if (data.at(i) != '\r') {
				converted.append(data.at(i));
				continue;
			}

			converted.append('\n');

			if (i + 1 < size && data.at(i + 1) == '\n')
				i++;
		}

		return converted;
	}

	bool rewriteWithUnixLineEndings(const QString &path) {
		QByteArray data;
		{
			QFile source(path);

			if (! source.open(QIODevice::ReadOnly))
				return false;

			data = source.readAll();
		}

		const QByteArray converted = toUnixLineEndings(data);

		if (converted == data)
			return true;

		QSaveFile destination(path);

		if (! destination.open(QIODevice::WriteOnly))
			return false;

		if (destination.write(converted) != converted.size()) {
			destination.cancelWriting();
			return false;
		}

		return destination.commit();
	}

	// Compares answers the way most judges do: trailing spaces of each line and
	// trailing blank lines are ignored.
	QStringList normalizedLines(const QByteArray &data) {
		QStringList lines = QString::fromUtf8(data).split(QChar('\n'));

		for (QString &line : lines) {
			if (line.endsWith(QChar('\r')))
				line.chop(1);

			while (! line.isEmpty() && (line.back() == QChar(' ') || line.back() == QChar('\t')))
				line.chop(1);
		}

		while (! lines.isEmpty() && lines.last().isEmpty())
			lines.removeLast();

		return lines;
	}

	bool answersMatch(const QString &expectedPath, const QString &actualPath) {
		QFile expected(expectedPath);
		QFile actual(actualPath);

		if (! expected.open(QIODevice::ReadOnly) || ! actual.open(QIODevice::ReadOnly))
			return false;

		return normalizedLines(expected.readAll()) == normalizedLines(actual.readAll());
	}
}

QString DataGenerator::generatorDirectory(const QString &taskDirectory) {
	return QDir::fromNativeSeparators(taskDirectory) + QStringLiteral("/generator");
}

QString DataGenerator::generatorTemplate() {
	return QString::fromUtf8(R"CPP(// gen.cpp -- data generator (written by LemonLime; edit freely).
//
// LemonLime runs `gen <sub_id> <test_id> <attempt>` and stores stdout as one input file:
//   sub_id  : subtask id; 0 when subtasks are off, -1 for samples;
//   test_id : test point id (inside the subtask when files are named by subtask);
//   attempt : 0 for the first set; it grows when the set is regenerated because
//             the wrong solutions did not reach the strength threshold, so mix it
//             into the seed to get a different set on every attempt.
//
// Only main() and main(int argc, char **argv) are guaranteed by C++.
// main(int sub_id, int test_id) compiles with a warning but really receives
// argc and the truncated argv pointer, so the ids are read from argv here.
#include <cstdio>
#include <cstdlib>
#include <random>

static std::mt19937_64 rng;

// rand_int(l, r): a random integer in [l, r].
long long rand_int(long long l, long long r) {
	std::uniform_int_distribution<long long> dist(l, r);
	return dist(rng);
}

int main(int argc, char **argv) {
	const int sub_id = argc > 1 ? std::atoi(argv[1]) : 0;
	const int test_id = argc > 2 ? std::atoi(argv[2]) : 1;
	const int attempt = argc > 3 ? std::atoi(argv[3]) : 0;

	// Seed from sub_id / test_id / attempt: the same call always gives the same data.
	rng.seed(static_cast<std::mt19937_64::result_type>(
	    static_cast<unsigned long long>(sub_id + 2) * 1000003ULL +
	    static_cast<unsigned long long>(test_id) * 1000003ULL +
	    static_cast<unsigned long long>(attempt) * 1000000007ULL));

	// TODO: replace with the real data format of this problem.
	const int n = static_cast<int>(rand_int(1, 10));
	std::printf("%d\n", n);

	for (int i = 0; i < n; i++)
		std::printf("%lld%c", rand_int(1, 1000000000LL), i + 1 == n ? '\n' : ' ');

	return 0;
}
)CPP");
}

QString DataGenerator::sourceFile(const QString &taskDirectory, const QString &baseName) {
	return findSource(generatorDirectory(taskDirectory), baseName);
}

QString DataGenerator::configPath(const QString &taskDirectory) {
	return generatorDirectory(taskDirectory) + QStringLiteral("/config.json");
}

bool DataGenerator::loadConfig(const QString &taskDirectory, Options *options) {
	QFile file(configPath(taskDirectory));

	if (! file.open(QIODevice::ReadOnly | QIODevice::Text))
		return false;

	const QJsonObject object = QJsonDocument::fromJson(file.readAll()).object();

	if (object.isEmpty())
		return false;

	const bool migratePrefixDefaults =
	    object.value(QStringLiteral("prefixPatternDefaultsVersion")).toInt() < prefixPatternDefaultsVersion;

	if (object.contains(QStringLiteral("namePattern"))) {
		options->namePattern = object.value(QStringLiteral("namePattern")).toString();

		if (migratePrefixDefaults && options->namePattern.trimmed().isEmpty())
			options->namePattern = QStringLiteral("<name><testid>");
	}

	if (object.contains(QStringLiteral("sampleNamePattern"))) {
		options->sampleNamePattern = object.value(QStringLiteral("sampleNamePattern")).toString();

		if (migratePrefixDefaults && options->sampleNamePattern.trimmed().isEmpty())
			options->sampleNamePattern = QStringLiteral("<name><testid>");
	}

	if (object.contains(QStringLiteral("inputSuffix")))
		options->inputSuffix = object.value(QStringLiteral("inputSuffix")).toString();

	if (object.contains(QStringLiteral("outputSuffix")))
		options->outputSuffix = object.value(QStringLiteral("outputSuffix")).toString();

	if (object.contains(QStringLiteral("sampleSuffix")))
		options->sampleSuffix = object.value(QStringLiteral("sampleSuffix")).toString();

	if (object.contains(QStringLiteral("noInputFile")))
		options->noInputFile = object.value(QStringLiteral("noInputFile")).toBool();

	if (object.contains(QStringLiteral("noOutputFile")))
		options->noOutputFile = object.value(QStringLiteral("noOutputFile")).toBool();

	if (object.contains(QStringLiteral("disableSolutionTleMleCheck")))
		options->disableSolutionTleMleCheck =
		    object.value(QStringLiteral("disableSolutionTleMleCheck")).toBool();

	if (object.contains(QStringLiteral("subtaskMode")))
		options->subtaskMode = object.value(QStringLiteral("subtaskMode")).toBool();

	if (object.contains(QStringLiteral("subtaskNaming")))
		options->subtaskNaming = object.value(QStringLiteral("subtaskNaming")).toBool();

	if (object.contains(QStringLiteral("caseCount")))
		options->caseCount = object.value(QStringLiteral("caseCount")).toInt(options->caseCount);

	if (object.contains(QStringLiteral("sampleCount")))
		options->sampleCount = object.value(QStringLiteral("sampleCount")).toInt(options->sampleCount);

	if (object.contains(QStringLiteral("testPoints"))) {
		options->testPoints.clear();

		for (const QJsonValue &value : object.value(QStringLiteral("testPoints")).toArray()) {
			const QJsonObject entry = value.toObject();
			TestPoint testPoint;
			testPoint.timeLimit = entry.value(QStringLiteral("timeLimit")).toInt();
			testPoint.memoryLimit = entry.value(QStringLiteral("memoryLimit")).toInt();
			testPoint.fullScore = entry.value(QStringLiteral("fullScore")).toInt();
			options->testPoints.append(testPoint);
		}
	}

	if (object.contains(QStringLiteral("writeMode"))) {
		const QString mode = object.value(QStringLiteral("writeMode")).toString();

		if (mode == QStringLiteral("append"))
			options->writeMode = Options::WriteMode::Append;
		else if (mode == QStringLiteral("none"))
			options->writeMode = Options::WriteMode::None;
		else
			options->writeMode = Options::WriteMode::Overwrite;
	} else if (object.contains(QStringLiteral("configureTestCases"))) {
		options->writeMode = object.value(QStringLiteral("configureTestCases")).toBool()
		                         ? Options::WriteMode::Overwrite
		                         : Options::WriteMode::None;
	}

	if (object.contains(QStringLiteral("subtaskCases"))) {
		options->subtaskCases.clear();

		for (const QJsonValue &value : object.value(QStringLiteral("subtaskCases")).toArray())
			options->subtaskCases.append(value.toInt());
	}

	if (object.contains(QStringLiteral("wrongThreshold")))
		options->wrongThreshold = object.value(QStringLiteral("wrongThreshold")).toInt();

	if (object.contains(QStringLiteral("wrongSolutions"))) {
		const QDir directory(generatorDirectory(taskDirectory));
		options->wrongSolutions.clear();

		for (const QJsonValue &value : object.value(QStringLiteral("wrongSolutions")).toArray()) {
			const QJsonObject entry = value.toObject();
			const QString file = entry.value(QStringLiteral("file")).toString();

			if (file.isEmpty())
				continue;

			WrongSolution wrong;
			wrong.name = entry.value(QStringLiteral("name")).toString();
			wrong.sourcePath = directory.absoluteFilePath(file);
			wrong.weight = qBound(1, entry.value(QStringLiteral("weight")).toInt(100), 100);
			const QJsonObject requirements = entry.value(QStringLiteral("requirements")).toObject();

			for (auto it = requirements.constBegin(); it != requirements.constEnd(); ++it)
				wrong.requirements.insert(it.key(), it.value().toInt() & allWrongVerdicts());

			options->wrongSolutions.append(wrong);
		}
	}

	return true;
}

bool DataGenerator::saveConfig(const QString &taskDirectory, const Options &options) {
	if (taskDirectory.isEmpty())
		return false;

	if (! QDir().mkpath(generatorDirectory(taskDirectory)))
		return false;

	QJsonObject object;
	object.insert(QStringLiteral("namePattern"), options.namePattern);
	object.insert(QStringLiteral("sampleNamePattern"), options.sampleNamePattern);
	object.insert(QStringLiteral("prefixPatternDefaultsVersion"), prefixPatternDefaultsVersion);
	object.insert(QStringLiteral("inputSuffix"), options.inputSuffix);
	object.insert(QStringLiteral("outputSuffix"), options.outputSuffix);
	object.insert(QStringLiteral("sampleSuffix"), options.sampleSuffix);
	object.insert(QStringLiteral("noInputFile"), options.noInputFile);
	object.insert(QStringLiteral("noOutputFile"), options.noOutputFile);
	object.insert(QStringLiteral("disableSolutionTleMleCheck"), options.disableSolutionTleMleCheck);
	object.insert(QStringLiteral("subtaskMode"), options.subtaskMode);
	object.insert(QStringLiteral("subtaskNaming"), options.subtaskNaming);
	object.insert(QStringLiteral("caseCount"), options.caseCount);
	object.insert(QStringLiteral("sampleCount"), options.sampleCount);

	QJsonArray testPoints;

	for (const TestPoint &testPoint : options.testPoints) {
		QJsonObject entry;
		entry.insert(QStringLiteral("timeLimit"), testPoint.timeLimit);
		entry.insert(QStringLiteral("memoryLimit"), testPoint.memoryLimit);
		entry.insert(QStringLiteral("fullScore"), testPoint.fullScore);
		testPoints.append(entry);
	}

	object.insert(QStringLiteral("testPoints"), testPoints);
	object.insert(QStringLiteral("configureTestCases"), options.writeMode != Options::WriteMode::None);
	object.insert(QStringLiteral("writeMode"),
	              options.writeMode == Options::WriteMode::Append
	                  ? QStringLiteral("append")
	                  : options.writeMode == Options::WriteMode::None ? QStringLiteral("none")
	                                                                  : QStringLiteral("overwrite"));

	QJsonArray counts;

	for (int count : options.subtaskCases)
		counts.append(count);

	object.insert(QStringLiteral("subtaskCases"), counts);

	QJsonArray wrongs;

	for (const WrongSolution &wrong : options.wrongSolutions) {
		QJsonObject entry;
		entry.insert(QStringLiteral("name"), wrong.name);
		entry.insert(QStringLiteral("file"), QFileInfo(wrong.sourcePath).fileName());
		entry.insert(QStringLiteral("weight"), wrong.weight);

		QJsonObject requirements;

		for (auto it = wrong.requirements.constBegin(); it != wrong.requirements.constEnd(); ++it)
			requirements.insert(it.key(), it.value());

		entry.insert(QStringLiteral("requirements"), requirements);
		wrongs.append(entry);
	}

	object.insert(QStringLiteral("wrongThreshold"), options.wrongThreshold);
	object.insert(QStringLiteral("wrongSolutions"), wrongs);

	QFile file(configPath(taskDirectory));

	if (! file.open(QIODevice::WriteOnly | QIODevice::Text))
		return false;

	file.write(QJsonDocument(object).toJson(QJsonDocument::Indented));
	return true;
}

QList<DataGenerator::FileStatus> DataGenerator::loadStatuses(const QString &taskDirectory) {
	QList<FileStatus> statuses;
	QFile file(generatorDirectory(taskDirectory) + QStringLiteral("/status.json"));

	if (! file.open(QIODevice::ReadOnly | QIODevice::Text))
		return statuses;

	const QJsonObject object = QJsonDocument::fromJson(file.readAll()).object();

	for (const QJsonValue &value : object.value(QStringLiteral("rows")).toArray()) {
		const QJsonObject row = value.toObject();
		FileStatus status;
		status.path = row.value(QStringLiteral("path")).toString();
		status.state = row.value(QStringLiteral("state")).toInt();

		for (const QJsonValue &detail : row.value(QStringLiteral("details")).toArray())
			status.details.append(detail.toString());

		if (! status.path.isEmpty())
			statuses.append(status);
	}

	return statuses;
}

bool DataGenerator::saveStatuses(const QString &taskDirectory, const QList<FileStatus> &statuses) {
	const QString directory = generatorDirectory(taskDirectory);

	if (directory.isEmpty() || ! QDir().mkpath(directory))
		return false;

	QJsonArray rows;

	for (const FileStatus &status : statuses) {
		QJsonObject row;
		row.insert(QStringLiteral("path"), status.path);
		row.insert(QStringLiteral("state"), status.state);

		QJsonArray details;

		for (const QString &detail : status.details)
			details.append(detail);

		row.insert(QStringLiteral("details"), details);
		rows.append(row);
	}

	QJsonObject object;
	object.insert(QStringLiteral("rows"), rows);

	QFile file(directory + QStringLiteral("/status.json"));

	if (! file.open(QIODevice::WriteOnly | QIODevice::Text))
		return false;

	file.write(QJsonDocument(object).toJson(QJsonDocument::Indented));
	return true;
}

QString DataGenerator::solutionTemplate() {
	return QString::fromUtf8(R"CPP(// sol.cpp -- model solution (written by LemonLime; edit freely).
// Reads one input from stdin and writes the expected answer to stdout.
#include <cstdio>

int main() {
	// TODO: implement the solution.
	return 0;
}
)CPP");
}

bool DataGenerator::ensureSolutionTemplate(const QString &taskDirectory) {
	const QString directory = generatorDirectory(taskDirectory);

	if (directory.isEmpty() || ! QDir().mkpath(directory))
		return false;

	if (! findSource(directory, QStringLiteral("sol")).isEmpty())
		return true;

	QFile file(directory + QStringLiteral("/sol.cpp"));

	if (! file.open(QIODevice::WriteOnly | QIODevice::Text))
		return false;

	file.write(solutionTemplate().toUtf8());
	return true;
}

QString DataGenerator::wrongTemplate(const QString &baseName) {
	return QString::fromUtf8(R"CPP(// %1 -- wrong solution (written by LemonLime; edit freely).
// Reads one input from stdin and writes the answer to stdout.
// LemonLime runs this program on every generated test point and compares the
// output with the answer of sol.cpp, so make it fail in the way you expect.
#include <cstdio>

int main() {
	// TODO: implement the wrong solution.
	return 0;
}
)CPP")
	    .arg(baseName);
}

bool DataGenerator::ensureWrongTemplate(const QString &taskDirectory, const QString &baseName) {
	const QString directory = generatorDirectory(taskDirectory);

	if (directory.isEmpty() || ! QDir().mkpath(directory))
		return false;

	if (! findSource(directory, baseName).isEmpty())
		return true;

	QFile file(directory + QChar('/') + baseName + QStringLiteral(".cpp"));

	if (! file.open(QIODevice::WriteOnly | QIODevice::Text))
		return false;

	file.write(wrongTemplate(baseName).toUtf8());
	return true;
}

bool DataGenerator::removeWrongSolutionFiles(const QString &taskDirectory, const QString &baseName) {
	const QString directory = generatorDirectory(taskDirectory);

	if (directory.isEmpty() || baseName.isEmpty() || baseName == QStringLiteral("gen") ||
	    baseName == QStringLiteral("sol"))
		return false;

	QStringList paths;

	for (const QString &suffix : sourceSuffixes())
		paths.append(directory + QChar('/') + baseName + suffix);

	paths.append(directory + QChar('/') + baseName + executableSuffix());

	bool ok = true;

	for (const QString &path : std::as_const(paths)) {
		if (! QFileInfo::exists(path))
			continue;

		if (! QFile::remove(path))
			ok = false;
	}

	return ok;
}

QString DataGenerator::wrongVerdictName(int verdict) {
	switch (verdict) {
		case WrongSolution::Accepted:
			return tr("Accepted");
		case WrongSolution::WrongAnswer:
			return tr("Wrong Answer");
		case WrongSolution::RuntimeError:
			return tr("Runtime Error");
		case WrongSolution::TimeLimitExceeded:
			return tr("Time Limit Exceeded");
		case WrongSolution::MemoryLimitExceeded:
			return tr("Memory Limit Exceeded");
		default:
			return QString::number(verdict);
	}
}

int DataGenerator::allWrongVerdicts() { return (1 << WrongSolution::VerdictCount) - 1; }

QString DataGenerator::testKey(const QString &folder, const QString &fileName) {
	return folder + QChar('/') + fileName;
}

int DataGenerator::WrongSolution::requirementFor(const QString &testKey) const {
	return requirements.value(testKey, allWrongVerdicts());
}

bool DataGenerator::ensureGeneratorTemplate(const QString &taskDirectory) {
	const QString directory = generatorDirectory(taskDirectory);

	if (directory.isEmpty() || ! QDir().mkpath(directory))
		return false;

	if (! findSource(directory, QStringLiteral("gen")).isEmpty())
		return true;

	QFile file(directory + QStringLiteral("/gen.cpp"));

	if (! file.open(QIODevice::WriteOnly | QIODevice::Text))
		return false;

	file.write(generatorTemplate().toUtf8());
	return true;
}

int DataGenerator::testPointCount(const Options &options) {
	if (options.subtaskMode)
		return options.subtaskCases.size();

	return qMax(0, options.caseCount);
}

QList<DataGenerator::PlannedTest> DataGenerator::planTests(const Options &options, const QString &taskName,
                                                           QString *error) {
	QList<PlannedTest> tests;

	if (options.namePattern.trimmed().isEmpty()) {
		*error = tr("The file name prefix cannot be empty.");
		return tests;
	}

	const bool usesSubId = options.namePattern.contains(QStringLiteral("<subid>"));

	if (usesSubId && ! options.subtaskMode) {
		*error = tr("<subid> only works when \"Configure by Subtask\" is on.");
		return tests;
	}

	if (usesSubId && ! options.subtaskNaming) {
		*error = tr("<subid> only works when \"Name Files by Subtask\" is on.");
		return tests;
	}

	QList<int> counts;

	if (options.subtaskMode)
		counts = options.subtaskCases;
	else
		counts.append(options.caseCount);

	for (int count : counts) {
		if (count <= 0) {
			*error = tr("The number of test points must be positive.");
			return tests;
		}
	}

	if (options.sampleCount < 0) {
		*error = tr("The number of samples cannot be negative.");
		return tests;
	}

	QSet<QString> usedTests;
	QSet<QString> usedSamples;
	int globalId = 0;

	const QString samplePattern = options.sampleNamePattern.trimmed().isEmpty() ? options.namePattern
	                                                                           : options.sampleNamePattern;

	auto buildName = [&](const QString &pattern, int subtask, const QString &testId, bool useSubId) {
		QString name = pattern;
		name.replace(QStringLiteral("<name>"), taskName);
		name.replace(QStringLiteral("<subid>"), useSubId ? QString::number(subtask) : QString());
		name.replace(QStringLiteral("<testid>"), testId);
		return name.trimmed();
	};

	const bool appendNaming = options.writeMode == Options::WriteMode::Append;
	const QString taskPath =
	    options.taskDirectory.isEmpty() ? Settings::dataPath() + taskName
	                                    : QDir::fromNativeSeparators(options.taskDirectory);
	QSet<QString> reservedData;
	QSet<QString> reservedDown;

	// Append mode never replaces existing data: a planned name whose files already exist is
	// written as <name>_1, <name>_2, ... (the n-th appended set of that test point).
	auto appendName = [&](const QString &name, bool sample) {
		if (! appendNaming)
			return name;

		QSet<QString> &reserved = sample ? reservedDown : reservedData;
		const QString directory = taskPath + (sample ? QStringLiteral("/down") : QStringLiteral("/data"));
		const QString outputSuffix = sample ? options.sampleSuffix : options.outputSuffix;
		const auto taken = [&](const QString &candidate) {
			if (reserved.contains(candidate.toLower()))
				return true;

			for (const QString &suffix : {options.inputSuffix, outputSuffix})
				if (QFileInfo::exists(directory + QChar('/') + candidate + suffix))
					return true;

			return false;
		};

		QString result = name;

		for (int index = 1; taken(result); index++)
			result = QStringLiteral("%1_%2").arg(name).arg(index);

		reserved.insert(result.toLower());
		return result;
	};

	for (int group = 0; group < counts.size(); group++) {
		for (int index = 1; index <= counts.at(group); index++) {
			globalId++;
			PlannedTest test;
			test.subtask = options.subtaskMode ? group + 1 : 0;
			test.testId = options.subtaskNaming ? index : globalId;
			test.groupIndex = options.subtaskMode ? group : globalId - 1;
			test.fileName = buildName(options.namePattern, test.subtask,
			                          options.subtaskNaming ? twoDigits(index) : QString::number(globalId),
			                          true);

			if (test.fileName.isEmpty() || test.fileName.contains(QChar('<')) ||
			    test.fileName.contains(QChar('>'))) {
				*error = tr("Unknown placeholder in the file name prefix: %1").arg(options.namePattern);
				return {};
			}

			if (usedTests.contains(test.fileName)) {
				*error = tr("The file name %1 would be used twice; add <testid> to the prefix.")
				             .arg(test.fileName);
				return {};
			}

			usedTests.insert(test.fileName);
			test.fileName = appendName(test.fileName, false);
			tests.append(test);
		}
	}

	for (int index = 1; index <= options.sampleCount; index++) {
		PlannedTest sample;
		sample.subtask = -1;
		sample.testId = index;
		sample.groupIndex = -1;
		sample.sample = true;
		sample.fileName = buildName(samplePattern, -1, QString::number(index), false);

		if (sample.fileName.isEmpty() || sample.fileName.contains(QChar('<')) ||
		    sample.fileName.contains(QChar('>'))) {
			*error = tr("Unknown placeholder in the sample file name prefix: %1").arg(samplePattern);
			return {};
		}

		if (usedSamples.contains(sample.fileName)) {
			*error = tr("The sample file name %1 would be used twice; add <testid> to the prefix.")
			             .arg(sample.fileName);
			return {};
		}

		usedSamples.insert(sample.fileName);
		sample.fileName = appendName(sample.fileName, true);
		tests.append(sample);
	}

	// Regenerating selected test points must write the files the plan already shows.
	if (! options.onlyTests.isEmpty() && ! options.onlyTestNames.isEmpty()) {
		const int count = qMin(options.onlyTests.size(), options.onlyTestNames.size());

		for (int index = 0; index < count; index++) {
			const int planned = options.onlyTests.at(index);
			const QString &name = options.onlyTestNames.at(index);

			if (planned >= 0 && planned < tests.size() && ! name.isEmpty())
				tests[planned].fileName = name;
		}
	}

	return tests;
}

QStringList DataGenerator::unusedFiles(const QString &taskDirectory, const Options &options, const Task *task,
                                       QString *error) {
	const QString taskDir = QDir::fromNativeSeparators(taskDirectory);
	const QString taskName = QFileInfo(taskDir).fileName();
	QString planError;
	const QList<PlannedTest> tests = planTests(options, taskName, &planError);

	// Without a valid plan every planned name would look unused, so nothing is reported.
	if (tests.isEmpty()) {
		if (error)
			*error = planError;

		return {};
	}

	QSet<QString> plannedData;
	QSet<QString> plannedDown;

	for (const PlannedTest &test : std::as_const(tests)) {
		QSet<QString> &names = test.sample ? plannedDown : plannedData;
		names.insert((test.fileName + options.inputSuffix).toLower());
		names.insert((test.fileName + (test.sample ? options.sampleSuffix : options.outputSuffix)).toLower());
	}

	QSet<QString> usedData;

	if (task) {
		const auto insertUsed = [&](const QStringList &stored) {
			for (const QString &path : stored) {
				const QString used = dataFileName(taskName, path);

				if (! used.isEmpty())
					usedData.insert(used.toLower());
			}
		};

		for (const TestCase *testCase : task->getTestCaseList()) {
			if (! testCase)
				continue;

			insertUsed(testCase->getInputFiles());
			insertUsed(testCase->getOutputFiles());
		}
	}

	QSet<QString> keepData = plannedData;
	keepData.unite(usedData);

	QStringList files =
	    suffixedFiles(taskDir + QStringLiteral("/data"), {options.inputSuffix, options.outputSuffix}, keepData);
	files += suffixedFiles(taskDir + QStringLiteral("/down"), {options.inputSuffix, options.sampleSuffix},
	                       plannedDown);
	files.sort();
	return files;
}

DataGenerator::DataGenerator(QObject *parent) : QObject(parent) {}

void DataGenerator::resetCancellation() { cancellationRequested.store(false); }

void DataGenerator::cancel() { cancellationRequested.store(true); }

int DataGenerator::Result::testCount() const {
	int total = 0;

	for (const Group &group : groups)
		total += group.inputs.size();

	return total;
}

void DataGenerator::log(const QString &message) { emit logMessage(message); }

void DataGenerator::setStatus(const QString &message) { emit statusMessage(message); }

void DataGenerator::applyToTask(Task *task, const Result &result, int timeLimit, int memoryLimit, bool append,
                                const QList<TestPoint> &testPoints) {
	if (! task || result.groups.isEmpty())
		return;

	if (! append)
		while (! task->getTestCaseList().isEmpty())
			task->deleteTestCase(task->getTestCaseList().size() - 1);

	const int count = result.groups.size();
	const int totalScore = qMax(100, count);
	const int scorePerCase = totalScore / count;
	const int remainder = totalScore - scorePerCase * count;
	const bool custom = testPoints.size() == count;
	const QString separator = QDir::separator();
	const QString directory = task->getDirectoryName();

	for (int index = 0; index < count; index++) {
		auto *testCase = new TestCase;
		int score = scorePerCase + (index < remainder ? 1 : 0);
		int caseTimeLimit = timeLimit;
		int caseMemoryLimit = memoryLimit;

		if (custom) {
			const TestPoint &testPoint = testPoints.at(index);

			if (testPoint.fullScore > 0)
				score = testPoint.fullScore;

			if (testPoint.timeLimit > 0)
				caseTimeLimit = testPoint.timeLimit;

			if (testPoint.memoryLimit > 0)
				caseMemoryLimit = testPoint.memoryLimit;
		}

		testCase->setFullScore(score);
		testCase->setTimeLimit(caseTimeLimit);
		testCase->setMemoryLimit(caseMemoryLimit);

		const Group &group = result.groups.at(index);

		for (int file = 0; file < group.inputs.size() && file < group.outputs.size(); file++)
			testCase->addSingleCase(directory + separator + QStringLiteral("data") + separator +
			                            group.inputs.at(file),
			                        directory + separator + QStringLiteral("data") + separator +
			                            group.outputs.at(file));

		task->addTestCase(testCase);
	}
}

bool DataGenerator::run(const Options &options, Result *result) {
	*result = Result();
	const auto markCancelled = [&]() {
		result->cancelled = true;
		result->error = tr("Generation cancelled.");
		return false;
	};

	if (cancellationRequested.load())
		return markCancelled();

	const QString taskDir = QDir::fromNativeSeparators(options.taskDirectory);

	if (taskDir.isEmpty()) {
		result->error = tr("No task selected.");
		return false;
	}

	const QString generatorDir = generatorDirectory(taskDir);

	if (! QDir(generatorDir).exists()) {
		ensureGeneratorTemplate(taskDir);
	}

	if (! QDir(generatorDir).exists()) {
		result->error = tr("The generator folder does not exist: %1")
		                    .arg(QDir::toNativeSeparators(generatorDir));
		return false;
	}

	const QString genSource = findSource(generatorDir, QStringLiteral("gen"));
	const QString solSource = findSource(generatorDir, QStringLiteral("sol"));

	if ((! options.noInputFile && genSource.isEmpty()) || (! options.noOutputFile && solSource.isEmpty())) {
		result->error = tr("Put the required gen.cpp (generator) and sol.cpp (model solution) into %1.")
		                    .arg(QDir::toNativeSeparators(generatorDir));
		return false;
	}

	if (! options.noOutputFile) {
		QFile solFile(solSource);

		if (solFile.open(QIODevice::ReadOnly | QIODevice::Text) &&
		    QString::fromUtf8(solFile.readAll()) == solutionTemplate()) {
			result->error = tr("%1 is still the template. Write the model solution first.")
			                    .arg(QFileInfo(solSource).fileName());
			return false;
		}

		if (options.interactionTask &&
		    (options.interactorSource.isEmpty() || !QFileInfo(options.interactorSource).isFile() ||
		     options.interactorName.isEmpty() || options.graderSource.isEmpty() ||
		     !QFileInfo(options.graderSource).isFile())) {
			result->error = tr("Configure the interaction interactor and grader for this task before generating data.");
			return false;
		}

		if (options.interactionTask && options.sampleCount > 0 &&
		    (options.sampleInteractorSource.isEmpty() || !QFileInfo(options.sampleInteractorSource).isFile() ||
		     options.sampleInteractorName.isEmpty() || options.sampleGraderSource.isEmpty() ||
		     !QFileInfo(options.sampleGraderSource).isFile())) {
			result->error = tr("Configure the sample interactor and sample grader for this task before generating samples.");
			return false;
		}
	}

	const QString taskName = QFileInfo(taskDir).fileName();
	const QList<PlannedTest> tests = planTests(options, taskName, &result->error);

	if (tests.isEmpty()) {
		if (result->error.isEmpty())
			result->error = tr("Nothing to generate.");

		return false;
	}

	bool needsSampleGrader = false;
	if (! options.noOutputFile && options.interactionTask && options.sampleCount > 0) {
		const int sampleStart = tests.size() - options.sampleCount;
		needsSampleGrader = options.onlyTests.isEmpty();

		for (int index : options.onlyTests)
			if (index >= sampleStart)
				needsSampleGrader = true;
	}

	const QString dataDir = taskDir + QStringLiteral("/data");
	const QString downDir = taskDir + QStringLiteral("/down");
	const bool fullRun = options.onlyTests.isEmpty();

	if (fullRun && options.writeMode != Options::WriteMode::Overwrite) {
		QSet<QString> clashes;

		for (const PlannedTest &test : tests) {
			const QString directory = test.sample ? downDir : dataDir;
			const QString outputSuffix = test.sample ? options.sampleSuffix : options.outputSuffix;

			for (const QString &suffix : {options.inputSuffix, outputSuffix})
				if (QFileInfo::exists(directory + QChar('/') + test.fileName + suffix))
					clashes.insert(test.fileName + suffix);
		}

		if (! clashes.isEmpty()) {
			QStringList names = clashes.values();
			names.sort();

			result->error = tr("%1 file(s) already exist in data/ or down/ (%2). Turn on \"Overwrite the "
			                   "existing test cases\" to replace them, or change the file name prefix.")
			                    .arg(names.size())
			                    .arg(names.mid(0, 5).join(QStringLiteral(", ")) +
			                         (names.size() > 5 ? QStringLiteral(" …") : QString()));
			return false;
		}
	}

	if (cancellationRequested.load())
		return markCancelled();

	const bool checkWrongs = ! options.wrongSolutions.isEmpty() && ! options.noInputFile &&
	                         ! options.noOutputFile && ! options.interactionTask;

	QStringList wrongSourceBases;
	QList<QString> wrongExecutableBases;

	for (int index = 0; index < options.wrongSolutions.size(); index++) {
		wrongSourceBases.append(QFileInfo(options.wrongSolutions.at(index).sourcePath).completeBaseName());
		wrongExecutableBases.append(QStringLiteral("wrong_%1").arg(index + 1));
	}

	QStringList staleExecutables{QStringLiteral("gen"), QStringLiteral("sol")};
	staleExecutables += wrongExecutableBases;

	for (const QString &name : std::as_const(staleExecutables)) {
		const QString stale = generatorDir + QChar('/') + name + executableSuffix();

		if (QFileInfo::exists(stale))
			QFile::remove(stale);
	}

	const QString legacySandbox = taskDir + QStringLiteral("/sandbox");

	if (QDir(legacySandbox).exists())
		QDir(legacySandbox).removeRecursively();

	QTemporaryDir sandbox(QDir::tempPath() + QStringLiteral("/lemon-data-XXXXXX"));

	if (! sandbox.isValid()) {
		result->error = tr("Cannot create %1.").arg(QDir::toNativeSeparators(QDir::tempPath()));
		return false;
	}

	const QString sandboxDir = sandbox.path();
	const QString interactionBuildDirectory = sandboxDir + QStringLiteral("/interaction");
	const QString sampleBuildDirectory = sandboxDir + QStringLiteral("/interaction-sample");
	const QString interactionRunDirectory = sandboxDir + QStringLiteral("/interaction-run");
	const QString interactionInputName = options.interactionInputFileName.isEmpty()
	                                        ? taskName + QStringLiteral(".in")
	                                        : options.interactionInputFileName;
	const QString interactionOutputName = options.interactionOutputFileName.isEmpty()
	                                         ? taskName + QStringLiteral(".out")
	                                         : options.interactionOutputFileName;

	if (! options.wrongSolutions.isEmpty() && ! checkWrongs)
		log(tr("Wrong solutions are only checked for traditional tasks with input and answer files; "
		       "skipping them."));

	const QStringList generatorExcludes = QStringList() << QStringLiteral("sol") << wrongSourceBases;
	const QStringList solutionExcludes = QStringList() << QStringLiteral("gen") << wrongSourceBases;

	if (! options.noInputFile &&
	    ! compile(options, genSource, QStringLiteral("gen"), generatorExcludes, sandboxDir,
	              cancellationRequested, &result->error))
		return cancellationRequested.load() ? markCancelled() : false;

	QString solutionCompileSource = solSource;
	if (!options.noOutputFile && options.interactionTask) {
		if (!QDir().mkpath(interactionBuildDirectory)) {
			result->error = tr("Cannot create %1.").arg(QDir::toNativeSeparators(interactionBuildDirectory));
			return false;
		}

		const QString solutionCopy =
		    interactionBuildDirectory + QStringLiteral("/sol.") + QFileInfo(solSource).suffix();
		const QString interactorCopy = interactionBuildDirectory + QChar('/') + options.interactorName;
		const QString graderCopy = interactionBuildDirectory + QStringLiteral("/__grader.cpp");
		if (!QFile::copy(solSource, solutionCopy) || !QFile::copy(options.interactorSource, interactorCopy) ||
		    !QFile::copy(options.graderSource, graderCopy)) {
			result->error = tr("Cannot copy the interaction solution, interactor, or grader into the build folder.");
			return false;
		}
		solutionCompileSource = solutionCopy;
	}

	if (!options.noOutputFile &&
	    ! compile(options, solutionCompileSource, QStringLiteral("sol"), solutionExcludes, sandboxDir,
	              cancellationRequested, &result->error))
		return cancellationRequested.load() ? markCancelled() : false;

	QString sampleExecutable;
	if (needsSampleGrader) {
		if (! QDir().mkpath(sampleBuildDirectory)) {
			result->error = tr("Cannot create %1.").arg(QDir::toNativeSeparators(sampleBuildDirectory));
			return false;
		}

		const QString solutionCopy =
		    sampleBuildDirectory + QStringLiteral("/sample_sol.") + QFileInfo(solSource).suffix();
		const QString interactorCopy = sampleBuildDirectory + QChar('/') + options.sampleInteractorName;
		const QString graderCopy = sampleBuildDirectory + QStringLiteral("/__grader.cpp");
		if (! QFile::copy(solSource, solutionCopy) ||
		    ! QFile::copy(options.sampleInteractorSource, interactorCopy) ||
		    ! QFile::copy(options.sampleGraderSource, graderCopy)) {
			result->error = tr("Cannot copy the interaction solution, interactor, or grader into the build folder.");
			return false;
		}

		if (! compile(options, solutionCopy, QStringLiteral("sample_sol"), solutionExcludes, sandboxDir,
		              cancellationRequested, &result->error))
			return cancellationRequested.load() ? markCancelled() : false;

		sampleExecutable = QDir(sandboxDir).absoluteFilePath(QStringLiteral("sample_sol") + executableSuffix());
	}

	QList<QString> wrongExecutables;

	if (checkWrongs) {
		for (int index = 0; index < options.wrongSolutions.size(); index++) {
			const WrongSolution &wrong = options.wrongSolutions.at(index);
			const QString base = wrongExecutableBases.at(index);

			if (! QFileInfo(wrong.sourcePath).isFile()) {
				result->error = tr("The wrong solution %1 does not exist.").arg(wrong.name);
				return false;
			}

			QStringList excludes = QStringList() << QStringLiteral("gen") << QStringLiteral("sol")
			                                     << wrongSourceBases;
			excludes.removeAll(QFileInfo(wrong.sourcePath).completeBaseName());

			if (! compile(options, wrong.sourcePath, base, excludes, sandboxDir, cancellationRequested,
			              &result->error))
				return cancellationRequested.load() ? markCancelled() : false;

			wrongExecutables.append(QDir(sandboxDir).absoluteFilePath(base + executableSuffix()));
		}
	}

	QDir().mkpath(dataDir);
	QDir().mkpath(downDir);

	const QString genExecutable = QDir(sandboxDir).absoluteFilePath(QStringLiteral("gen") + executableSuffix());
	const QString solExecutable = QDir(sandboxDir).absoluteFilePath(QStringLiteral("sol") + executableSuffix());
	const QString solutionOutputPath = QDir(sandboxDir).filePath(QStringLiteral("_tmpout"));
	const QProcessEnvironment environment = mergedEnvironment(options.environment);
	const bool interactionOutput = ! options.noOutputFile && options.interactionTask;
	const QString interactionProducedOutput =
	    options.interactionStandardOutput
	        ? interactionRunDirectory + QChar('/') + QStringLiteral("_tmpout")
	        : interactionRunDirectory + QChar('/') + interactionOutputName;

	QList<Group> groups;
	const int groupTotal = options.subtaskMode ? options.subtaskCases.size() : options.caseCount;

	for (int count = 0; count < groupTotal; count++)
		groups.append(Group());

	for (int index = 0; index < tests.size(); index++) {
		if (! options.onlyTests.isEmpty() && ! options.onlyTests.contains(index))
			continue;

		if (cancellationRequested.load())
			return markCancelled();

		const PlannedTest &test = tests.at(index);
		const QString directory = test.sample ? downDir : dataDir;
		const QString inputName = test.fileName + options.inputSuffix;
		const QString outputName =
		    test.fileName + (test.sample ? options.sampleSuffix : options.outputSuffix);
		const QString progress = tr("%1 / %2").arg(index + 1).arg(tests.size());
		int solutionTimeLimit = options.solutionTimeLimit;
		int solutionMemoryLimit = options.solutionMemoryLimit;

		if (! test.sample && test.groupIndex >= 0 && options.testPoints.size() == groupTotal) {
			const TestPoint &testPoint = options.testPoints.at(test.groupIndex);

			if (testPoint.timeLimit > 0)
				solutionTimeLimit = testPoint.timeLimit;

			if (testPoint.memoryLimit > 0)
				solutionMemoryLimit = testPoint.memoryLimit;
		}

		int stage = InputStage;

		auto fail = [&](const QString &message) {
			result->error = message;
			emit fileFinished(index, stage, false, message);
			return false;
		};
		const auto cancelCurrent = [&]() {
			markCancelled();
			emit fileFinished(index, stage, false, result->error);
			return false;
		};

		if (test.sample) {
			log(tr("Generating sample %1 (test %2) ...").arg(inputName).arg(test.testId));
			setStatus(tr("Generating sample %1 (%2) ...").arg(inputName, progress));
		} else {
			log(tr("Generating %1 (subtask %2, test %3) ...")
			        .arg(inputName)
			        .arg(test.subtask)
			        .arg(test.testId));
			setStatus(tr("Generating %1 (%2) ...").arg(inputName, progress));
		}

		emit fileStarted(index, InputStage);

		const QString inputPath = directory + QChar('/') + inputName;
		const QString outputPath = directory + QChar('/') + outputName;
		QString inputDetail;
		QString outputDetail;
		bool kept = true;

		for (int attempt = 0;; attempt++) {
			if (cancellationRequested.load())
				return cancelCurrent();

			if (attempt > 0) {
				log(tr("Strength below the threshold; generating another set of %1 (attempt %2) ...")
				        .arg(inputName)
				        .arg(attempt + 1));
				setStatus(tr("Generating another set of %1 (%2) ...").arg(inputName, progress));
			}

			stage = InputStage;

			if (options.noInputFile) {
				QFile inputFile(inputPath);
				if (!inputFile.open(QIODevice::WriteOnly))
					return fail(tr("Cannot write %1.").arg(QDir::toNativeSeparators(inputPath)));
				inputFile.close();
				inputDetail = tr("Created empty %1.").arg(inputName);
			} else {
				const ProcessOutcome generator = runProcess(
				    genExecutable,
				    {QString::number(test.subtask), QString::number(test.testId), QString::number(attempt)},
				    sandboxDir, environment, options.runTimeLimit, {}, {}, cancellationRequested);

				if (generator.cancelled || cancellationRequested.load())
					return cancelCurrent();

				if (! generator.started)
					return fail(tr("Cannot start the generator: %1").arg(firstLines(generator.errorOutput)));

				if (! firstLines(generator.errorOutput).isEmpty())
					log(firstLines(generator.errorOutput));

				if (! generator.finished)
					return fail(tr("The generator did not finish in %1 s on %2.")
					                .arg(options.runTimeLimit / 1000)
					                .arg(inputName));

				if (generator.exitCode != 0)
					return fail(tr("The generator exited with code %1 on %2.")
					                .arg(generator.exitCode)
					                .arg(inputName));

				if (generator.output.isEmpty())
					return fail(tr("The generator wrote nothing to stdout on %1.").arg(inputName));

				const QByteArray inputData = toUnixLineEndings(generator.output);
				QFile inputFile(inputPath);
				if (! inputFile.open(QIODevice::WriteOnly) ||
				    inputFile.write(inputData) != static_cast<qint64>(inputData.size()))
					return fail(tr("Cannot write %1.").arg(QDir::toNativeSeparators(inputPath)));

				inputFile.close();
				inputDetail = tr("Wrote %1 (%2 bytes).").arg(inputName).arg(inputData.size());
			}

			emit fileFinished(index, InputStage, true, inputDetail);
			stage = OutputStage;

			if (attempt == 0)
				emit fileStarted(index, OutputStage);

			if (options.noOutputFile) {
				if (cancellationRequested.load())
					return cancelCurrent();

				QFile outputFile(outputPath);
				if (!outputFile.open(QIODevice::WriteOnly))
					return fail(tr("Cannot write %1.").arg(QDir::toNativeSeparators(outputPath)));
				outputFile.close();
				outputDetail = tr("Created empty %1.").arg(outputName);
				break;
			}

		setStatus(tr("Running the model solution on %1 (%2) ...").arg(inputName, progress));

		QElapsedTimer timer;
		timer.start();

		const bool sampleInteraction = interactionOutput && test.sample;
		const bool interactionStdin = sampleInteraction ? true : options.interactionStandardInput;
		const bool interactionStdout = sampleInteraction ? true : options.interactionStandardOutput;
		const QString executable = sampleInteraction ? sampleExecutable : solExecutable;
		const QString producedOutput =
		    interactionOutput ? (sampleInteraction
		                             ? interactionRunDirectory + QChar('/') + QStringLiteral("_tmpout")
		                             : interactionProducedOutput)
		                      : solutionOutputPath;

		if (QFileInfo::exists(producedOutput) && ! QFile::remove(producedOutput))
			return fail(tr("Cannot clear the temporary model output file."));

		if (interactionOutput) {
			if (! QDir().mkpath(interactionRunDirectory))
				return fail(tr("Cannot create %1.").arg(QDir::toNativeSeparators(interactionRunDirectory)));

			if (! sampleInteraction && ! options.interactionStandardInput) {
				const QString target = interactionRunDirectory + QChar('/') + interactionInputName;
				const QString parent = QFileInfo(target).absolutePath();

				if (! QDir().mkpath(parent))
					return fail(tr("Cannot create %1.").arg(QDir::toNativeSeparators(parent)));

				if (QFileInfo::exists(target) && ! QFile::remove(target))
					return fail(tr("Cannot overwrite %1.").arg(QDir::toNativeSeparators(target)));

				if (! QFile::copy(inputPath, target))
					return fail(tr("Cannot write %1.").arg(QDir::toNativeSeparators(target)));
			}
		}

		if (options.disableSolutionTleMleCheck) {
			const QString runDirectory = interactionOutput ? interactionRunDirectory : sandboxDir;
			const bool usesStdin = interactionOutput ? interactionStdin : true;
			const QString stdinFile = usesStdin ? inputPath : QString();
			const QString stdoutFile =
			    interactionOutput ? (interactionStdout ? producedOutput : QProcess::nullDevice())
			                      : solutionOutputPath;
			const ProcessOutcome solution = runProcess(executable, {}, runDirectory, environment,
			                                           options.runTimeLimit, stdinFile, stdoutFile,
			                                           cancellationRequested);

			if (solution.cancelled || cancellationRequested.load())
				return cancelCurrent();

			if (! solution.started)
				return fail(tr("Cannot start the model solution: %1").arg(firstLines(solution.errorOutput)));

			if (! solution.finished)
				return fail(tr("The model solution did not finish in %1 s on %2.")
				                .arg(options.runTimeLimit / 1000)
				                .arg(inputName));

			if (solution.exitCode != 0)
				return fail(tr("The model solution failed on %1: %2")
				                .arg(inputName, tr("Run Time Error (exit code %1)").arg(solution.exitCode)));
		} else {
			const QString runDirectory = interactionOutput ? interactionRunDirectory : sandboxDir;
			ProcessRunnerConfig config;
			config.executableFile = executable;
			config.workingDirectory =
			    QDir::toNativeSeparators(QDir(runDirectory).absolutePath() + QDir::separator());
			config.inputFile = QDir::toNativeSeparators(inputPath);
			config.environment = environment;
			config.timeLimit = solutionTimeLimit;
			config.rawTimeLimit = solutionTimeLimit;
			config.memoryLimit = solutionMemoryLimit;
			config.rawMemoryLimit = solutionMemoryLimit;
			config.extraTimeRatio = options.extraTimeRatio;
			config.requireReturnZero = true;
			config.standardInputCheck = interactionOutput ? interactionStdin : true;
			config.standardOutputCheck = interactionOutput ? interactionStdout : true;
			config.inputFileName = interactionOutput ? interactionInputName : QString();
			config.outputFileName = interactionOutput ? interactionOutputName : QString();

			auto solution = ProcessRunner::create(config, cancellationRequested)->run();

			if (cancellationRequested.load())
				return cancelCurrent();
			if (solution.result == CorrectAnswer && solution.timeUsed > solutionTimeLimit)
				solution.result = TimeLimitExceeded;

			if (solution.result != CorrectAnswer) {
				QString verdict;
				QString foreground;
				QString background;
				Settings::setTextAndColor(solution.result, verdict, foreground, background);
				if (verdict.isEmpty())
					verdict = QString::number(static_cast<int>(solution.result));
				if (! solution.message.trimmed().isEmpty())
					verdict += QChar('\n') + solution.message.trimmed();
				return fail(tr("The model solution failed on %1: %2").arg(inputName, verdict));
			}
		}

		if (interactionOutput && ! QFileInfo::exists(producedOutput)) {
			if (sampleInteraction)
				return fail(tr("The sample interactor did not produce an output on %1.").arg(inputName));

			return fail(tr("The interaction grader did not write %1 on %2.")
			                .arg(interactionOutputName, inputName));
		}

		if (QFileInfo::exists(outputPath) && ! QFile::remove(outputPath))
			return fail(tr("Cannot overwrite %1.").arg(QDir::toNativeSeparators(outputPath)));

		if (! QFile::rename(producedOutput, outputPath) &&
		    ! QFile::copy(producedOutput, outputPath))
			return fail(tr("Cannot write %1.").arg(QDir::toNativeSeparators(outputPath)));

		if (! rewriteWithUnixLineEndings(outputPath))
			return fail(tr("Cannot write %1.").arg(QDir::toNativeSeparators(outputPath)));

		log(tr("Answer written: %1 (%2 ms)").arg(outputName).arg(timer.elapsed()));
		setStatus(tr("Answer written: %1 (%2)").arg(outputName, progress));

		outputDetail = tr("Wrote %1 (%2 ms).").arg(outputName).arg(timer.elapsed());

		if (checkWrongs && ! test.sample) {
			const QString key = testKey(QStringLiteral("data"), test.fileName);
			int strength = 0;
			int total = 0;
			QStringList lines;

			if (! checkWrongSolutions(options, wrongExecutables, key, inputPath, outputPath, sandboxDir,
			                          environment, solutionTimeLimit, solutionMemoryLimit, &strength, &total,
			                          &lines))
				return cancelCurrent();

			const int threshold = options.wrongThreshold > 0 ? qMin(options.wrongThreshold, total) : total;
			kept = total == 0 || strength >= threshold;

			for (const QString &line : std::as_const(lines))
				log(line);

			if (! lines.isEmpty())
				outputDetail += QChar('\n') + lines.join(QChar('\n'));

			if (! kept) {
				const QString message = tr("Test point strength %1 / %2, below the threshold %3.")
				                            .arg(strength)
				                            .arg(total)
				                            .arg(threshold);
				log(message);
				outputDetail += QChar('\n') + message;

				QFile::remove(inputPath);
				QFile::remove(outputPath);

				if (options.attemptLimit > 0 && attempt + 1 >= options.attemptLimit) {
					result->weakTests.append(outputName);
					break;
				}

				continue;
			}
		}

		break;
	}

	if (! kept) {
		const QString message =
		    tr("The strength stayed below the threshold for %1 attempt(s).").arg(options.attemptLimit);
		emit fileFinished(index, InputStage, false, message);
		emit fileFinished(index, OutputStage, false, outputDetail + QChar('\n') + message);
		continue;
	}

	emit fileFinished(index, OutputStage, true, outputDetail);

	if (test.sample) {
		result->sampleAnswers.append(outputName);
		continue;
	}

	groups[test.groupIndex].inputs.append(inputName);
	groups[test.groupIndex].outputs.append(outputName);
	}

	for (const Group &group : std::as_const(groups))
		if (! group.inputs.isEmpty())
			result->groups.append(group);

	if (! result->weakTests.isEmpty()) {
		result->error = tr("%1 test point(s) are below the strength threshold and were removed: %2")
		                    .arg(result->weakTests.size())
		                    .arg(result->weakTests.mid(0, 5).join(QStringLiteral(", ")) +
		                         (result->weakTests.size() > 5 ? QStringLiteral(" …") : QString()));
		log(result->error);
		setStatus(result->error);
		return false;
	}

	if (result->groups.isEmpty() && options.onlyTests.isEmpty()) {
		result->error = tr("No test case was generated.");
		return false;
	}

	if (options.onlyTests.isEmpty()) {
		log(tr("Generated %1 test case(s) and %2 sample(s).")
		        .arg(result->testCount())
		        .arg(result->sampleAnswers.size()));
		setStatus(tr("Generated %1 test case(s) and %2 sample(s).")
		              .arg(result->testCount())
		              .arg(result->sampleAnswers.size()));
	}

	touchFiles(dataDir);
	touchFiles(downDir);

	result->ok = true;
	return true;
}

bool DataGenerator::checkWrongSolutions(const Options &options, const QList<QString> &executables,
                                        const QString &key, const QString &inputPath, const QString &answerPath,
                                        const QString &sandboxDir, const QProcessEnvironment &environment,
                                        int timeLimit, int memoryLimit, int *strength, int *total,
                                        QStringList *details) {
	*strength = 0;
	*total = 0;
	details->clear();

	const QString temporaryOutput = QDir(sandboxDir).filePath(QStringLiteral("_tmpout"));

	for (int index = 0; index < executables.size() && index < options.wrongSolutions.size(); index++) {
		if (cancellationRequested.load())
			return false;

		const WrongSolution &wrong = options.wrongSolutions.at(index);
		*total += wrong.weight;
		setStatus(tr("Checking wrong solution %1 ...").arg(wrong.name));

		if (QFileInfo::exists(temporaryOutput) && ! QFile::remove(temporaryOutput)) {
			details->append(tr("%1: cannot clear the temporary output file.").arg(wrong.name));
			continue;
		}

		ProcessRunnerConfig config;
		config.executableFile = executables.at(index);
		config.workingDirectory = QDir::toNativeSeparators(QDir(sandboxDir).absolutePath() + QDir::separator());
		config.inputFile = QDir::toNativeSeparators(inputPath);
		config.environment = environment;
		config.timeLimit = timeLimit;
		config.rawTimeLimit = timeLimit;
		config.memoryLimit = memoryLimit;
		config.rawMemoryLimit = memoryLimit;
		config.extraTimeRatio = options.extraTimeRatio;
		config.requireReturnZero = true;
		config.standardInputCheck = true;
		config.standardOutputCheck = true;

		const ProcessRunnerResult outcome = ProcessRunner::create(config, cancellationRequested)->run();

		if (cancellationRequested.load())
			return false;

		int verdict = WrongSolution::RuntimeError;

		switch (outcome.result) {
			case CorrectAnswer:
				if (outcome.timeUsed > timeLimit) {
					verdict = WrongSolution::TimeLimitExceeded;
				} else if (answersMatch(answerPath, temporaryOutput)) {
					verdict = WrongSolution::Accepted;
				} else {
					verdict = WrongSolution::WrongAnswer;
				}

				break;
			case TimeLimitExceeded:
				verdict = WrongSolution::TimeLimitExceeded;
				break;
			case MemoryLimitExceeded:
				verdict = WrongSolution::MemoryLimitExceeded;
				break;
			default:
				verdict = WrongSolution::RuntimeError;
				break;
		}

		const bool matched = (wrong.requirementFor(key) & (1 << verdict)) != 0;

		if (matched)
			*strength += wrong.weight;

		details->append(tr("%1: %2 (+%3)").arg(wrong.name, wrongVerdictName(verdict)).arg(matched ? wrong.weight : 0));
	}

	return true;
}

bool DataGenerator::compile(const Options &options, const QString &sourceFile, const QString &baseName,
                            const QStringList &otherBaseNames, const QString &sandbox,
                            const std::atomic<bool> &stopFlag, QString *error) {
	const QFileInfo sourceInfo(sourceFile);
	const QString directory = sourceInfo.absolutePath();
	const QString built = directory + QChar('/') + baseName + executableSuffix();
	const QString executable = sandbox + QChar('/') + baseName + executableSuffix();
	const QString cacheDirectory = compileCacheDirectory(options.taskDirectory);

	QStringList excluded = otherBaseNames;
	excluded.append(sourceInfo.completeBaseName());
	const QStringList extras = extraSources(directory, baseName, excluded);
	const QString fingerprint = compileFingerprint(options, sourceFile, extras);

	// Reuse a previous build of the same sources compiled with the same toolchain and arguments.
	if (reuseCachedBuild(cacheDirectory, baseName, fingerprint, executable)) {
		log(tr("Reusing the cached %1 (sources unchanged).").arg(sourceInfo.fileName()));
		return true;
	}

	if (options.compilerLocation.isEmpty()) {
		*error = tr("No C++ compiler is configured. Add one in Settings → Compilers first.");
		return false;
	}

	QStringList arguments;
	bool extrasAdded = false;

	for (QString argument : splitArguments(options.compilerArguments)) {
		if (argument.contains(QStringLiteral("%s.*"))) {
			argument.replace(QStringLiteral("%s.*"), sourceInfo.fileName());
			arguments.append(argument);

			// Every extra source has to be its own compiler argument, otherwise the compiler
			// sees "gen.cpp helper.cpp" as a single (missing) file name.
			if (! extrasAdded) {
				arguments.append(extras);
				extrasAdded = true;
			}
		} else {
			argument.replace(QStringLiteral("%s"), baseName);
			arguments.append(argument);
		}
	}

	log(tr("Compiling %1 ...").arg(sourceInfo.fileName()));
	setStatus(tr("Compiling %1 ...").arg(sourceInfo.fileName()));
	const ProcessOutcome outcome = runProcess(options.compilerLocation, arguments, directory,
	                                          mergedEnvironment(options.environment), options.compileTimeLimit,
	                                          {}, {}, stopFlag);

	if (outcome.cancelled) {
		*error = tr("Generation cancelled.");
		return false;
	}

	if (! outcome.started) {
		*error = tr("Cannot start the compiler: %1").arg(firstLines(outcome.errorOutput));
		return false;
	}

	if (! outcome.finished) {
		*error = tr("Compiling %1 took longer than %2 s.")
		             .arg(sourceInfo.fileName())
		             .arg(options.compileTimeLimit / 1000);
		return false;
	}

	if (outcome.exitCode != 0 || ! QFileInfo::exists(built)) {
		const QString output =
		    ! firstLines(outcome.errorOutput).isEmpty() ? firstLines(outcome.errorOutput) : firstLines(outcome.output);
		*error = tr("Compiling %1 failed: %2")
		             .arg(sourceInfo.fileName(),
		                  ! output.isEmpty() ? output : tr("exit code %1").arg(outcome.exitCode));
		return false;
	}

	QFile::remove(executable);

	if (! QFile::rename(built, executable)) {
		if (! QFile::copy(built, executable)) {
			*error = tr("Cannot move %1 into %2.")
			             .arg(QDir::toNativeSeparators(built), QDir::toNativeSeparators(sandbox));
			return false;
		}

		QFile::remove(built);
	}

	storeCachedBuild(cacheDirectory, baseName, executable, fingerprint);
	return true;
}
