/*
 * SPDX-FileCopyrightText: 2026 Project LemonLime
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 */

#include "daystorage.h"

#include "core/contest.h"
#include "core/task.h"

#include <QByteArrayView>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QSaveFile>

namespace {
	void setError(QString *error, const QString &message) {
		if (error)
			*error = message;
	}

	bool safeTaskName(const QString &name) {
		return ! name.isEmpty() && ! name.contains(QLatin1Char('/')) &&
		       ! name.contains(QLatin1Char('\\'));
	}

	bool safeReference(const QString &reference) {
		const QString clean = QDir::cleanPath(QDir::fromNativeSeparators(reference));
		return ! clean.isEmpty() && ! QDir::isAbsolutePath(clean) && clean != QStringLiteral("..") &&
		       ! clean.startsWith(QStringLiteral("../")) &&
		       ! clean.contains(QStringLiteral("/../")) &&
		       clean.startsWith(QStringLiteral("problem/"));
	}

	bool writeDataFile(const QString &path, const QByteArray &data, QString *error) {
		const QFileInfo info(path);

		if (! QDir().mkpath(info.absolutePath())) {
			setError(error, QStringLiteral("Cannot create directory %1").arg(info.absolutePath()));
			return false;
		}

		QSaveFile file(path);

		if (! file.open(QIODevice::WriteOnly)) {
			setError(error, QStringLiteral("Cannot open %1").arg(path));
			return false;
		}

		if (file.write(data) != data.size()) {
			setError(error, QStringLiteral("Cannot write %1").arg(path));
			file.cancelWriting();
			return false;
		}

		if (! file.commit()) {
			setError(error, QStringLiteral("Cannot commit %1").arg(path));
			return false;
		}

		return true;
	}

	void removePath(const QString &path) {
		QDir dir(path);

		if (! dir.exists())
			return;

		for (const QFileInfo &entry :
		     dir.entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden)) {
			if (entry.isDir() && ! entry.isSymLink())
				removePath(entry.absoluteFilePath());
			else
				QFile::remove(entry.absoluteFilePath());
		}

		dir.rmpath(dir.absolutePath());
	}

	void copyDirectory(const QString &source, const QString &target) {
		const QDir sourceDir(source);

		if (! sourceDir.exists())
			return;

		QDir().mkpath(target);

		for (const QFileInfo &entry :
		     sourceDir.entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden)) {
			const QString destination = QDir(target).absoluteFilePath(entry.fileName());

			if (entry.isDir() && ! entry.isSymLink())
				copyDirectory(entry.absoluteFilePath(), destination);
			else if (! QFile::exists(destination))
				QFile::copy(entry.absoluteFilePath(), destination);
		}
	}

	void migrateLegacyLayout(const QString &root) {
		const QString oldData = QDir(root).absoluteFilePath(QStringLiteral("data"));
		const QString problem = QDir(root).absoluteFilePath(QStringLiteral("problem"));

		if (QDir(oldData).exists()) {
			QDir().mkpath(problem);

			for (const QFileInfo &entry :
			     QDir(oldData).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden)) {
				if (entry.isDir() && ! entry.isSymLink()) {
					const QString target =
					    QDir(problem).absoluteFilePath(entry.fileName() + QStringLiteral("/data"));
					copyDirectory(entry.absoluteFilePath(), target);
				} else {
					const QString target = QDir(problem).absoluteFilePath(entry.fileName());

					if (! QFile::exists(target))
						QFile::copy(entry.absoluteFilePath(), target);
				}
			}

			removePath(oldData);
		}

		const QString oldSource = QDir(root).absoluteFilePath(QStringLiteral("source"));
		const QString answers = QDir(root).absoluteFilePath(QStringLiteral("answers"));

		if (! QDir(oldSource).exists())
			return;

		if (! QDir(answers).exists())
			QDir().rename(oldSource, answers);
		else {
			copyDirectory(oldSource, answers);
			removePath(oldSource);
		}
	}

	bool readJsonFile(const QString &path, QJsonObject *object, QString *error) {
		QFile file(path);

		if (! file.open(QIODevice::ReadOnly)) {
			setError(error, QStringLiteral("Cannot open %1").arg(path));
			return false;
		}

		QJsonParseError parseError;
		const QJsonObject parsed =
		    QJsonDocument::fromJson(file.readAll(), &parseError).object();

		if (parseError.error != QJsonParseError::NoError) {
			setError(error, QStringLiteral("Cannot parse %1: %2").arg(path, parseError.errorString()));
			return false;
		}

		*object = parsed;
		return true;
	}

	bool readLegacyBinary(const QByteArray &contents, Contest *contest, QString *error) {
		QDataStream stream(contents);
		unsigned checkNumber = 0;
		stream >> checkNumber;

		if (checkNumber != unsigned(MagicNumber)) {
			setError(error, QStringLiteral("Broken legacy contest file"));
			return false;
		}

		quint16 checksum = 0;
		int length = 0;
		stream >> checksum >> length;

		if (length < 0) {
			setError(error, QStringLiteral("Broken legacy contest file"));
			return false;
		}

		QByteArray raw(length, Qt::Uninitialized);

		if (stream.readRawData(raw.data(), length) != length) {
			setError(error, QStringLiteral("Broken legacy contest file"));
			return false;
		}

		if (qChecksum(QByteArrayView(raw.constData(), static_cast<qsizetype>(raw.size()))) != checksum) {
			setError(error, QStringLiteral("Broken legacy contest file"));
			return false;
		}

		const QByteArray uncompressed = qUncompress(raw);

		if (uncompressed.isEmpty()) {
			setError(error, QStringLiteral("Broken legacy contest file"));
			return false;
		}

		QDataStream input(uncompressed);
		contest->readFromStream(input);
		return true;
	}
} // namespace

