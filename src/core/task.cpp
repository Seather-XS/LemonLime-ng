/*
 * SPDX-FileCopyrightText: 2011-2018 Project Lemon, Zhipeng Jia
 * SPDX-FileCopyrightText: 2018-2019 Project LemonPlus, Dust1404
 * SPDX-FileCopyrightText: 2019-2022 Project LemonLime
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 */

#include "task.h"

#include "base/LemonUtils.hpp"
#include "base/compiler.h"
#include "base/settings.h"
#include "core/testcase.h"
#include <utility>

#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QTextStream>

namespace {
	QString identifier(const QString &text) {
		QString result;

		for (const QChar &character : text) {
			if (character.isLetterOrNumber())
				result.append(character);
			else
				result.append(QLatin1Char('_'));
		}

		return result;
	}

	QString randomToken() {
		const QString characters = QStringLiteral("0123456789abcdefghijklmnopqrstuvwxyz");
		QString token;

		for (int i = 0; i < 32; i++)
			token.append(characters.at(QRandomGenerator::global()->bounded(characters.size())));

		return token;
	}

	bool writeTextFile(const QString &path, const QString &text) {
		QFile file(path);

		if (! file.open(QIODevice::WriteOnly | QIODevice::Text))
			return false;

		QTextStream stream(&file);
		stream << text;
		return stream.status() == QTextStream::Ok;
	}
} // namespace

Task::Task(QObject *parent, TaskType taskType, ComparisonMode comparisonMode, QString diffArguments,
           int realPrecision, bool standardInputCheck, bool standardOutputCheck, bool subFolderCheck)
    : QObject(parent), taskType(taskType), comparisonMode(comparisonMode),
      diffArguments(std::move(diffArguments)), realPrecision(realPrecision),
      standardInputCheck(standardInputCheck), standardOutputCheck(standardOutputCheck),
      subFolderCheck(subFolderCheck) {}

auto Task::getTestCaseList() const -> const QList<TestCase *> & { return testCaseList; }

auto Task::getProblemTitle() const -> const QString & { return problemTitle; }

auto Task::getDirectoryName() const -> QString {
	return sourceFileName.isEmpty() ? problemTitle : sourceFileName;
}

auto Task::getSubFolderCheck() const -> bool { return subFolderCheck; }

auto Task::getSourceFileName() const -> const QString & { return sourceFileName; }

auto Task::getInputFileName() const -> const QString & { return inputFileName; }

auto Task::getOutputFileName() const -> const QString & { return outputFileName; }

auto Task::getStandardInputCheck() const -> bool { return standardInputCheck; }

auto Task::getStandardOutputCheck() const -> bool { return standardOutputCheck; }

auto Task::getTaskType() const -> Task::TaskType { return taskType; }

auto Task::getComparisonMode() const -> Task::ComparisonMode { return comparisonMode; }

auto Task::getDiffArguments() const -> const QString & { return diffArguments; }

auto Task::getRealPrecision() const -> int { return realPrecision; }

auto Task::getSpecialJudge() const -> const QString & { return specialJudge; }

auto Task::getInteractor() const -> const QString & { return interactor; }

auto Task::getInteractorName() const -> const QString & { return interactorName; }

auto Task::getGrader() const -> const QString & { return grader; }

auto Task::getCompilerConfiguration(const QString &compilerName) const -> QString {
	return compilerConfiguration.value(compilerName);
}

auto Task::getAnswerFileExtension() const -> const QString & { return answerFileExtension; }

auto Task::getSourceFilesPath() const -> const QStringList & { return sourceFilesPath; }

auto Task::getSourceFilesName() const -> const QStringList & { return sourceFilesName; }

auto Task::getGraderFilesPath() const -> const QStringList & { return graderFilesPath; }

auto Task::getGraderFilesName() const -> const QStringList & { return graderFilesName; }

void Task::setProblemTitle(const QString &title) {
	bool changed = problemTitle != title;
	problemTitle = title;

	if (changed)
		emit problemTitleChanged(title);
}

