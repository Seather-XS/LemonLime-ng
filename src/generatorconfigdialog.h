/*
 * SPDX-FileCopyrightText: 2026 Project LemonLime
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "core/datagenerator.h"
#include <QDialog>
#include <QStringList>

class ExtTestCaseTable;
class QPushButton;
class Settings;
class Task;

// Shows the planned test points in the style of the advanced test case modifier.
// Only the time limit, memory limit, and score can be changed; the order and the
// files of the test points are fixed by the generator settings.
class GeneratorConfigDialog : public QDialog {
	Q_OBJECT

  public:
	explicit GeneratorConfigDialog(const Settings *settings, QWidget *parent = nullptr);

	void setTestPoints(const QList<QStringList> &inputFiles, const QList<QStringList> &outputFiles,
	                   int defaultTimeLimit, int defaultMemoryLimit,
	                   const QList<DataGenerator::TestPoint> &testPoints);
	QList<DataGenerator::TestPoint> testPoints() const;

  protected:
	void changeEvent(QEvent *event) override;

  private:
	void buildUi();
	void retranslate();
	void assignSettings(const QList<DataGenerator::TestPoint> &testPoints);
	void rebuildTable();
	void modifySelected();
	void updateButtons();

  private slots:
	void whenSelectionChanged();

  private:
	const Settings *editSettings{};

	QList<QStringList> inputFiles;
	QList<QStringList> outputFiles;
	int defaultTimeLimit{1000};
	int defaultMemoryLimit{128};
	QList<DataGenerator::TestPoint> settings;

	Task *displayTask{};
	ExtTestCaseTable *table{};
	QPushButton *modifyButton{};
};
