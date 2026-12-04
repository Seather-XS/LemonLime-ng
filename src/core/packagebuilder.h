/*
 * SPDX-FileCopyrightText: 2026 Project LemonLime
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QObject>
#include <QPair>
#include <QString>

#include <functional>

class Contest;
class Contestant;

class PackageBuilder : public QObject {
	Q_OBJECT

  public:
	enum Kind { ContestantPackage = 0, TestDataPackage = 1, AnswersPackage = 2, LuoguPackage = 3 };

	struct Item {
		QString archivePath;
		QString sourcePath;
		// When non-null, this content is packed instead of reading sourcePath from disk.
		QByteArray data;
		bool isDirectory{false};
	};

	struct NestedArchive {
		QString name;
		QList<Item> items;
		QString password;
	};

	struct Plan {
		QList<Item> items;
		QList<NestedArchive> archives;
	};

	explicit PackageBuilder(QObject *parent = nullptr);

	static QStringList kindNames();
	static Kind kindAt(int index);

	void setKind(Kind);
	Kind kind() const { return packageKind; }

	void setDayFile(const QString &);
	void setDayDirectory(const QString &);
	void setContest(Contest *);
	void setOutputFile(const QString &);

	void setWrapInFolder(bool);
	bool wrapInFolder() const { return wrap; }
	void setNestedZip(bool);
	bool nestedZip() const { return nested; }
	void setRegionSubfolders(bool);
	bool regionSubfolders() const { return regionFolders; }
	void setAnswersFolder(bool);
	bool answersFolder() const { return answersDir; }
	void setRegionPasswords(const QHash<QString, QString> &);
	QHash<QString, QString> regionPasswords() const { return regionPasswd; }
	QStringList regionNames() const;
	bool hasRegionlessContestants() const;
	void setOneFolderPerTask(bool);
	bool oneFolderPerTask() const { return perTask; }
	void setKeepStructure(bool);
	bool keepStructure() const { return structure; }
	void setIncludeSamples(bool);
	bool includeSamples() const { return samples; }
	void setStatementFiles(const QStringList &);
	QStringList statementFiles() const;

	void setLuoguSampleFolder(bool);
	bool luoguSampleFolder() const { return luoguSampleDir; }
	void setLuoguStatement(bool);
	bool luoguStatement() const { return luoguStmt; }

	enum EncryptionMethod {
		Aes256Encryption,
		ZipCryptoEncryption,
	};
	void setEncryptionMethod(EncryptionMethod);
	EncryptionMethod encryptionMethod() const { return encryption; }
	QString innerArchiveName() const;
	bool hasDuplicateTaskFiles();
	void setPassword(const QString &);
	QString password() const { return pass; }

	QString dayName() const;
	QString dayRoot() const;
	QString fileState() const;

	QString defaultOutputFile() const;
	QString luoguOutputDir() const;

	Plan collectItems();

	bool build();

	void clearCache();

	QString lastError() const { return error; }

  signals:
	void logMessage(const QString &);
	// done/total count archive entries; current is the archive path being written.
	void progressChanged(int done, int total, const QString &current);

  private:
	bool collectContestantPackage(QList<Item> &items);
	bool collectTestDataPackage(QList<Item> &items);
	bool collectAnswersPackage(Plan &plan);
	bool collectLuoguPackage(Plan &plan);
	bool buildLuogu();
	bool writeLuoguArchive(const QString &target, const QList<Item> &items,
	                       const std::function<void(const QString &)> &onItem = {});
	void startProgress(int total);
	void advanceProgress(const QString &current);
	QList<QPair<QString, QString>> collectDownFiles(const QString &taskName);
	QList<QPair<QString, QString>> collectTestDataFiles(const class Task *task, bool quiet);
	QList<QPair<QString, QString>> graderFilesForTask(const class Task *task, bool quiet);
	static QString taskConfigKey(const class Task *task);
	void syncCachedState();

	Kind packageKind{ContestantPackage};
	QString dayFile;
	QString dayDir;
	QString output;
	Contest *contest{nullptr};
	bool wrap{false};
	bool nested{false};
	bool regionFolders{true};
	bool answersDir{false};
	bool perTask{true};
	bool structure{true};
	bool samples{false};
	QStringList statements;
	bool luoguSampleDir{false};
	bool luoguStmt{false};
	EncryptionMethod encryption{Aes256Encryption};
	QString pass;
	QHash<QString, QString> regionPasswd;
	QString error;
	int progressDone{0};
	int progressTotal{0};

	QString cachedFileState;
	QHash<QString, Plan> planCache;
	QHash<QString, bool> duplicatesCache;
	QHash<QString, QList<QPair<QString, QString>>> taskFileCache;

	QString inputKey() const;
};