void Task::setSubFolderCheck(bool check) { subFolderCheck = check; }

void Task::setSourceFileName(const QString &fileName) { sourceFileName = fileName; }

void Task::setInputFileName(const QString &fileName) { inputFileName = fileName; }

void Task::setOutputFileName(const QString &fileName) { outputFileName = fileName; }

void Task::setStandardInputCheck(bool check) { standardInputCheck = check; }

void Task::setStandardOutputCheck(bool check) { standardOutputCheck = check; }

void Task::setTaskType(Task::TaskType type) { taskType = type; }

void Task::setComparisonMode(Task::ComparisonMode mode) { comparisonMode = mode; }

void Task::setDiffArguments(const QString &argumentsList) { diffArguments = argumentsList; }

void Task::setRealPrecision(int precision) { realPrecision = precision; }

void Task::setSpecialJudge(const QString &fileName) { specialJudge = fileName; }

void Task::setInteractor(const QString &fileName) { interactor = fileName; }

void Task::setInteractorName(const QString &fileName) { interactorName = fileName; }

void Task::setGrader(const QString &fileName) { grader = fileName; }

void Task::setCompilerConfiguration(const QString &compiler, const QString &configuration) {
	compilerConfiguration.insert(compiler, configuration);
}

void Task::setAnswerFileExtension(const QString &extension) { answerFileExtension = extension; }

void Task::setSourceFilesPath(const QStringList &pathList) { sourceFilesPath = pathList; }

void Task::setSourceFilesName(const QStringList &nameList) { sourceFilesName = nameList; }

void Task::setGraderFilesPath(const QStringList &pathList) { graderFilesPath = pathList; }

void Task::setGraderFilesName(const QStringList &nameList) { graderFilesName = nameList; }

void Task::appendSourceFiles(const QString &path, const QString &name) {
	sourceFilesPath.append(path);
	sourceFilesName.append(name);
}

void Task::appendGraderFiles(const QString &path, const QString &name) {
	graderFilesPath.append(path);
	graderFilesName.append(name);
}

void Task::removeSourceFilesAt(int num) {
	if (num < sourceFilesPath.length()) {
		sourceFilesPath.removeAt(num);
		sourceFilesName.removeAt(num);
	}
}

void Task::removeGraderFilesAt(int num) {
	if (num < graderFilesPath.length()) {
		graderFilesPath.removeAt(num);
		graderFilesName.removeAt(num);
	}
}

void Task::addTestCase(TestCase *testCase) {
	testCase->setIndex(testCaseList.size() + 1);
	testCaseList.append(testCase);
}

void Task::addTestCase(TestCase *testCase, int loc) { testCaseList.insert(loc, testCase); }

auto Task::getTestCase(int index) const -> TestCase * {
	if (0 <= index && index < testCaseList.size()) {
		return testCaseList[index];
	}

	return nullptr;
}

void Task::deleteTestCase(int index) {
	if (0 <= index && index < testCaseList.size()) {
		for (int i = index; i < testCaseList.size(); ++i)
			testCaseList[i]->clearDependenceSubtask();

		delete testCaseList[index];
		testCaseList.removeAt(index);
	}
}

void Task::swapTestCase(int a, int b) {
	if (a < 0 || a >= testCaseList.size())
		return;

	if (b < 0 || b >= testCaseList.size())
		return;

	qSwap(testCaseList[a], testCaseList[b]);
}

void Task::copyTo(Task *to) {
	QJsonObject obj;
	writeToJson(obj);
	to->readFromJson(obj);
}

