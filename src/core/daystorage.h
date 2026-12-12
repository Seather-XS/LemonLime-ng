/*
 * SPDX-FileCopyrightText: 2026 Project LemonLime
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 */

#pragma once

#include <QJsonObject>
#include <QString>

class Contest;

class DayStorage {
  public:
	static bool isDayConfig(const QJsonObject &object);
	static bool load(const QString &path, Contest *contest, QString *error = nullptr,
	                 bool *migrated = nullptr);
	static bool save(const QString &path, Contest *contest, QString *error = nullptr);
};