bool DayStorage::isDayConfig(const QJsonObject &object) {
	return object.value(QStringLiteral("format")).toString() == QStringLiteral("day") &&
	       object.value(QStringLiteral("version")).toString() == QStringLiteral("1.0");
}

bool DayStorage::load(const QString &path, Contest *contest, QString *error, bool *migrated) {
	if (migrated)
		*migrated = false;

	if (! contest) {
		setError(error, QStringLiteral("No contest object"));
		return false;
	}

	QFile file(path);

	if (! file.open(QIODevice::ReadOnly)) {
		setError(error, QStringLiteral("Cannot open %1").arg(path));
		return false;
	}

	QByteArray contents = file.readAll();
	file.close();

	if (contents.startsWith(QByteArrayLiteral("\xEF\xBB\xBF")))
		contents.remove(0, 3);

	char first = '\0';
	const QByteArray trimmed = contents.trimmed();

	if (! trimmed.isEmpty())
		first = trimmed.at(0);

	if (first == '[' || first == '{') {
		QJsonParseError parseError;
		const QJsonObject object = QJsonDocument::fromJson(contents, &parseError).object();

		if (parseError.error != QJsonParseError::NoError) {
			setError(error, QStringLiteral("Cannot parse %1: %2").arg(path, parseError.errorString()));
			return false;
		}

		if (object.contains(QStringLiteral("days")) &&
		    object.value(QStringLiteral("days")).isArray()) {
			setError(error, QStringLiteral("A project file cannot be loaded as a contest day"));
			return false;
		}

		if (isDayConfig(object)) {
			if (contest->readDayFromJson(object) == -1) {
				setError(error, QStringLiteral("Broken contest day file %1").arg(path));
				return false;
			}

			const QDir root(QFileInfo(path).absolutePath());

			for (const QString &reference : contest->getTaskReferences()) {
				if (! safeReference(reference)) {
					setError(error, QStringLiteral("Unsafe task reference %1").arg(reference));
					return false;
				}

				QJsonObject taskObject;

				if (! readJsonFile(root.absoluteFilePath(reference), &taskObject, error))
					return false;

				auto *task = new Task();

				if (task->readFromJson(taskObject) == -1) {
					delete task;
					setError(error, QStringLiteral("Broken task configuration %1").arg(reference));
					return false;
				}

				contest->addTask(task);
			}

			QJsonObject status;

			if (! readJsonFile(root.absoluteFilePath(QStringLiteral("answers/status.json")), &status,
			                   error))
				return false;

			if (contest->readStatusFromJson(status) == -1) {
				setError(error, QStringLiteral("Broken contest status"));
				return false;
			}

			return true;
		}

		if (contest->readFromJson(object) == -1) {
			setError(error, QStringLiteral("Broken legacy contest file %1").arg(path));
			return false;
		}
	} else if (! readLegacyBinary(contents, contest, error)) {
		return false;
	}

	if (! save(path, contest, error))
		return false;

	migrateLegacyLayout(QFileInfo(path).absolutePath());

	if (migrated)
		*migrated = true;

	return true;
}

bool DayStorage::save(const QString &path, Contest *contest, QString *error) {
	if (! contest) {
		setError(error, QStringLiteral("No contest object"));
		return false;
	}

	const QDir root(QFileInfo(path).absolutePath());

	for (Task *task : contest->getTaskList()) {
		const QString name = task->getDirectoryName();

		if (! safeTaskName(name)) {
			setError(error, QStringLiteral("Unsafe task directory name %1").arg(name));
			return false;
		}

		QJsonObject taskObject;
		task->writeToJson(taskObject);
		const QString taskPath =
		    root.absoluteFilePath(QStringLiteral("problem/%1/%1.conf").arg(name));

		if (! writeDataFile(taskPath,
		                    QJsonDocument(taskObject).toJson(QJsonDocument::Indented), error))
			return false;
	}

	QJsonObject status;
	contest->writeStatusToJson(status);

	if (! writeDataFile(root.absoluteFilePath(QStringLiteral("answers/status.json")),
	                    QJsonDocument(status).toJson(QJsonDocument::Indented), error))
		return false;

	QJsonObject day;
	contest->writeDayToJson(day);

	if (! writeDataFile(path, QJsonDocument(day).toJson(QJsonDocument::Indented), error))
		return false;

	return true;
}