void Task::prepareInteraction() {
	const QString base = getDirectoryName();

	if (base.isEmpty())
		return;

	const QString sep = QDir::separator();
	const QString gradersAbs = Settings::dataPath() + base + sep + QStringLiteral("graders");
	QDir().mkpath(gradersAbs);

	const QString headerName = base + QStringLiteral(".h");
	const QString graderName = base + QStringLiteral("_grader.cpp");

	const QString headerPath = gradersAbs + sep + headerName;
	const QString graderPath = gradersAbs + sep + graderName;
	const QString functionName = identifier(base).toLower();
	const QString macroName = identifier(base).toUpper() + QStringLiteral("_H");
	const QString secret1 = randomToken();
	const QString secret2 = randomToken();
	const QString secret3 = randomToken();
	const QString namespaceName = identifier(base).toUpper() + QLatin1Char('_') + secret1;

	const QString header =
	    QStringLiteral("#ifndef %1\n"
	                   "#define %1\n\n"
	                   "void init(int c, int t);\n"
	                   "long long %2(long long x, long long y);\n\n"
	                   "#endif // %1\n")
	        .arg(macroName, functionName);

	const QString graderText =
	    QStringLiteral("#include <bits/stdc++.h>\n"
	                   "#include \"%1\"\n\n"
	                   "namespace %2 {\n"
	                   "    const std::string secret_out = %3;\n"
	                   "    const std::string secret_wa = %4;\n"
	                   "    std::ifstream fin(\"%5.in\");\n"
	                   "    std::ofstream fout(\"%5.out\");\n\n"
	                   "    void wrong() {\n"
	                   "        fout << secret_wa << '\\n';\n"
	                   "        exit(0);\n"
	                   "    }\n\n"
	                   "    int main() {\n"
	                   "        fout << secret_out << '\\n';\n\n"
	                   "        //TODO\n\n"
	                   "        fout << secret_out << '\\n';\n"
	                   "        return 0;\n"
	                   "    }\n"
	                   "}\n\n"
	                   "signed main() {\n"
	                   "    return %2::main();\n"
	                   "}\n")
	        .arg(headerName, namespaceName, QStringLiteral("\"%1\"").arg(secret2),
	             QStringLiteral("\"%1\"").arg(secret3), functionName);

	if (! QFile::exists(headerPath))
		writeTextFile(headerPath, header);

	if (! QFile::exists(graderPath))
		writeTextFile(graderPath, graderText);

	const QString gradersRel = base + sep + QStringLiteral("graders") + sep;

	if (interactor.isEmpty())
		interactor = gradersRel + headerName;

	if (interactorName.isEmpty())
		interactorName = headerName;

	if (grader.isEmpty())
		grader = gradersRel + graderName;

	const QString downAbs = Settings::dataPath() + base + sep + QStringLiteral("down");
	QDir().mkpath(downAbs);

	const QString sampleHeaderPath = downAbs + sep + base + QStringLiteral(".h");

	if (! QFile::exists(sampleHeaderPath)) {
		QFile headerFile(headerPath);

		if (headerFile.open(QIODevice::ReadOnly))
			writeTextFile(sampleHeaderPath, QString::fromUtf8(headerFile.readAll()));
		else
			writeTextFile(sampleHeaderPath, header);
	}

	const QString sampleGraderPath = downAbs + sep + QStringLiteral("grader.cpp");
	const QString sampleGraderText =
	    QStringLiteral("// grader.cpp -- sample grader for local testing (not used for judging).\n"
	                   "#include <bits/stdc++.h>\n"
	                   "#include \"%1\"\n\n"
	                   "int main() {\n"
	                   "    // TODO: call init() and the functions declared in %1.\n"
	                   "    return 0;\n"
	                   "}\n")
	        .arg(headerName);

	if (! QFile::exists(sampleGraderPath))
		writeTextFile(sampleGraderPath, sampleGraderText);

	const QString sampleCodePath = downAbs + sep + QStringLiteral("template_%1.cpp").arg(base);
	const QString sampleCodeText =
	    QStringLiteral("#include \"%1\"\n\n"
	                   "// TODO: implement the functions declared in %1.\n"
	                   "void init(int c, int t) {\n"
	                   "}\n\n"
	                   "long long %2(long long x, long long y) {\n"
	                   "    return 0;\n"
	                   "}\n")
	        .arg(headerName, functionName);

	if (! QFile::exists(sampleCodePath))
		writeTextFile(sampleCodePath, sampleCodeText);
}

