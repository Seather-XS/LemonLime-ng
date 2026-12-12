/*
 * SPDX-FileCopyrightText: 2026 Project LemonLime
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include "core/datagenerator.h"
#include <QDialog>
#include <QStringList>

class QLabel;
class QPushButton;
class QTableWidget;

class GeneratorConfigDialog : public QDialog {
	Q_OBJECT

  public:
	explicit GeneratorConfigDialog(QWidget *parent = nullptr);

	void setTestPoints(const QList<QStringList> &fileNames, int defaultTimeLimit, int defaultMemoryLimit,
	                   const QList<DataGenerator::TestPoint> &testPoints);
	QList<DataGenerator::TestPoint> testPoints() const;

  protected:
	void changeEvent(QEvent *event) override;

  private:
	void buildUi();
	void retranslate();
	void assignSettings(const QList<DataGenerator::TestPoint> &testPoints);
	void fillRows();
	void updateSummary();
	void updateButtons();
	QList<int> selectedRows() const;
	bool editTestPoint(DataGenerator::TestPoint *value, int count);

  private slots:
	void modifySelected();
	void resetAll();
	void modifyClicked();
	void modifyDoubleClicked();

  private:
	QList<QStringList> rowFiles;
	int defaultTimeLimit{1000};
	int defaultMemoryLimit{128};
	QList<DataGenerator::TestPoint> settings;

	QTableWidget *table{};
	QPushButton *modifyButton{};
	QPushButton *resetButton{};
	QLabel *summaryLabel{};
};