QString Task::interactionHeaderPath() const {
	const QString base = getDirectoryName();

	if (base.isEmpty())
		return {};

	const QString name = interactor.isEmpty() ? base + QStringLiteral(".h") : QFileInfo(interactor).fileName();
	return Settings::dataPath() + Settings::graderFilePath(base, name);
}

QString Task::interactionGraderPath() const {
	const QString base = getDirectoryName();

	if (base.isEmpty())
		return {};

	const QString name =
	    grader.isEmpty() ? base + QStringLiteral("_grader.cpp") : QFileInfo(grader).fileName();
	return Settings::dataPath() + Settings::graderFilePath(base, name);
}

QString Task::interactionSampleHeaderPath() const {
	const QString base = getDirectoryName();

	if (base.isEmpty())
		return {};

	return Settings::dataPath() + base + QDir::separator() + QStringLiteral("down") + QDir::separator() + base +
	       QStringLiteral(".h");
}

QString Task::interactionSampleGraderPath() const {
	const QString base = getDirectoryName();

	if (base.isEmpty())
		return {};

	return Settings::dataPath() + base + QDir::separator() + QStringLiteral("down") + QDir::separator() +
	       QStringLiteral("grader.cpp");
}

QString Task::interactionSampleCodePath() const {
	const QString base = getDirectoryName();

	if (base.isEmpty())
		return {};

	return Settings::dataPath() + base + QDir::separator() + QStringLiteral("down") + QDir::separator() +
	       QStringLiteral("template_%1.cpp").arg(base);
}

QString Task::specialJudgeTemplate() {
	return QStringLiteral("#include \"testlib.h\"\n"
	                      "#include <bits/stdc++.h>\n\n"
	                      "int main(int argc, char **argv) {\n"
	                      "    registerTestlibCmd(argc, argv);\n"
	                      "    \n"
	                      "    return 0;\n"
	                      "}\n");
}

void Task::prepareSpecialJudge() {
	const QString base = getDirectoryName();

	if (base.isEmpty())
		return;

	const QString sep = QDir::separator();
	const QString gradersAbs = Settings::dataPath() + base + sep + QStringLiteral("graders");
	const QString name = QStringLiteral("e_%1.cpp").arg(base);
	const QString path = gradersAbs + sep + name;
	QDir().mkpath(gradersAbs);

	if (! QFile::exists(path))
		writeTextFile(path, specialJudgeTemplate());

	specialJudge = base + sep + QStringLiteral("graders") + sep + name;
}

void Task::refreshCompilerConfiguration(Settings *settings) {
	QList<Compiler *> compilerList = settings->getCompilerList();
	QStringList compilerNames;

	for (auto &i : compilerList)
		compilerNames.append(i->getCompilerName());

	QMap<QString, QString>::iterator p;

	for (p = compilerConfiguration.begin(); p != compilerConfiguration.end();) {
		if (! compilerNames.contains(p.key())) {
			p = compilerConfiguration.erase(p);
		} else {
			++p;
		}
	}

	for (auto &i : compilerList) {
		if (compilerConfiguration.contains(i->getCompilerName())) {
			const QString &config = compilerConfiguration.value(i->getCompilerName());
			const QStringList &configurationNames = i->getConfigurationNames();

			if (! configurationNames.contains(config)) {
				compilerConfiguration.insert(i->getCompilerName(), "default");
			}
		} else {
			compilerConfiguration.insert(i->getCompilerName(), "default");
		}
	}

	emit compilerConfigurationRefreshed();
}

auto Task::getTotalTimeLimit() const -> int {
	int total = 0;

	for (auto *i : testCaseList) {
		total += i->getTimeLimit() * i->getInputFiles().size();
	}

	return total;
}

auto Task::getTotalScore() const -> int {
	int total = 0;

	for (auto *i : testCaseList) {
		total += i->getFullScore();
	}

	return total;
}

auto Task::getDefaultTimeLimit() const -> int { return defaultTimeLimit; }

auto Task::getDefaultMemoryLimit() const -> int { return defaultMemoryLimit; }

void Task::setDefaultTimeLimit(int limit) { defaultTimeLimit = limit; }

void Task::setDefaultMemoryLimit(int limit) { defaultMemoryLimit = limit; }
int Task::writeToJson(QJsonObject &in) {
	WRITE_JSON(in, problemTitle);
	WRITE_JSON(in, sourceFileName);
	WRITE_JSON(in, inputFileName);
	WRITE_JSON(in, outputFileName);
	WRITE_JSON(in, standardInputCheck);
	WRITE_JSON(in, standardOutputCheck);
	WRITE_JSON(in, taskType);
	WRITE_JSON(in, subFolderCheck);
	WRITE_JSON(in, comparisonMode);
	WRITE_JSON(in, diffArguments);
	WRITE_JSON(in, realPrecision);
	WRITE_JSON(in, defaultTimeLimit);
	WRITE_JSON(in, defaultMemoryLimit);
	auto specialJudge = this->specialJudge;
	specialJudge.replace(QDir::separator(), '/');
	WRITE_JSON(in, specialJudge);
	if (taskType == Task::Interaction) {
		auto interactor = this->interactor;
		interactor.replace(QDir::separator(), '/');
		WRITE_JSON(in, interactor);
		auto grader = this->grader;
		grader.replace(QDir::separator(), '/');
		WRITE_JSON(in, grader);
		WRITE_JSON(in, interactorName);
	}

	if (taskType == Task::Communication || taskType == Task::CommunicationExec) {
		auto sourceFilesPath = this->sourceFilesPath;
		auto sourceFilesName = this->sourceFilesName;
		for (auto &filePath : sourceFilesPath) {
			filePath.replace(QDir::separator(), '/');
		}
		for (auto &fileName : sourceFilesName) {
			fileName.replace(QDir::separator(), '/');
		}
		WRITE_JSON(in, sourceFilesPath);
		WRITE_JSON(in, sourceFilesName);

		auto graderFilesPath = this->graderFilesPath;
		auto graderFilesName = this->graderFilesName;
		for (auto &filePath : graderFilesPath) {
			filePath.replace(QDir::separator(), '/');
		}
		for (auto &fileName : graderFilesName) {
			fileName.replace(QDir::separator(), '/');
		}
		WRITE_JSON(in, graderFilesPath);
		WRITE_JSON(in, graderFilesName);
	}

	QJsonObject compilerConfiguration;
	for (auto [x, y] : this->compilerConfiguration.asKeyValueRange()) {
		compilerConfiguration[x] = y;
	}
	WRITE_JSON(in, compilerConfiguration);

	WRITE_JSON(in, answerFileExtension);

	QJsonArray testCases;

	for (const auto &i : testCaseList) {
		QJsonObject obj;
		i->writeToJson(obj);
		testCases.append(obj);
	}

	WRITE_JSON(in, testCases);
	return 0;
}

int Task::readFromJson(const QJsonObject &in) {
	READ_JSON(in, problemTitle);
	READ_JSON(in, sourceFileName);
	READ_JSON(in, inputFileName);
	READ_JSON(in, outputFileName);
	READ_JSON(in, standardInputCheck);
	READ_JSON(in, standardOutputCheck);
	int taskType;
	READ_JSON(in, taskType);
	this->taskType = static_cast<TaskType>(taskType);
	READ_JSON(in, subFolderCheck);
	int comparisonMode;
	READ_JSON(in, comparisonMode);
	this->comparisonMode = static_cast<ComparisonMode>(comparisonMode);
	READ_JSON(in, diffArguments);
	READ_JSON(in, realPrecision);
	READ_JSON(in, defaultTimeLimit);
	READ_JSON(in, defaultMemoryLimit);
	READ_JSON(in, specialJudge);
	specialJudge.replace('/', QDir::separator());
	if (taskType == Task::Interaction) {
		READ_JSON(in, interactor);
		interactor.replace('/', QDir::separator());
		READ_JSON(in, grader);
		grader.replace('/', QDir::separator());
		READ_JSON(in, interactorName);
	}

	if (taskType == Task::Communication || taskType == Task::CommunicationExec) {
		READ_JSON(in, sourceFilesPath);
		READ_JSON(in, sourceFilesName);
		for (auto &filePath : sourceFilesPath) {
			filePath.replace('/', QDir::separator());
		}

		for (auto &fileName : sourceFilesName) {
			fileName.replace('/', QDir::separator());
		}

		READ_JSON(in, graderFilesPath);
		READ_JSON(in, graderFilesName);

		for (auto &filePath : graderFilesPath) {
			filePath.replace('/', QDir::separator());
		}

		for (auto &fileName : graderFilesName) {
			fileName.replace('/', QDir::separator());
		}
	}

	QJsonObject compilerConfiguration;
	READ_JSON(in, compilerConfiguration);
	for (const auto &i : compilerConfiguration.toVariantMap().toStdMap()) {
		if (! i.second.canConvert<QString>())
			return -1;
		this->compilerConfiguration[i.first] = i.second.toString();
	}

	READ_JSON(in, answerFileExtension);

	testCaseList.clear();
	QJsonArray testCases;
	READ_JSON(in, testCases);
	for (const auto &testCase : testCases) {
		auto *newTestCase = new TestCase();
		if (newTestCase->readFromJson(testCase.toObject()) == -1)
			return -1;
		newTestCase->setIndex(testCaseList.size() + 1);
		testCaseList.append(newTestCase);
	}

	return 0;
}

void Task::readFromStream(QDataStream &in) {
	int tmp = 0;
	int count = 0;
	in >> problemTitle;
	in >> sourceFileName;
	in >> inputFileName;
	in >> outputFileName;
	in >> standardInputCheck;
	in >> standardOutputCheck;
	in >> tmp;
	taskType = TaskType(tmp & 0xFF);
	subFolderCheck = tmp >> 8;
	in >> tmp;
	comparisonMode = ComparisonMode(tmp);
	in >> diffArguments;
	in >> realPrecision;
	in >> specialJudge;
	specialJudge.replace('/', QDir::separator());

	if (taskType == Task::Interaction) {
		in >> interactor;
		interactor.replace('/', QDir::separator());
		in >> grader;
		grader.replace('/', QDir::separator());
		in >> interactorName;
	}

	if (taskType == Task::Communication || taskType == Task::CommunicationExec) {
		int length = 0;
		in >> length;
		sourceFilesPath.clear();
		sourceFilesName.clear();

		for (int i = 0; i < length; i++) {
			QString temp;
			in >> temp;
			temp.replace('/', QDir::separator());
			sourceFilesPath.append(temp);
			in >> temp;
			temp.replace('/', QDir::separator());
			sourceFilesName.append(temp);
		}

		in >> length;
		graderFilesPath.clear();
		graderFilesName.clear();

		for (int i = 0; i < length; i++) {
			QString temp;
			in >> temp;
			temp.replace('/', QDir::separator());
			graderFilesPath.append(temp);
			in >> temp;
			temp.replace('/', QDir::separator());
			graderFilesName.append(temp);
		}
	}

	in >> compilerConfiguration;
	in >> answerFileExtension;
	in >> count;
	testCaseList.clear();

	for (int i = 0; i < count; i++) {
		auto *newTestCase = new TestCase();
		newTestCase->readFromStream(in);
		newTestCase->setIndex(testCaseList.size() + 1);
		testCaseList.append(newTestCase);
	}
}
