/*
 * SPDX-FileCopyrightText: 2026 Project LemonLime
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "core/statementbuilder.h"
#include "base/LemonLog.hpp"
#include "base/ProcessUtil.hpp"
#include "core/statementdocument.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QStringList>
#include <QTemporaryDir>
#include <QTextStream>
#include <QVector>

#include <functional>

#define LEMON_MODULE_NAME "StatementBuild"

namespace {

	const QString &tildeToken() {
		static const QString token = QStringLiteral("@@TILDE@@");
		return token;
	}

	const QString &metaSentinel() {
		static const QString sentinel = QStringLiteral("QQMETAQQ");
		return sentinel;
	}

	const QMap<QString, QString> &userSectionMarkers() {
		static const QMap<QString, QString> markers = {
		    {QStringLiteral("overview_table"), QStringLiteral("USEROVERVIEWTABLE")},
		    {QStringLiteral("notice"), QStringLiteral("USERNOTICE")},
		    {QStringLiteral("submission_filename"), QStringLiteral("USERSUBMISSIONFILENAMETABLE")},
		    {QStringLiteral("compile_options"), QStringLiteral("USERCOMPILEOPTIONSTABLE")},
		};
		return markers;
	}

	const QStringList &noiOnlySections() {
		static const QStringList list = {QStringLiteral("submission_filename"), QStringLiteral("compile_options")};
		return list;
	}

	const QStringList &ccpcSkippedSections() {
		static const QStringList list = {QStringLiteral("overview_table"), QStringLiteral("submission_filename"),
		                                 QStringLiteral("compile_options"), QStringLiteral("notice")};
		return list;
	}

	const QStringList &icpcSkippedSections() {
		static const QStringList list = {QStringLiteral("overview_table"), QStringLiteral("submission_filename"),
		                                 QStringLiteral("compile_options"), QStringLiteral("notice")};
		return list;
	}

	bool isNoiTemplate(const QString &name) {
		return name == QStringLiteral("noi") || name == QStringLiteral("noi new");
	}

	bool isCompetitiveTemplate(const QString &name) {
		return name == QStringLiteral("ccpc") || name == QStringLiteral("icpc");
	}

	const char *highlightPreamble() {
		return R"STMT(
\usepackage{fancyvrb}
\usepackage{framed}
\usepackage{longtable}
\providecommand{\passthrough}[1]{#1}
\providecommand{\tightlist}{\setlength{\itemsep}{0pt}\setlength{\parskip}{0pt}}
\providecommand{\statementsubtitleheader}{}
\newif\ifstatementsubtitleheaderenabled
\makeatletter
\providecommand{\statementtableheaderstrut}{%
  \rule[-\dimexpr\dp\@arstrutbox-1pt\relax]{0pt}%
       {\dimexpr\ht\@arstrutbox+\dp\@arstrutbox\relax}%
}
\makeatother
\newenvironment{statementtable}[2][3]{%
  \def\statementtablecols{#1}%
  \statementtablestrut{0.32em+0.5pt}%
  \setlength{\arrayrulewidth}{0.4pt}%
  \begin{tabular}{@{}c*{\numexpr#1-1\relax}{|c}@{}}%
  \noalign{\global\arrayrulewidth=2pt}\cline{1-#1}\noalign{\global\arrayrulewidth=0.4pt}%
  #2\\\noalign{\global\arrayrulewidth=1pt}\cline{1-#1}\noalign{\global\arrayrulewidth=0.4pt}%
}{%
  \noalign{\global\arrayrulewidth=2pt}\cline{1-\statementtablecols}\end{tabular}%
}
\newsavebox{\statementtablebox}
\newdimen\statementtableheight
\newdimen\statementtabledepth
\providecommand{\statementtablestrut}[1]{%
  \renewcommand{\arraystretch}{1}%
  \statementtableheight=\ht\strutbox
  \advance\statementtableheight by \dp\strutbox
  \divide\statementtableheight by 2
  \statementtabledepth=\statementtableheight
  \advance\statementtableheight by \dimexpr#1\relax
  \advance\statementtabledepth by -\dimexpr#1\relax
  \setbox\strutbox\hbox{%
    \vrule width 0pt
      height \statementtableheight
      depth  \statementtabledepth}%
}
% 表格上下留白：在模板里用 \renewcommand 就能调；导览区（概览表 / 提交源程序文件名 /
% 编译选项）用后一个长度，通常要写得更紧凑一些。

\providecommand{\statementtableskip}{\bigskipamount}
\providecommand{\statementoverviewtableskip}{0.6em}
% 导览区表格（题目总览表 / 提交源程序文件名 / 编译选项）里代码的字号。
% 构建器会按所选代码字体在导言区覆盖它，留空表示与正文一致。
\providecommand{\statementoverviewcodesize}{}
\newcommand{\statementoverviewtextttsetup}{%
  \let\statementoverviewtexttt\texttt
  % 字号切换必须成组，否则会漏到后面的正文，让整张表都变小。
  \renewcommand{\texttt}[1]{{\statementoverviewcodesize\statementoverviewtexttt{##1}}}%
}
% Markdown 分隔线：和页眉线一样，是一条通栏细线。
\providecommand{\statementhrwidth}{0.2pt}
\providecommand{\statementhr}{%
  \par\addvspace{\medskipamount}%
  \noindent\rule{\linewidth}{\statementhrwidth}%
  \par\addvspace{\medskipamount}%
}
)STMT";
	}

	const QRegularExpression &problemMarkerLinePattern() {
		static const QRegularExpression re(QStringLiteral(R"(^[ \t]*<!--\s*PROBLEM\s*-->[ \t]*$)"),
		                                   QRegularExpression::CaseInsensitiveOption |
		                                       QRegularExpression::MultilineOption);
		return re;
	}

	QString texEscape(const QString &value) {
		static const QMap<QChar, QString> replacements = {
		    {QChar('\\'), QStringLiteral("\\textbackslash{}")}, {QChar('&'), QStringLiteral("\\&")},
		    {QChar('%'), QStringLiteral("\\%")},                {QChar('$'), QStringLiteral("\\$")},
		    {QChar('#'), QStringLiteral("\\#")},                {QChar('_'), QStringLiteral("\\_")},
		    {QChar('{'), QStringLiteral("\\{")},                {QChar('}'), QStringLiteral("\\}")},
		    {QChar('~'), QStringLiteral("$\\sim$")},            {QChar(0xff5e), QStringLiteral("$\\sim$")},
		    {QChar('^'), QStringLiteral("\\textasciicircum{}")},
		};
		QString result;
		result.reserve(value.length());

		for (const QChar &ch : value)
			result += replacements.value(ch, QString(ch));

		return result;
	}

	QStringList splitKeepingCaptures(const QString &text, const QRegularExpression &re) {
		QStringList parts;
		int position = 0;
		QRegularExpressionMatchIterator it = re.globalMatch(text);

		while (it.hasNext()) {
			const QRegularExpressionMatch matched = it.next();
			parts.append(text.mid(position, matched.capturedStart() - position));

			for (int i = 1; i <= matched.lastCapturedIndex(); i++)
				parts.append(matched.captured(i));

			position = matched.capturedEnd();
		}

		parts.append(text.mid(position));
		return parts;
	}

	QString maskTildes(const QString &text) {
		if (! text.contains(QChar('~')) && ! text.contains(QChar(0xff5e)))
			return text;

		static const QRegularExpression codeSpan(QStringLiteral(R"(`[^`\n]*`)"));
		const auto mask = [](QString &part) {
			part.replace(QChar('~'), tildeToken());
			part.replace(QChar(0xff5e), tildeToken());
		};
		const QStringList lines = text.split(QChar('\n'));
		QStringList out;
		bool inFence = false;

		for (const QString &line : lines) {
			if (line.trimmed().startsWith(QStringLiteral("```"))) {
				inFence = ! inFence;
				out.append(line);
				continue;
			}

			if (inFence || (! line.contains(QChar('~')) && ! line.contains(QChar(0xff5e)))) {
				out.append(line);
				continue;
			}

			QStringList pieces;
			int position = 0;
			QRegularExpressionMatchIterator it = codeSpan.globalMatch(line);

			while (it.hasNext()) {
				const QRegularExpressionMatch matched = it.next();
				QString head = line.mid(position, matched.capturedStart() - position);
				mask(head);
				pieces.append(head);
				pieces.append(matched.captured(0));
				position = matched.capturedEnd();
			}

			QString tail = line.mid(position);
			mask(tail);
			pieces.append(tail);
			out.append(pieces.join(QString()));
		}

		return out.join(QChar('\n'));
	}

	// Markdown 的 `_xxx_` 与 `*xxx*` 都会被 pandoc 转成 \emph；这里只把前者提前换成
	// \file，后者继续交给 pandoc 输出斜体（`**xxx**` 仍是加粗）。
	QString preprocessEmphasis(const QString &text) {
		static const QRegularExpression underscore(
		    QStringLiteral(R"((?<![A-Za-z0-9_])_([^_\n]+)_(?![A-Za-z0-9_]))"));
		static const QRegularExpression protectedInline(
		    QStringLiteral(R"(`[^`\n]*`|(?<!\\)\$(?!\$)[^$\n]+(?<!\\)\$(?!\$))"));

		auto transformSegment = [](QString segment) {
			QString underscored;
			int position = 0;
			QRegularExpressionMatchIterator it = underscore.globalMatch(segment);

			while (it.hasNext()) {
				const QRegularExpressionMatch matched = it.next();
				underscored += segment.mid(position, matched.capturedStart() - position);
				underscored += QStringLiteral("`\\file{%1}`{=latex}").arg(texEscape(matched.captured(1)));
				position = matched.capturedEnd();
			}

			underscored += segment.mid(position);
			return underscored;
		};

		QStringList lines = text.split(QChar('\n'));
		QStringList out;
		bool inFence = false;

		for (const QString &line : lines) {
			if (line.trimmed().startsWith(QStringLiteral("```"))) {
				inFence = ! inFence;
				out.append(line);
				continue;
			}

			if (inFence) {
				out.append(line);
				continue;
			}

			QString segment;
			int position = 0;
			QRegularExpressionMatchIterator it = protectedInline.globalMatch(line);

			while (it.hasNext()) {
				const QRegularExpressionMatch matched = it.next();
				segment += transformSegment(line.mid(position, matched.capturedStart() - position));
				segment += matched.captured(0);
				position = matched.capturedEnd();
			}

			segment += transformSegment(line.mid(position));
			out.append(segment);
		}

		return out.join(QChar('\n'));
	}

	QString fixInlineMath(const QRegularExpressionMatch &matched) {
		const QString body = matched.captured(QStringLiteral("body")).trimmed();

		if (body.isEmpty())
			return matched.captured(0);

		static const QRegularExpression cjk(QStringLiteral("[\u3400-\u4dbf\u4e00-\u9fff\uf900-\ufaff]"));

		if (! body.contains(QChar('\\')) && cjk.match(body).hasMatch())
			return matched.captured(0);

		QString fixed = QStringLiteral("$") +
		                QString(body).replace(QChar('~'), QStringLiteral("\\sim"))
		                    .replace(QChar(0xff5e), QStringLiteral("\\sim")) +
		                QStringLiteral("$");

		if (! matched.captured(QStringLiteral("digit")).isEmpty())
			fixed += QStringLiteral("\\hspace{0pt}") + matched.captured(QStringLiteral("digit"));

		return fixed;
	}

	QString replaceInlineMath(const QString &text) {
		static const QRegularExpression mathInline(
		    QStringLiteral(R"((?<!\\)\$(?!\$)(?<body>[^$\n]*?)(?<!\\)\$(?!\$)(?<digit>\d?))"));
		QString result;
		int cursor = 0;
		QRegularExpressionMatchIterator it = mathInline.globalMatch(text);

		while (it.hasNext()) {
			const QRegularExpressionMatch matched = it.next();
			result += text.mid(cursor, matched.capturedStart() - cursor);
			result += fixInlineMath(matched);
			cursor = matched.capturedEnd();
		}

		result += text.mid(cursor);
		return result;
	}

	QString normalizeMathInLine(const QString &line) {
		if (! line.contains(QChar('$')))
			return line;

		static const QRegularExpression codeSpan(QStringLiteral(R"(`[^`\n]*`)"));
		QStringList pieces;
		int position = 0;
		QRegularExpressionMatchIterator it = codeSpan.globalMatch(line);

		while (it.hasNext()) {
			const QRegularExpressionMatch matched = it.next();
			pieces.append(replaceInlineMath(line.mid(position, matched.capturedStart() - position)));
			pieces.append(matched.captured(0));
			position = matched.capturedEnd();
		}

		pieces.append(replaceInlineMath(line.mid(position)));
		return pieces.join(QString());
	}

	QString normalizeInlineMath(const QString &text) {
		if (! text.contains(QChar('$')))
			return text;

		const QStringList lines = text.split(QChar('\n'));
		QStringList out;
		bool inFence = false;

		for (const QString &line : lines) {
			if (line.trimmed().startsWith(QStringLiteral("```"))) {
				inFence = ! inFence;
				out.append(line);
				continue;
			}

			out.append(inFence ? line : normalizeMathInLine(line));
		}

		return out.join(QChar('\n'));
	}

	const QRegularExpression &atxHeadingPattern() {
		static const QRegularExpression re(QStringLiteral(R"(^#{1,6}(?:[ \t]|$))"));
		return re;
	}

	const QRegularExpression &listItemPattern() {
		static const QRegularExpression re(QStringLiteral(R"(^(?P<indent>[ \t]*)(?:[-*+]|\d{1,9}[.)])(?:[ \t]|$)"));
		return re;
	}

	bool needsBlankBefore(const QString &line, const QString *prev, bool listContext) {
		if (prev == nullptr || prev->trimmed().isEmpty())
			return false;

		const bool indented = ! line.isEmpty() && (line.at(0) == QChar(' ') || line.at(0) == QChar('\t'));

		if (indented && listContext)
			return false;

		if (line.trimmed().startsWith(QStringLiteral("```")))
			return true;

		static const QRegularExpression tableRow(QStringLiteral(R"(^[ \t]*\|)"));
		static const QRegularExpression quote(QStringLiteral(R"(^[ \t]*>)"));

		if (tableRow.match(line).hasMatch())
			return ! tableRow.match(*prev).hasMatch();

		if (quote.match(line).hasMatch())
			return ! quote.match(*prev).hasMatch();

		if (atxHeadingPattern().match(line).hasMatch())
			return true;

		if (listItemPattern().match(line).hasMatch()) {
			if (listItemPattern().match(*prev).hasMatch())
				return false;

			if (! prev->isEmpty() && (prev->at(0) == QChar(' ') || prev->at(0) == QChar('\t')) && listContext)
				return false;

			return true;
		}

		return false;
	}

	QString normalizeBlockSeparation(const QString &text) {
		const QStringList lines = text.split(QChar('\n'));
		QStringList out;
		bool inFence = false;
		bool listContext = false;

		for (const QString &line : lines) {
			const QString stripped = line.trimmed();
			const bool isFenceMarker = stripped.startsWith(QStringLiteral("```"));

			if (inFence) {
				out.append(line);

				if (isFenceMarker)
					inFence = false;

				continue;
			}

			const QString *prev = out.isEmpty() ? nullptr : &out.last();

			if (needsBlankBefore(line, prev, listContext))
				out.append(QString());

			out.append(line);

			if (isFenceMarker) {
				inFence = true;
				listContext = false;
			} else if (stripped.isEmpty()) {
				listContext = false;
			} else if (listItemPattern().match(line).hasMatch()) {
				listContext = true;
			} else if (! (! line.isEmpty() && (line.at(0) == QChar(' ') || line.at(0) == QChar('\t')) &&
			             listContext)) {
				listContext = false;
			}
		}

		return out.join(QChar('\n'));
	}

	QString replaceProblemMarkers(const QString &text, bool &hasMarkers) {
		hasMarkers = problemMarkerLinePattern().match(text).hasMatch();

		if (! hasMarkers)
			return text;

		QString result = text;
		result.replace(problemMarkerLinePattern(), QStringLiteral("\\newpage"));
		return result;
	}

	QString expandProinfoBlocks(const QString &text, bool emitLatex) {
		const QStringList lines = text.split(QChar('\n'));
		QStringList out;

		for (const QString &line : lines) {
			QStringList values;

			if (! StatementProblem::parseProinfoLine(line, values)) {
				out.append(line);
				continue;
			}

			if (! emitLatex || values.isEmpty())
				continue;

			QStringList args;

			for (int i = 0; i < StatementProblem::ProinfoCount; i++)
				args.append(texEscape(values.value(i)));

			out.append(QStringLiteral("```{=latex}"));
			out.append(QStringLiteral("\\proinfo{%1}{%2}{%3}{%4}").arg(args.at(0), args.at(1), args.at(2), args.at(3)));
			out.append(QStringLiteral("```"));
		}

		return out.join(QChar('\n'));
	}

	QString expandEpigraphBlocks(const QString &text) {
		static const QRegularExpression opening(QStringLiteral(
		    R"(^[ \t]*:{3,}[ \t]*epigraph(?![A-Za-z0-9_\-])[ \t]*(?:\[([^\]\n]*)\])?[ \t]*(.*)$)"));
		static const QRegularExpression closing(QStringLiteral(R"(^(.*?)[ \t]*:{3,}[ \t]*$)"));

		auto fenceRun = [](const QString &line, QChar &marker) {
			const QString trimmed = line.trimmed();
			int length = 0;

			if (! trimmed.isEmpty() && (trimmed.at(0) == QChar('`') || trimmed.at(0) == QChar('~'))) {
				marker = trimmed.at(0);

				while (length < trimmed.length() && trimmed.at(length) == marker)
					length++;
			}

			return length >= 3 ? length : 0;
		};

		const QStringList lines = text.split(QChar('\n'));
		QStringList out;
		QChar fenceMarker;
		int fenceLength = 0;

		for (int i = 0; i < lines.size(); i++) {
			const QString &line = lines.at(i);

			if (fenceLength > 0) {
				out.append(line);
				QChar marker;
				const int run = fenceRun(line, marker);

				if (marker == fenceMarker && run >= fenceLength && line.trimmed().mid(run).trimmed().isEmpty())
					fenceLength = 0;

				continue;
			}

			QChar marker;
			const int run = fenceRun(line, marker);

			if (run > 0) {
				fenceMarker = marker;
				fenceLength = run;
				out.append(line);
				continue;
			}

			const QRegularExpressionMatch matched = opening.match(line);

			if (! matched.hasMatch()) {
				out.append(line);
				continue;
			}

			QStringList content;
			const QString rest = matched.captured(2);
			const QRegularExpressionMatch sameLine = closing.match(rest);

			if (sameLine.hasMatch()) {
				if (! sameLine.captured(1).trimmed().isEmpty())
					content.append(sameLine.captured(1));
			} else {
				if (! rest.trimmed().isEmpty())
					content.append(rest);

				int next = i + 1;

				for (; next < lines.size(); next++) {
					const QRegularExpressionMatch lineClosing = closing.match(lines.at(next));

					if (lineClosing.hasMatch()) {
						if (! lineClosing.captured(1).trimmed().isEmpty())
							content.append(lineClosing.captured(1));

						break;
					}

					content.append(lines.at(next));
				}

				i = next;
			}

			const QString author = matched.captured(1).trimmed();
			QString begin;

			if (author.isEmpty()) {
				begin = QStringLiteral("`\\begin{statementepigraph}{}`{=latex}");
			} else {
				int delimiterLength = 1;

				while (author.contains(QString(delimiterLength, QChar('`'))))
					delimiterLength++;

				const QString delimiter(delimiterLength, QChar('`'));
				// 出处仍交给 pandoc 解析，让方括号里的 Markdown（如 *斜体*）生效。
				begin = delimiter + QStringLiteral("\\begin{statementepigraph}{") + delimiter +
				        QStringLiteral("{=latex}") + author + delimiter + QStringLiteral("}") + delimiter +
				        QStringLiteral("{=latex}");
			}

			out.append(begin);
			out.append(QString());
			out.append(content);
			out.append(QString());
			out.append(QStringLiteral("`\\end{statementepigraph}`{=latex}"));
		}

		return out.join(QChar('\n'));
	}

	QString stripCuteTableDirectives(const QString &text) {
		static const QRegularExpression directive(
		    QStringLiteral(R"(^[ \t]*::cute-table[ \t]*(?:\{[^{}]*\})?[ \t]*$)"));
		static const QRegularExpression tableLine(QStringLiteral(R"(^[ \t]*\|)"));

		const QStringList lines = text.split(QChar('\n'));
		QStringList kept;

		for (int i = 0; i < lines.size(); i++) {
			if (directive.match(lines.at(i)).hasMatch() && i + 1 < lines.size() &&
			    tableLine.match(lines.at(i + 1)).hasMatch())
				continue;

			kept.append(lines.at(i));
		}

		return kept.join(QChar('\n'));
	}

	const QRegularExpression &quoteEnvPattern() {
		static const QRegularExpression re(
		    QStringLiteral(R"((\\begin\{verbatim\}.*?\\end\{verbatim\}|\\begin\{lstlisting\}.*?\\end\{lstlisting\}|\\begin\{Highlighting\}.*?\\end\{Highlighting\}))"),
		    QRegularExpression::DotMatchesEverythingOption);
		return re;
	}

	QString restoreCjkQuotes(const QString &text) {
		auto mapSegment = [](QString segment) {
			segment.replace(QStringLiteral("``"), QStringLiteral("\u201c"));
			segment.replace(QStringLiteral("''"), QStringLiteral("\u201d"));
			return segment;
		};

		QStringList parts;
		int last = 0;
		QRegularExpressionMatchIterator it = quoteEnvPattern().globalMatch(text);

		while (it.hasNext()) {
			const QRegularExpressionMatch matched = it.next();
			parts.append(mapSegment(text.mid(last, matched.capturedStart() - last)));
			parts.append(matched.captured(0));
			last = matched.capturedEnd();
		}

		parts.append(mapSegment(text.mid(last)));
		return parts.join(QString());
	}

	const QRegularExpression &passthroughInlinePattern() {
		static const QRegularExpression re(
		    QStringLiteral(R"(\\passthrough\{\\lstinline(?<opts>(?:\[[^\]]*\])?)(?<delim>.)(?<body>.*?)\k<delim>\})"),
		    QRegularExpression::DotMatchesEverythingOption);
		return re;
	}

	QString toTextttBody(const QString &body) {
		static const QMap<QChar, QString> escapes = {{QChar('\\'), QStringLiteral("\\textbackslash{}")},
		                                              {QChar('~'), QStringLiteral("\\textasciitilde{}")},
		                                              {QChar('^'), QStringLiteral("\\^{}")}};
		const QString kept = QStringLiteral("{}_%&#$");
		QString out;
		int index = 0;

		while (index < body.length()) {
			const QChar ch = body.at(index);

			if (ch == QChar('\\') && index + 1 < body.length()) {
				const QChar following = body.at(index + 1);

				if (escapes.contains(following)) {
					out += escapes.value(following);
					index += 2;
					continue;
				}

				if (kept.contains(following)) {
					out += ch;
					out += following;
					index += 2;
					continue;
				}
			} else if (ch == QChar('$')) {
				out += QStringLiteral("\\$");
				index++;
				continue;
			}

			out += ch;
			index++;
		}

		return out;
	}

	QString unwrapPassthroughInline(const QString &text) {
		QString result;
		int position = 0;
		QRegularExpressionMatchIterator it = passthroughInlinePattern().globalMatch(text);

		while (it.hasNext()) {
			const QRegularExpressionMatch matched = it.next();
			result += text.mid(position, matched.capturedStart() - position);
			result += QStringLiteral("\\texttt{") + toTextttBody(matched.captured(QStringLiteral("body"))) +
			          QStringLiteral("}");
			position = matched.capturedEnd();
		}

		result += text.mid(position);
		return result;
	}

	QStringList splitLatexRow(const QString &row) {
		static const QRegularExpression separator(QStringLiteral(R"((?<!\\)&)"));
		return row.split(separator);
	}

	bool isMergeMarker(const QString &cell, const QString &marker) {
		const QString normalized = cell.trimmed();

		if (marker == QStringLiteral("up"))
			return normalized == QStringLiteral("\\^{}") || normalized == QStringLiteral("^");

		return normalized == QStringLiteral("\\textless{}") || normalized == QStringLiteral("<");
	}

	QStringList renderMergedRows(const QStringList &rows, int &columnCount, QStringList &separators) {
		QVector<QStringList> matrix;

		for (const QString &row : rows)
			matrix.append(splitLatexRow(row));

		columnCount = 0;

		for (QStringList &row : matrix)
			columnCount = qMax(columnCount, row.size());

		for (QStringList &row : matrix)
			while (row.size() < columnCount)
				row.append(QString());

		QStringList renderedRows;
		QVector<QSet<int>> blockedBoundaries(matrix.size());

		for (int rowIndex = 0; rowIndex < matrix.size(); rowIndex++) {
			const QStringList &row = matrix.at(rowIndex);
			QStringList cells;
			int columnIndex = 0;

			while (columnIndex < columnCount) {
				QString cell = row.at(columnIndex).trimmed();

				if (isMergeMarker(cell, QStringLiteral("up"))) {
					cells.append(QString());
					columnIndex++;
					continue;
				}

				if (isMergeMarker(cell, QStringLiteral("left"))) {
					columnIndex++;
					continue;
				}

				int columnSpan = 1;

				while (columnIndex + columnSpan < columnCount &&
				       isMergeMarker(row.at(columnIndex + columnSpan), QStringLiteral("left")))
					columnSpan++;

				int rowSpan = 1;

				while (rowIndex + rowSpan < matrix.size() &&
				       isMergeMarker(matrix.at(rowIndex + rowSpan).at(columnIndex), QStringLiteral("up")))
					rowSpan++;

				if (rowSpan > 1) {
					cell = QStringLiteral("\\multirow[c]{%1}{*}{%2}").arg(rowSpan).arg(cell);

					for (int boundaryIndex = rowIndex; boundaryIndex < rowIndex + rowSpan - 1; boundaryIndex++)
						for (int column = columnIndex; column < columnIndex + columnSpan; column++)
							blockedBoundaries[boundaryIndex].insert(column);
				}

				if (columnSpan > 1)
					cell = QStringLiteral("\\multicolumn{%1}{|c|}{%2}").arg(columnSpan).arg(cell);

				cells.append(cell);
				columnIndex += columnSpan;
			}

			renderedRows.append(cells.join(QStringLiteral(" & ")));
		}

		for (const QSet<int> &blocked : blockedBoundaries) {
			if (blocked.isEmpty()) {
				separators.append(QStringLiteral("\\hline"));
				continue;
			}

			QStringList ranges;
			int start = -1;

			for (int columnIndex = 0; columnIndex <= columnCount; columnIndex++) {
				if (columnIndex < columnCount && ! blocked.contains(columnIndex)) {
					if (start < 0)
						start = columnIndex + 1;
				} else if (start >= 0) {
					ranges.append(QStringLiteral("\\cline{%1-%2}").arg(start).arg(columnIndex));
					start = -1;
				}
			}

			separators.append(ranges.join(QStringLiteral(" ")));
		}

		return renderedRows;
	}

	QString stripMinipage(const QString &text) {
		// pandoc writes the cell alignment inside the minipage: \begin{minipage}[b]{\linewidth}\centering
		// Dropping the minipage but keeping \centering redefines \\ to \@centercr, whose \addvspace
		// is illegal inside the \sbox used by the one-page table branch (LaTeX error: Not allowed in LR mode).
		static const QRegularExpression minipageBegin(QStringLiteral(
		    R"(\\begin\{minipage\}(?:\[[^\]]*\])?\{[^{}]*\}(?:\\(?:centering|raggedright|raggedleft|arraybackslash))*)"));
		static const QRegularExpression alignmentLine(QStringLiteral(
		    R"((?m)^[ \t]*(?:\\(?:centering|raggedright|raggedleft|arraybackslash)[ \t]*\n?)+)"));
		QString result = text;
		result.remove(minipageBegin);
		result.remove(QStringLiteral("\\end{minipage}"));
		result.remove(alignmentLine);
		return result;
	}

	QString wrapTable(const QString &onePage, const QString &multiPage, const QString &skip) {
		const QString height = QStringLiteral("\\dimexpr\\ht\\statementtablebox+\\dp\\statementtablebox\\relax");
		const QString remaining = QStringLiteral("\\dimexpr\\pagegoal-\\pagetotal\\relax");
		return QStringLiteral("\\par\\addvspace{") + skip + QStringLiteral("}%\n") +
		       QStringLiteral("\\sbox{\\statementtablebox}{%\n") + onePage + QStringLiteral("%\n}%\n") +
		       QStringLiteral("\\ifdim") + height + QStringLiteral(">\\textheight\n") +
		       QStringLiteral("\\ifdim") + remaining + QStringLiteral("<.25\\textheight") +
		       QStringLiteral("\\ifdim\\pagetotal>0pt\\ifdim\\pagetotal<\\pagegoal\\newpage\\fi\\fi\\fi\n") +
		       QStringLiteral("\\setlength{\\LTpre}{0pt}\\setlength{\\LTpost}{0pt}%\n") + multiPage +
		       QStringLiteral("\n\\else\n") +
		       QStringLiteral("\\ifdim") + height + QStringLiteral(">") + remaining +
		       QStringLiteral("\\ifdim\\pagetotal<\\pagegoal\\newpage\\fi\\fi\n") +
		       QStringLiteral("\\noindent\\begin{minipage}{\\linewidth}\\centering"
		                      "\\setlength{\\parindent}{0pt}%\n\\usebox{\\statementtablebox}%\n"
		                      "\\end{minipage}%\n\\fi\n") +
		       QStringLiteral("\\par\\addvspace{") + skip + QStringLiteral("}%\n");
	}

	QString convertLongtableBlock(const QString &block, const QString &tableMode, const QString &tableSkip) {
		const QString beginToken = QStringLiteral("\\begin{longtable}");
		const QString endToken = QStringLiteral("\\end{longtable}");
		const int start = block.indexOf(beginToken);

		if (start < 0)
			return block;

		QString blockBody = block.mid(start + beginToken.length());
		QString columnDefinition;

		if (blockBody.startsWith(QChar('['))) {
			const int endBracket = blockBody.indexOf(QChar(']'));

			if (endBracket >= 0)
				blockBody = blockBody.mid(endBracket + 1);
		}

		if (blockBody.startsWith(QChar('{'))) {
			int depth = 0;
			int idx = 0;

			while (idx < blockBody.length()) {
				const QChar ch = blockBody.at(idx);

				if (ch == QChar('{')) {
					depth++;
				} else if (ch == QChar('}')) {
					depth--;

					if (depth == 0) {
						idx++;
						break;
					}
				}

				idx++;
			}

			columnDefinition = blockBody.mid(1, idx - 1 - 1);
			blockBody = blockBody.mid(idx);
		}

		const int end = blockBody.indexOf(endToken);

		if (end < 0)
			return block;

		QString body = blockBody.left(end);
		body.remove(QStringLiteral("\\toprule\\noalign{}"));
		body.remove(QStringLiteral("\\midrule\\noalign{}"));
		body.remove(QStringLiteral("\\bottomrule\\noalign{}"));
		body.remove(QStringLiteral("\\endhead"));
		body.remove(QStringLiteral("\\endlastfoot"));
		body.remove(QStringLiteral("\\endfirsthead"));
		body.remove(QStringLiteral("\\endfoot"));
		body.replace(QStringLiteral("\\tabularnewline"), QStringLiteral("\\\\"));
		body.remove(QStringLiteral("\\arraybackslash"));

		QStringList rows;
		static const QRegularExpression rowSplitter(QStringLiteral(R"(\\\\)"));

		for (const QString &rawRow : body.split(rowSplitter)) {
			QString row = rawRow.trimmed();
			row.remove(QStringLiteral("\\noalign{}"));
			row = row.trimmed();

			if (! row.isEmpty())
				rows.append(row);
		}

		if (rows.isEmpty())
			return {};

		int columnCount = 0;
		QStringList separators;
		QStringList renderedRows = renderMergedRows(rows, columnCount, separators);

		if (tableMode == QStringLiteral("tuacktable")) {
			for (QString &row : renderedRows)
				row = stripMinipage(row);

			const QString header = QStringLiteral("\\statementtableheaderstrut ") + renderedRows.first();
			QStringList bodyText;
			QStringList multiPageBodyText;

			for (int i = 1; i < renderedRows.size(); i++) {
				QString separator = separators.at(i);
				separator.replace(QStringLiteral("\\hline"),
				                  QStringLiteral("\\cline{1-%1}").arg(columnCount));
				bodyText.append(renderedRows.at(i) + QStringLiteral(" \\\\ ") + separator);

				if (i + 1 == renderedRows.size())
					multiPageBodyText.append(renderedRows.at(i));
				else
					multiPageBodyText.append(renderedRows.at(i) + QStringLiteral(" \\\\ ") + separator);
			}

			const QString onePage = QStringLiteral("\\begin{statementtable}[%1]{%2}\n%3\n\\end{statementtable}")
			                            .arg(columnCount)
			                            .arg(header, bodyText.join(QChar('\n')));
			const QString multiPage =
			    QStringLiteral("\\par\\begingroup\n"
			                   "\\linespread{1.0}\\selectfont\n"
			                   "\\renewcommand{\\arraystretch}{1.3}%\n"
			                   "\\setlength{\\LTleft}{\\fill}\\setlength{\\LTright}{\\fill}%\n"
			                   "\\begin{longtable}{@{}c*{%1}{|c}@{}}\n"
			                   "\\noalign{\\global\\arrayrulewidth=2pt}\\cline{1-%2}%\n"
			                   "\\noalign{\\global\\arrayrulewidth=0.4pt}%\n"
			                   "%3\\\\\n"
			                   "\\noalign{\\global\\arrayrulewidth=1pt}\\cline{1-%2}%\n"
			                   "\\noalign{\\global\\arrayrulewidth=0.4pt}\\endfirsthead\n"
			                   "\\noalign{\\global\\arrayrulewidth=2pt}\\cline{1-%2}%\n"
			                   "\\noalign{\\global\\arrayrulewidth=0.4pt}%\n"
			                   "%3\\\\\n"
			                   "\\noalign{\\global\\arrayrulewidth=1pt}\\cline{1-%2}%\n"
			                   "\\noalign{\\global\\arrayrulewidth=0.4pt}\\endhead\n"
			                   "%4\n"
			                   "\\\\\n"
			                   "\\noalign{\\global\\arrayrulewidth=2pt}\\cline{1-%2}\n"
			                   "\\end{longtable}\n"
			                   "\\endgroup\\par")
			        .arg(columnCount - 1)
			        .arg(columnCount)
			        .arg(header, multiPageBodyText.join(QChar('\n')));
			return wrapTable(onePage, multiPage, tableSkip);
		}

		QString tableSpec;
		QString overviewTableSpec;

		if (columnCount == 1) {
			tableSpec = QStringLiteral("|p{3.0cm}|");
			overviewTableSpec = QStringLiteral("|X|");
		} else {
			const QString otherColumn =
			    QStringLiteral("p{\\dimexpr(\\textwidth-3cm)/%1-2\\tabcolsep\\relax}").arg(columnCount - 1);
			const QString alignments = QString(columnDefinition).remove(QStringLiteral("@{}"));
			QStringList otherColumns;
			QStringList overviewColumns;

			for (int columnIndex = 1; columnIndex < columnCount; columnIndex++) {
				const QChar alignment =
				    columnIndex < alignments.length() ? alignments.at(columnIndex) : QChar('l');
				QString overviewColumn = QStringLiteral("X");
				QString multiPageColumn = otherColumn;

				if (alignment == QChar('c')) {
					overviewColumn.prepend(QStringLiteral(">{\\centering\\arraybackslash}"));
					multiPageColumn.prepend(QStringLiteral(">{\\centering\\arraybackslash}"));
				} else if (alignment == QChar('r')) {
					overviewColumn.prepend(QStringLiteral(">{\\raggedleft\\arraybackslash}"));
					multiPageColumn.prepend(QStringLiteral(">{\\raggedleft\\arraybackslash}"));
				}

				overviewColumns.append(overviewColumn);
				otherColumns.append(multiPageColumn);
			}

			tableSpec = QStringLiteral("|p{3.0cm}|") + otherColumns.join(QChar('|')) + QStringLiteral("|");
			overviewTableSpec =
			    QStringLiteral("|p{3.0cm}|") + overviewColumns.join(QStringLiteral("|")) + QStringLiteral("|");
		}

		const QString header = renderedRows.first();
		QStringList bodyText;

		for (int i = 1; i < renderedRows.size(); i++)
			bodyText.append(renderedRows.at(i) + QStringLiteral(" \\\\ ") + separators.at(i));

		// 导览区表格的基线偏移量：中文字形在基线上方比下方高出一截，略微压低才显得居中。
		const QString overviewPrologue = QStringLiteral("\\begingroup\\statementtablestrut{0.375em}%\n"
		                                                "\\statementoverviewtextttsetup\n");
		const QString onePage = overviewPrologue +
		                        QStringLiteral("\\begin{tabularx}{\\textwidth}{%1}\n\\hline\n%2 \\\\ %3\n%4\n"
		                                       "\\end{tabularx}\n\\endgroup")
		                            .arg(overviewTableSpec, header, separators.first(), bodyText.join(QChar('\n')));
		const QString multiPage =
		    overviewPrologue +
		    QStringLiteral("\\setlength{\\LTleft}{\\fill}\\setlength{\\LTright}{\\fill}%\n"
		                   "\\setlength{\\LTpre}{0pt}\\setlength{\\LTpost}{0pt}%\n"
		                   "\\begin{longtable}{%1}\n\\hline\n%2 \\\\ %3\n\\endfirsthead\n\\hline\n%2 \\\\ %3\n"
		                   "\\endhead\n%4\n\\end{longtable}\n\\endgroup")
		        .arg(tableSpec, header, separators.first(), bodyText.join(QChar('\n')));
		return wrapTable(onePage, multiPage, tableSkip);
	}

	QString sanitizeLatex(const QString &source, const QString &tableMode, bool insertPageBreaks,
	                      const QString &tableSkip) {
		QString text = unwrapPassthroughInline(source);
		text.remove(QRegularExpression(QStringLiteral(R"(\\label\{[^}]+\})")));
		text.remove(QStringLiteral("\\begin{Shaded}"));
		text.remove(QStringLiteral("\\end{Shaded}"));
		text.replace(QStringLiteral("\\begin{verbatim}"), QStringLiteral("\\begin{lstlisting}"));
		text.replace(QStringLiteral("\\end{verbatim}"), QStringLiteral("\\end{lstlisting}"));
		text.remove(QRegularExpression(QStringLiteral(R"(,\s*alt=\{[^{}]*\})")));
		text.remove(QRegularExpression(QStringLiteral(R"(alt=\{[^{}]*\})")));
		text.remove(QStringLiteral("{\\def\\LTcaptype{none} % do not increment counter"));
		text.replace(QRegularExpression(QStringLiteral(R"(\\end\{longtable\}\s*\})")),
		             QStringLiteral("\\end{longtable}"));
		text.replace(QRegularExpression(QStringLiteral(R"(\\\((.*?)\\\))"),
		                                QRegularExpression::DotMatchesEverythingOption),
		             QStringLiteral("$\\1$"));
		text.replace(QRegularExpression(QStringLiteral(R"(\\\[(.*?)\\\])"),
		                                QRegularExpression::DotMatchesEverythingOption),
		             QStringLiteral("$$\\1$$"));
		text.replace(QRegularExpression(QStringLiteral(
		                 R"(\\begin\{center\}\s*\\rule\{[^{}]*\}\{[^{}]*\}\s*\\end\{center\})")),
		             QStringLiteral("\n\\statementhr\n"));

		if (insertPageBreaks)
			text.replace(QStringLiteral("\\section{"), QStringLiteral("\n\\newpage\\section{"));

		{
			const QStringList lines = text.split(QChar('\n'));
			QStringList filtered;

			for (const QString &line : lines)
				if (! line.trimmed().startsWith(QStringLiteral("\\def\\labelenum")))
					filtered.append(line);

			text = filtered.join(QChar('\n'));
		}

		text.remove(QStringLiteral("\\tightlist"));
		text.replace(QStringLiteral("\\textbf{"), QStringLiteral("\\bolddot{"));

		text.replace(QRegularExpression(QStringLiteral(R"(\\subparagraph\{((?:[^{}]|\{[^{}]*\})*)\})")),
		             QStringLiteral("\n\\1\n"));
		text.replace(QRegularExpression(QStringLiteral(R"(\\paragraph\{((?:[^{}]|\{[^{}]*\})*)\})")),
		             QStringLiteral("\n\\noindent\\textbf{\\1}\\par\n"));

		const QString beginToken = QStringLiteral("\\begin{longtable}");
		const QString endToken = QStringLiteral("\\end{longtable}");
		QStringList pieces;
		int start = 0;

		while (true) {
			const int pos = text.indexOf(beginToken, start);

			if (pos < 0) {
				pieces.append(text.mid(start));
				break;
			}

			pieces.append(text.mid(start, pos - start));
			const int end = text.indexOf(endToken, pos);

			if (end < 0) {
				pieces.append(text.mid(pos));
				break;
			}

			const QString block = text.mid(pos, end - pos + endToken.length());
			pieces.append(convertLongtableBlock(block, tableMode, tableSkip));
			start = end + endToken.length();
		}

		text = pieces.join(QString());

		static const QRegularExpression standaloneImage(
		    QStringLiteral(R"((?m)^[ \t]*(\\pandocbounded\{\\includegraphics(?:\[[^\]]*\])?\{[^\n{}]*\}\})[ \t]*\n?)"));
		static const QRegularExpression figureBlock(
		    QStringLiteral(R"((\\pandocbounded\{\\includegraphics(?:\[[^\]]*\])?\{[^\n{}]*\}\}))"));
		static const QRegularExpression captionText(QStringLiteral(R"(\\caption\{([^{}]*)\})"));
		static const QRegularExpression figureEnvironment(
		    QStringLiteral(R"((\n?\\begin\{figure\}.*?\\end\{figure\}))"),
		    QRegularExpression::DotMatchesEverythingOption);

		auto centerWrap = [](QString segment) {
			QString result;
			int position = 0;
			QRegularExpressionMatchIterator it = standaloneImage.globalMatch(segment);

			while (it.hasNext()) {
				const QRegularExpressionMatch matched = it.next();
				result += segment.mid(position, matched.capturedStart() - position);
				result += QStringLiteral("\\begin{center}\n") + matched.captured(1) +
				          QStringLiteral("\n\\end{center}\n");
				position = matched.capturedEnd();
			}

			result += segment.mid(position);
			return result;
		};

		auto unnumberedFigure = [](QString block) {
			const QRegularExpressionMatch image = figureBlock.match(block);

			if (! image.hasMatch())
				return block;

			QStringList lines = {QStringLiteral("\\begin{center}"), image.captured(1), QStringLiteral("\\par")};
			const QRegularExpressionMatch caption = captionText.match(block);

			if (caption.hasMatch() && ! caption.captured(1).trimmed().isEmpty()) {
				lines.append(QStringLiteral("\\vspace{0.6em}"));
				lines.append(caption.captured(1));
			}

			lines.append(QStringLiteral("\\end{center}"));
			return lines.join(QChar('\n')) + QChar('\n');
		};

		QString imageResult;
		const QStringList parts = splitKeepingCaptures(text, figureEnvironment);

		for (const QString &part : parts) {
			if (part.trimmed().startsWith(QStringLiteral("\\begin{figure}")))
				imageResult += unnumberedFigure(part);
			else
				imageResult += centerWrap(part);
		}

		text = imageResult;
		text.replace(tildeToken(), QStringLiteral("$\\sim$"));
		return restoreCjkQuotes(text);
	}

	struct ToolChain {
		QString pandoc;
		QString xelatex;
		QStringList listingsArgs;
	};

	struct FlagGuard {
		std::atomic<bool> &flag;
		explicit FlagGuard(std::atomic<bool> &value) : flag(value) { flag.store(true); }
		~FlagGuard() { flag.store(false); }
	};

	int runTool(const QString &program, const QStringList &arguments, const QString &workingDirectory,
	            const QByteArray &input, QByteArray *output, QByteArray *errors) {
		QProcess process;
		Lemon::common::suppressConsoleWindow(process);

		if (! workingDirectory.isEmpty())
			process.setWorkingDirectory(workingDirectory);

		process.setProcessChannelMode(QProcess::SeparateChannels);
		process.start(program, arguments);

		if (! process.waitForStarted(15000))
			return -1;

		if (! input.isEmpty())
			process.write(input);

		process.closeWriteChannel();

		if (! process.waitForFinished(-1)) {
			process.kill();
			process.waitForFinished(3000);
			return -1;
		}

		if (output)
			*output = process.readAllStandardOutput();

		if (errors)
			*errors = process.readAllStandardError();

		return process.exitCode();
	}

	QStringList pandocListingsArgs(const QString &pandoc) {
		const QStringList candidates = {QStringLiteral("--syntax-highlighting=idiomatic"), QStringLiteral("--listings")};

		for (const QString &candidate : candidates) {
			QByteArray out;
			QByteArray err;
			const int code = runTool(pandoc,
			                         {QStringLiteral("-f"), QStringLiteral("markdown"), QStringLiteral("-t"),
			                          QStringLiteral("latex"), candidate},
			                         QString(), QByteArray(), &out, &err);

			if (code == 0)
				return {candidate};
		}

		return {QStringLiteral("--listings")};
	}

	bool pandocToLatex(const ToolChain &tools, const QString &markdown, const QString &workingDirectory,
	                   QString &latex, QString *error) {
		QStringList args = {QStringLiteral("-f"), QStringLiteral("markdown+lists_without_preceding_blankline"),
		                    QStringLiteral("-t"), QStringLiteral("latex"), QStringLiteral("--wrap=none")};
		args += tools.listingsArgs;
		const QString preprocessedMarkdown = preprocessEmphasis(markdown);

		QByteArray out;
		QByteArray err;
		const int code =
		    runTool(tools.pandoc, args, workingDirectory, preprocessedMarkdown.toUtf8(), &out, &err);

		if (code != 0) {
			if (error)
				*error = QString::fromLocal8Bit(err).trimmed();

			return false;
		}

		latex = QString::fromUtf8(out);
		latex.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
		latex.replace(QChar('\r'), QChar('\n'));
		return true;
	}

	QString normalizeSourceText(const QString &rawText) {
		QString text = rawText;
		text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
		text.replace(QChar('\r'), QChar('\n'));

		if (! text.isEmpty() && text.at(0) == QChar(0xfeff))
			text.remove(0, 1);

		return text;
	}

	QMap<QString, QString> parseMarkdownMetadata(const QString &rawText, QString &body) {
		QMap<QString, QString> metadata;
		QString text = rawText;
		text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
		text.replace(QChar('\r'), QChar('\n'));

		if (! text.isEmpty() && text.at(0) == QChar(0xfeff))
			text.remove(0, 1);

		body = rawText;

		if (! text.startsWith(QStringLiteral("---\n")))
			return metadata;

		const QStringList lines = text.split(QChar('\n'));

		if (lines.size() < 3 || lines.first().trimmed() != QStringLiteral("---"))
			return metadata;

		int endIndex = -1;

		for (int i = 1; i < lines.size(); i++)
			if (lines.at(i).trimmed() == QStringLiteral("---")) {
				endIndex = i;
				break;
			}

		if (endIndex < 0)
			return metadata;

		QStringList header;

		for (int i = 1; i < endIndex; i++)
			header.append(lines.at(i));

		QStringList rest;

		for (int i = endIndex + 1; i < lines.size(); i++)
			rest.append(lines.at(i));

		for (const QString &rawLine : header) {
			const int colon = rawLine.indexOf(QChar(':'));

			if (colon < 0)
				continue;

			QString value = rawLine.mid(colon + 1).trimmed();

			if (value.length() >= 2 &&
			    ((value.startsWith(QChar('"')) && value.endsWith(QChar('"'))) ||
			     (value.startsWith(QChar('\'')) && value.endsWith(QChar('\'')))))
				value = value.mid(1, value.length() - 2);

			metadata.insert(rawLine.left(colon).trimmed().toLower(), value);
		}

		body = rest.join(QChar('\n'));
		return metadata;
	}

	QMap<QString, QString> extractNamedSections(const QString &text, QString &cleaned) {
		static const QRegularExpression pattern(
		    QStringLiteral(R"(<!--\s*SECTION:\s*(?<name>[A-Za-z0-9_\-]+)\s*-->\s*(?<body>.*?)\s*<!--\s*END:\s*\k<name>\s*-->)"),
		    QRegularExpression::DotMatchesEverythingOption | QRegularExpression::CaseInsensitiveOption);
		QMap<QString, QString> sections;
		cleaned = text;
		QStringList pieces;
		int position = 0;
		QRegularExpressionMatchIterator it = pattern.globalMatch(text);

		while (it.hasNext()) {
			const QRegularExpressionMatch matched = it.next();
			const QString name = matched.captured(QStringLiteral("name")).trimmed().toLower();
			sections.insert(name, matched.captured(QStringLiteral("body")).trimmed());
			pieces.append(text.mid(position, matched.capturedStart() - position));
			pieces.append(userSectionMarkers().value(name, QStringLiteral("[%1]").arg(name)) + QChar('\n'));
			position = matched.capturedEnd();
		}

		pieces.append(text.mid(position));
		cleaned = pieces.join(QString()).trimmed();
		return sections;
	}

	QString renderMarkdownInline(const ToolChain &tools, const QString &value) {
		QString text = value;
		text.replace(QChar('\r'), QChar(' '));
		text.replace(QChar('\n'), QChar(' '));
		text = text.trimmed();

		if (text.isEmpty())
			return {};

		QString latex;

		if (! pandocToLatex(tools, metaSentinel() + maskTildes(normalizeInlineMath(text)) + QStringLiteral("\n"),
		                    QString(), latex, nullptr))
			return texEscape(value);

		latex = latex.trimmed();

		if (! latex.startsWith(metaSentinel()))
			return texEscape(value);

		latex = latex.mid(metaSentinel().length());
		latex = unwrapPassthroughInline(latex);
		latex.remove(QStringLiteral("\\tightlist"));
		latex.replace(QRegularExpression(QStringLiteral(R"(\s*\n\s*)")), QStringLiteral(" "));
		latex.replace(QStringLiteral("\\par"), QStringLiteral(" "));
		latex = latex.trimmed();
		latex.replace(tildeToken(), QStringLiteral("$\\sim$"));
		return restoreCjkQuotes(latex);
	}

	QString renderMarkdownSection(const ToolChain &tools, const QString &sectionText, const QString &tableMode,
	                              const QString &tableSkip, QString *error) {
		QString text = sectionText.trimmed();

		if (text.isEmpty())
			return {};

		text = stripCuteTableDirectives(text);
		text = normalizeBlockSeparation(text);
		text = normalizeInlineMath(text);
		text = expandEpigraphBlocks(text);
		text = maskTildes(text);

		QString latex;

		if (! pandocToLatex(tools, text + QStringLiteral("\n"), QString(), latex, error))
			return {};

		return sanitizeLatex(latex, tableMode, true, tableSkip).trimmed();
	}

	struct IcpcSampleBlock {
		int start{};
		int end{};
		QString id;
		bool input{};
		QStringList lines;
	};

	const QRegularExpression &sampleFenceOpeningPattern() {
		static const QRegularExpression re(QStringLiteral(R"(^ {0,3}(`{3,})(.*)$)"));
		return re;
	}

	// ```input1 / ```output1 的语言标记：编号可以是任意文字，例如 inputx。
	QString sampleFenceHeading(const QString &info) {
		static const QRegularExpression pattern(QStringLiteral(R"(^(input|output)([^\s`]+)$)"),
		                                        QRegularExpression::CaseInsensitiveOption);
		const QRegularExpressionMatch matched = pattern.match(info.trimmed());

		if (! matched.hasMatch())
			return {};

		const bool input = matched.captured(1).compare(QStringLiteral("input"), Qt::CaseInsensitive) == 0;
		return QStringLiteral("## 样例 %1 %2")
		    .arg(matched.captured(2), input ? QStringLiteral("输入") : QStringLiteral("输出"));
	}

	bool isSampleFenceClosing(const QString &line, int fenceLength) {
		int index = 0;

		while (index < line.size() && line.at(index) == QChar(' '))
			index++;

		if (index > 3)
			return false;

		int ticks = 0;

		while (index < line.size() && line.at(index) == QChar('`')) {
			index++;
			ticks++;
		}

		while (index < line.size() && line.at(index) == QChar(' '))
			index++;

		return ticks >= fenceLength && index == line.size();
	}

	// 在导出时把样例快捷代码块展开成正式的小节标题，statement.md 里保留作者写的
	// ```input1 原样，只有生成的 .tex 才看到「样例 1 输入」这样的文字。
	QString expandSampleFences(const QString &text) {
		const QStringList lines = text.split(QChar('\n'));
		QStringList out;
		out.reserve(lines.size());
		int fenceLength = 0;

		for (const QString &line : lines) {
			if (fenceLength > 0) {
				out.append(line);

				if (isSampleFenceClosing(line, fenceLength))
					fenceLength = 0;

				continue;
			}

			const QRegularExpressionMatch opened = sampleFenceOpeningPattern().match(line);
			const QString heading = opened.hasMatch() ? sampleFenceHeading(opened.captured(2)) : QString();

			if (heading.isEmpty()) {
				out.append(line);

				if (opened.hasMatch())
					fenceLength = opened.captured(1).length();

				continue;
			}

			if (! out.isEmpty() && ! out.last().trimmed().isEmpty())
				out.append(QString());

			out.append(heading);
			out.append(QString());
			out.append(opened.captured(1) + QStringLiteral("text"));
			fenceLength = opened.captured(1).length();
		}

		return out.join(QChar('\n'));
	}

	bool parseIcpcSampleHeading(const QString &line, QString &id, bool &input) {
		static const QRegularExpression pattern(
		    QStringLiteral(R"(^(?:#{2,6})[ \t]+(?:样例|Sample)[ \t]+(\S+)[ \t]+(输入|输出|Input|Output)[ \t]*$)"),
		    QRegularExpression::CaseInsensitiveOption);
		const QRegularExpressionMatch matched = pattern.match(line.trimmed());

		if (! matched.hasMatch())
			return false;

		id = matched.captured(1).toLower();
		const QString direction = matched.captured(2);
		input = direction.compare(QStringLiteral("输出"), Qt::CaseInsensitive) != 0 &&
		        direction.compare(QStringLiteral("output"), Qt::CaseInsensitive) != 0;
		return true;
	}

	bool parseIcpcSampleBlock(const QStringList &lines, int start, IcpcSampleBlock &block) {
		static const QRegularExpression openingFence(QStringLiteral(R"(^ {0,3}(`{3,})(.*)$)"));
		QString id;
		bool input = false;
		int fenceLine = start;

		if (! parseIcpcSampleHeading(lines.at(start), id, input))
			return false;

		fenceLine++;

		while (fenceLine < lines.size() && lines.at(fenceLine).trimmed().isEmpty())
			fenceLine++;

		if (fenceLine >= lines.size())
			return false;

		const QRegularExpressionMatch opened = openingFence.match(lines.at(fenceLine));

		if (! opened.hasMatch())
			return false;

		const QString fence = opened.captured(1);

		int closingLine = fenceLine + 1;

		for (; closingLine < lines.size(); closingLine++) {
			const QString &line = lines.at(closingLine);
			int index = 0;

			while (index < line.size() && line.at(index) == QChar(' '))
				index++;

			if (index > 3)
				continue;

			int ticks = 0;

			while (index + ticks < line.size() && line.at(index + ticks) == QChar('`'))
				ticks++;

			if (ticks < fence.size())
				continue;

			index += ticks;

			while (index < line.size() && line.at(index) == QChar(' '))
				index++;

			if (index == line.size())
				break;
		}

		if (closingLine >= lines.size())
			return false;

		block.start = start;
		block.end = closingLine;
		block.id = id;
		block.input = input;
		block.lines = lines.mid(fenceLine + 1, closingLine - fenceLine - 1);
		return true;
	}

	QString renderIcpcSampleLine(const QString &line) {
		QString result = QStringLiteral("\\icpccodeline{");

		for (uint codePoint : line.toUcs4())
			result += QStringLiteral("\\char\"%1\\allowbreak{}").arg(QString::number(codePoint, 16).toUpper());

		result += QChar('}');
		return result;
	}

	// 样例首尾的空行只是书写习惯，去掉后表格里不会多出空行。
	QStringList sampleContentLines(const QString &content) {
		QStringList lines = content.split(QChar('\n'), Qt::KeepEmptyParts);

		while (! lines.isEmpty() && lines.first().trimmed().isEmpty())
			lines.removeFirst();

		while (! lines.isEmpty() && lines.last().trimmed().isEmpty())
			lines.removeLast();

		return lines;
	}

	// 样例编号沿用作者写的样例号（如 `## 样例 2 输入`），非数字编号时退回顺次编号。
	QString icpcSampleLabel(const QString &id, int index) {
		static const QRegularExpression digits(QStringLiteral("^[0-9]+$"));

		if (! id.isEmpty() && digits.match(id).hasMatch())
			return id;

		return QString::number(index);
	}

	QString renderIcpcSampleTable(const QList<IcpcSampleBlock> &blocks) {
		struct SamplePair {
			QString input;
			QString output;
			bool hasInput{false};
			bool hasOutput{false};
		};

		QMap<QString, SamplePair> pairs;
		QStringList order;

		for (const IcpcSampleBlock &block : blocks) {
			if (! pairs.contains(block.id))
				order.append(block.id);

			SamplePair &pair = pairs[block.id];

			if ((block.input && pair.hasInput) || (! block.input && pair.hasOutput))
				return {};

			if (block.input) {
				pair.input = block.lines.join(QChar('\n'));
				pair.hasInput = true;
			} else {
				pair.output = block.lines.join(QChar('\n'));
				pair.hasOutput = true;
			}
		}

		for (const QString &id : order)
			if (! pairs.value(id).hasInput || ! pairs.value(id).hasOutput)
				return {};

		// 所有样例合成一张表：每组样例前一行写「Input x / Output x」，下面一行是内容。
		QString result = QStringLiteral("\\begin{icpcsampletable}\n");

		for (int i = 0; i < order.size(); i++) {
			const QString &id = order.at(i);
			const SamplePair &pair = pairs.value(id);

			result += QStringLiteral("\\icpcsampleheadrow{%1}\n").arg(icpcSampleLabel(id, i + 1));

			for (const QString &line : sampleContentLines(pair.input))
				result += line.isEmpty() ? QStringLiteral("\\icpcsampleempty\n")
				                         : renderIcpcSampleLine(line) + QChar('\n');

			result += QStringLiteral("&\n");

			for (const QString &line : sampleContentLines(pair.output))
				result += line.isEmpty() ? QStringLiteral("\\icpcsampleempty\n")
				                         : renderIcpcSampleLine(line) + QChar('\n');

			result += QStringLiteral("\\\\\\hline\n");
		}

		result += QStringLiteral("\\end{icpcsampletable}");
		return result;
	}

	QString convertIcpcSampleTables(const QString &text) {
		QStringList lines = text.split(QChar('\n'));
		QStringList result;
		int index = 0;

		while (index < lines.size()) {
			IcpcSampleBlock first;

			if (! parseIcpcSampleBlock(lines, index, first)) {
				result.append(lines.at(index++));
				continue;
			}

			QList<IcpcSampleBlock> blocks = {first};
			int end = first.end;
			int cursor = end + 1;

			while (cursor < lines.size()) {
				int next = cursor;

				while (next < lines.size() && lines.at(next).trimmed().isEmpty())
					next++;

				IcpcSampleBlock block;

				if (next >= lines.size() || ! parseIcpcSampleBlock(lines, next, block))
					break;

				blocks.append(block);
				end = block.end;
				cursor = end + 1;
			}

			const QString table = renderIcpcSampleTable(blocks);

			if (table.isEmpty()) {
				for (int line = index; line <= end; line++)
					result.append(lines.at(line));
			} else {
				result.append(table);
			}

			index = end + 1;
		}

		return result.join(QChar('\n'));
	}

	QString addSubmissionTitle(const QString &sectionKey, const QString &rendered, const QString &templateName) {
		if (rendered.isEmpty() || ! isNoiTemplate(templateName))
			return rendered;

		const QString title = sectionKey == QStringLiteral("submission_filename")
		                          ? QStringLiteral("提交源程序文件名")
		                          : QStringLiteral("编译选项");
		const QString skip = QStringLiteral("\\statementoverviewtableskip");
		return QStringLiteral("\\noindent{}\\hspace{2em}") + title + QStringLiteral("\\par\\addvspace{") + skip +
		       QStringLiteral("}%\n") + rendered + QStringLiteral("\n\\par\\addvspace{") + skip + QStringLiteral("}%");
	}

	bool buildTexFromMarkdown(const ToolChain &tools, const QString &markdown, const QString &templateName,
	                          QString &generatedLatex, QMap<QString, QString> &metadata,
	                          QMap<QString, QString> &namedSections, QString *error) {
		QString body;
		metadata = parseMarkdownMetadata(markdown, body);
		namedSections = extractNamedSections(body, body);
		const StatementProblem::HeadingStyle headingStyle =
		    isCompetitiveTemplate(templateName) ? StatementProblem::HeadingStyle::Ccpc
		                                       : StatementProblem::HeadingStyle::Parenthesized;
		body = StatementDocument::renderProblemTitleMarkers(body, headingStyle);
		bool hasProblemMarkers = false;
		body = replaceProblemMarkers(body, hasProblemMarkers);
		body = stripCuteTableDirectives(body);
		body = expandSampleFences(body);
		body = normalizeBlockSeparation(body);
		body = normalizeInlineMath(body);
		body = expandEpigraphBlocks(body);
		body = maskTildes(body);
		body = expandProinfoBlocks(body, isCompetitiveTemplate(templateName));

		if (templateName == QStringLiteral("icpc"))
			body = convertIcpcSampleTables(body);

		if (! pandocToLatex(tools, body, QString(), generatedLatex, error))
			return false;

		generatedLatex = sanitizeLatex(generatedLatex, QStringLiteral("tuacktable"), ! hasProblemMarkers,
		                               QStringLiteral("\\statementtableskip"));
		return true;
	}

	bool injectTemplate(const ToolChain &tools, const QString &templatePath, const QString &templateName,
	                    const QString &generatedText, const QMap<QString, QString> &metadata,
	                    const QMap<QString, QString> &namedSections, QString &outTex, QString *error) {
		QFile file(templatePath);

		if (! file.open(QIODevice::ReadOnly | QIODevice::Text)) {
			if (error)
				*error = QStringLiteral("Cannot read template: %1").arg(templatePath);

			return false;
		}

		const QString templateText = QString::fromUtf8(file.readAll());
		file.close();
		const int begin = templateText.indexOf(QStringLiteral("\\begin{document}"));
		const int end = templateText.indexOf(QStringLiteral("\\end{document}"));

		if (begin < 0 || end < 0) {
			if (error)
				*error = QStringLiteral("Template %1 has no \\begin{document}/\\end{document}.").arg(templatePath);

			return false;
		}

		const QString root = QDir::fromNativeSeparators(StatementBuilder::templateRoot());
		const QString templateDir = root + QChar('/') + templateName + QChar('/');
		QString preamble = templateText.left(begin);
		preamble.replace(QStringLiteral("./templates/"), root + QChar('/'));

		if (templateName == QStringLiteral("icpc")) {
			const QString fontPath = root + QStringLiteral("/fonts/");
			preamble.replace(QStringLiteral("\\usepackage{fontspec}"),
			                 QStringLiteral("\\usepackage{fontspec}\n"
			                                "\\def\\statementtemplatefontpath{\\detokenize{%1}}\n")
			                     .arg(fontPath));
		}

		preamble += QString::fromUtf8(highlightPreamble());
		preamble += QStringLiteral("\n\\graphicspath{{%1}}\n").arg(templateDir);
		const QString codeFont = metadata.value(QStringLiteral("code_font")).trimmed();

		if (codeFont.isEmpty() || codeFont.compare(QStringLiteral("Fira Mono"), Qt::CaseInsensitive) == 0) {
			preamble += QStringLiteral("\\setmonofont[Path=%1, BoldFont={FiraMono-Medium-2.ttf}]{FiraMono-Regular-3.ttf}\n")
			                .arg(root + QStringLiteral("/fonts/"));
			// Fira Mono 的字面比正文大一圈，导览区表格里改用小一号字号才不会挤到边框上。
			preamble += QStringLiteral("\\renewcommand{\\statementoverviewcodesize}{\\small}\n");
		} else if (codeFont.compare(QStringLiteral("Consolas"), Qt::CaseInsensitive) == 0) {
			preamble += QStringLiteral("\\setmonofont{Consolas}\n");
		} else {
			if (error)
				*error = QObject::tr("Unsupported statement code font: %1").arg(codeFont);

			return false;
		}

		preamble += QStringLiteral("\\renewcommand{\\bigtitle}{%1}\n").arg(renderMarkdownInline(tools, metadata.value(QStringLiteral("title"))));
		const QString subtitle = renderMarkdownInline(tools, metadata.value(QStringLiteral("subtitle")));
		preamble += QStringLiteral("\\renewcommand{\\shorttitle}{%1}\n").arg(subtitle);
		const bool showSubtitleInHeader =
		    metadata.value(QStringLiteral("show_subtitle_in_header")).compare(QStringLiteral("true"),
		                                                                    Qt::CaseInsensitive) == 0 &&
		    ! subtitle.trimmed().isEmpty();
		preamble += showSubtitleInHeader ? QStringLiteral("\\statementsubtitleheaderenabledtrue\n")
		                                 : QStringLiteral("\\statementsubtitleheaderenabledfalse\n");
		preamble += QStringLiteral("\\renewcommand{\\statementsubtitleheader}{%1}\n")
		                .arg(showSubtitleInHeader ? QStringLiteral("\\ \\shorttitle") : QString());
		preamble += QStringLiteral("\\renewcommand{\\myday}{%1}\n").arg(renderMarkdownInline(tools, metadata.value(QStringLiteral("day"))));
		preamble += QStringLiteral("\\renewcommand{\\mydate}{%1}\n").arg(renderMarkdownInline(tools, metadata.value(QStringLiteral("date"))));

		QString templatePrefix = templateText.mid(begin, end - begin);
		templatePrefix.remove(QStringLiteral("\\begin{document}"));
		templatePrefix.remove(QStringLiteral("\\end{document}"));

		QMap<QString, QString> renderedSections;

		for (auto it = userSectionMarkers().constBegin(); it != userSectionMarkers().constEnd(); ++it) {
			const bool overview = it.key() == QStringLiteral("overview_table") ||
			                      it.key() == QStringLiteral("submission_filename") ||
			                      it.key() == QStringLiteral("compile_options");
			const QString tableMode = overview ? QStringLiteral("fixed-first-column") : QStringLiteral("tuacktable");
			const QString tableSkip = overview ? QStringLiteral("\\statementoverviewtableskip")
			                                   : QStringLiteral("\\statementtableskip");
			renderedSections.insert(it.key(), renderMarkdownSection(tools, namedSections.value(it.key()), tableMode,
			                                                       tableSkip, error));

			if (error && ! error->isEmpty())
				return false;
		}

		for (const QString &key : noiOnlySections())
			renderedSections.insert(key, addSubmissionTitle(key, renderedSections.value(key), templateName));

		QString generated = generatedText;

		for (auto it = userSectionMarkers().constBegin(); it != userSectionMarkers().constEnd(); ++it) {
			const QString key = it.key();
			const QString marker = it.value();
			const QString rendered = renderedSections.value(key).trimmed();
			const bool inTemplate = templatePrefix.contains(marker);
			const bool inGenerated = generated.contains(marker);

			if ((templateName == QStringLiteral("ccpc") && ccpcSkippedSections().contains(key)) ||
			    (templateName == QStringLiteral("icpc") && icpcSkippedSections().contains(key))) {
				templatePrefix.remove(marker);
				generated.remove(marker);
				continue;
			}

			if (noiOnlySections().contains(key) && ! isNoiTemplate(templateName)) {
				generated.remove(marker);
				continue;
			}

			const QString commentNote =
			    QStringLiteral("% %1 omitted by build (no user-provided section)\n").arg(marker);

			if (inTemplate && inGenerated) {
				if (! rendered.isEmpty()) {
					templatePrefix.replace(marker, rendered);
					generated.remove(marker);
				} else {
					templatePrefix.replace(marker, commentNote);
					generated.remove(marker);
				}
			} else if (inTemplate) {
				if (! rendered.isEmpty())
					templatePrefix.replace(marker, rendered);
				else
					templatePrefix.replace(marker, commentNote);
			} else if (inGenerated) {
				if (! rendered.isEmpty())
					generated.replace(marker, rendered);
				else
					generated.replace(marker, commentNote);
			}
		}

		outTex = preamble + QStringLiteral("\n\\begin{document}\n") + templatePrefix + QStringLiteral("\n") +
		         generated + QStringLiteral("\n\\end{document}\n");
		return true;
	}

	void patchImageSupport(QString &outTex, const QStringList &imageDirs) {
		QString graphics;

		for (const QString &dir : imageDirs) {
			const QFileInfo info(dir);

			if (info.isDir())
				graphics += QChar('{') + QDir::fromNativeSeparators(info.absoluteFilePath()) + QChar('}');
		}

		const QString block =
		    QStringLiteral("\n% ---- statement extras (injected by LemonLime) ----\n"
		                   "\\makeatletter\n"
		                   "\\newsavebox{\\pandoc@box}\n"
		                   "% 图片默认按原尺寸的一半排版；缩半后仍超出版心时再压到版心宽度。\n"
		                   "\\newcommand{\\pandocbounded}[1]{%\n"
		                   "  \\savebox{\\pandoc@box}{#1}%\n"
		                   "  \\ifdim\\wd\\pandoc@box>2\\linewidth\n"
		                   "    \\resizebox{\\linewidth}{!}{\\usebox{\\pandoc@box}}%\n"
		                   "  \\else\\scalebox{0.5}{\\usebox{\\pandoc@box}}\\fi}\n"
		                   "% 引言：整块靠右，正文左对齐，末尾一条细线，出处右对齐。\n"
		                   "\\newenvironment{statementepigraph}[1]{%\n"
		                   "  \\par\\addvspace{\\medskipamount}%\n"
		                   "  \\noindent\\hspace*{\\fill}\\begin{minipage}{0.4\\linewidth}\\raggedright\n"
		                   "  \\def\\statementepigraph@author{#1}%\n"
		                   "}{%\n"
		                   "  \\par\\nobreak\\nointerlineskip\\vspace{0.35em}%\n"
		                   "  \\noindent\\rule{\\linewidth}{0.4pt}\\par\n"
		                   "  \\ifx\\statementepigraph@author\\@empty\\else\n"
		                   "    \\nointerlineskip\\vspace{0.4em}%\n"
		                   "    \\raggedleft\\statementepigraph@author\\par\n"
		                   "  \\fi\n"
		                   "  \\end{minipage}\\par\n"
		                   "  \\addvspace{\\medskipamount}%\n"
		                   "}\n"
		                   "\\makeatother\n"
		                   "\\graphicspath{%1}\n")
		        .arg(graphics);

		if (outTex.contains(block))
			return;

		outTex.replace(QStringLiteral("\\begin{document}"), block + QStringLiteral("\\begin{document}"), Qt::CaseSensitive);
	}

	QString analyzeLogFile(const QString &logPath) {
		QFile file(logPath);

		if (! file.exists() || ! file.open(QIODevice::ReadOnly))
			return QStringLiteral("No LaTeX log file found: %1").arg(logPath);

		const QStringList lines = QString::fromUtf8(file.readAll()).split(QChar('\n'));
		file.close();
		QStringList blocks;
		QStringList current;

		for (const QString &line : lines) {
			const QString stripped = line.trimmed();

			if (stripped.startsWith(QChar('!'))) {
				if (! current.isEmpty())
					blocks.append(current.join(QChar('\n')).trimmed());

				current = {line};
			} else if (! current.isEmpty()) {
				if (stripped.isEmpty()) {
					blocks.append(current.join(QChar('\n')).trimmed());
					current.clear();
				} else {
					current.append(line);
				}
			}
		}

		if (! current.isEmpty())
			blocks.append(current.join(QChar('\n')).trimmed());

		blocks.removeAll(QString());
		return blocks.join(QStringLiteral("\n\n"));
	}

	void removeSilently(const QString &path) { QFile::remove(path); }

	bool buildStatement(const ToolChain &tools, const QString &sourcePath, const QString &outputBase,
	                    const QString &templateName, const std::function<void(const QString &)> &log,
	                    QString &error) {
		const QFileInfo sourceInfo(sourcePath);

		if (! sourceInfo.exists()) {
			error = QStringLiteral("Statement markdown not found: %1").arg(sourcePath);
			return false;
		}

		QFile file(sourcePath);

		if (! file.open(QIODevice::ReadOnly)) {
			error = QStringLiteral("Cannot read %1").arg(sourcePath);
			return false;
		}

		const QString markdown = normalizeSourceText(QString::fromUtf8(file.readAll()));
		file.close();

		const QString templatePath = QStringLiteral("%1/%2/main.tex").arg(StatementBuilder::templateRoot(), templateName);

		if (! QFile::exists(templatePath)) {
			error = QStringLiteral("Template not found: %1").arg(templatePath);
			return false;
		}

		const QFileInfo outputInfo(outputBase);
		const QString outputDir = outputInfo.absolutePath();
		const QString jobName = outputInfo.fileName();
		const QString pdfPath = outputBase + QStringLiteral(".pdf");
		const QString logPath = outputBase + QStringLiteral(".log");
		const QString texPath = outputBase + QStringLiteral(".tex");

		QTemporaryDir temporary;

		if (! temporary.isValid()) {
			error = QStringLiteral("Cannot create a temporary directory for the statement build.");
			return false;
		}

		QMap<QString, QString> metadata;
		QMap<QString, QString> namedSections;
		QString generatedLatex;

		if (! buildTexFromMarkdown(tools, markdown, templateName, generatedLatex, metadata, namedSections, &error)) {
			if (error.isEmpty())
				error = QStringLiteral("pandoc failed to convert the statement markdown.");

			return false;
		}

		log(QStringLiteral("pandoc: markdown converted to LaTeX"));

		QString outTex;

		if (! injectTemplate(tools, templatePath, templateName, generatedLatex, metadata, namedSections, outTex,
		                     &error))
			return false;

		patchImageSupport(outTex, {sourceInfo.absolutePath(), outputDir,
		                           QStringLiteral("%1/%2").arg(StatementBuilder::templateRoot(), templateName)});

		const QString texFile = temporary.path() + QChar('/') + jobName + QStringLiteral(".tex");

		{
			QFile tex(texFile);

			if (! tex.open(QIODevice::WriteOnly | QIODevice::Text)) {
				error = QStringLiteral("Cannot write %1").arg(texFile);
				return false;
			}

			QTextStream stream(&tex);
			stream << outTex;
		}

		removeSilently(pdfPath);

		const QStringList args = {QStringLiteral("-interaction=nonstopmode"), QStringLiteral("-halt-on-error"),
		                          QStringLiteral("-output-directory"), outputDir, texFile};

		for (int pass = 0; pass < 2; pass++) {
			QByteArray out;
			QByteArray err;
			const int code = runTool(tools.xelatex, args, temporary.path(), QByteArray(), &out, &err);
			log(QStringLiteral("xelatex pass %1 finished with code %2").arg(pass + 1).arg(code));

			if (code != 0) {
				const QString report = analyzeLogFile(logPath);

				if (report.isEmpty())
					error = QStringLiteral("xelatex failed (exit code %1).").arg(code);
				else
					error = report;

				{
					QFile kept(texPath);

					if (kept.open(QIODevice::WriteOnly | QIODevice::Text)) {
						QTextStream stream(&kept);
						stream << outTex;
					}
				}

				return false;
			}
		}

		if (! QFile::exists(pdfPath)) {
			error = QStringLiteral("xelatex finished but %1 was not produced.").arg(pdfPath);
			return false;
		}

		for (const QString &suffix : {QStringLiteral(".aux"), QStringLiteral(".out"), QStringLiteral(".toc"),
		                              QStringLiteral(".lof"), QStringLiteral(".lot"), QStringLiteral(".bcf"),
		                              QStringLiteral(".run.xml"), QStringLiteral(".synctex.gz"),
		                              QStringLiteral(".fls"), QStringLiteral(".fdb_latexmk"), QStringLiteral(".blg"),
		                              QStringLiteral(".bbl"), QStringLiteral(".log"), QStringLiteral(".tex")})
			removeSilently(outputBase + suffix);

		return true;
	}
}

QStringList StatementBuilder::templateNames() {
	return {QStringLiteral("ccpc"), QStringLiteral("icpc"), QStringLiteral("noi")};
}

QString StatementBuilder::templateRoot() {
	static const QString cached = [] {
		const QStringList candidates = {
		    QCoreApplication::applicationDirPath() + QStringLiteral("/statement-templates"),
		    QCoreApplication::applicationDirPath() + QStringLiteral("/assets/statement-templates"),
		    QCoreApplication::applicationDirPath() + QStringLiteral("/../statement-templates"),
		    QCoreApplication::applicationDirPath() + QStringLiteral("/../assets/statement-templates"),
		};

		for (const QString &candidate : candidates) {
			const QFileInfo info(candidate);

			if (info.isDir() && QFile::exists(info.absoluteFilePath() + QStringLiteral("/noi/main.tex")))
				return QDir::fromNativeSeparators(info.absoluteFilePath());
		}

		return QString();
	}();
	return cached;
}

QString StatementBuilder::toolsReport() {
	const QString pandoc = QStandardPaths::findExecutable(QStringLiteral("pandoc"));
	const QString xelatex = QStandardPaths::findExecutable(QStringLiteral("xelatex"));
	QStringList missing;

	if (pandoc.isEmpty())
		missing.append(QStringLiteral("pandoc"));

	if (xelatex.isEmpty())
		missing.append(QStringLiteral("xelatex"));

	if (templateRoot().isEmpty())
		missing.append(QStringLiteral("statement-templates"));

	return missing.join(QStringLiteral(", "));
}

StatementBuilder::StatementBuilder(QObject *parent) : QObject(parent), templateName(QStringLiteral("noi")) {}

void StatementBuilder::setTemplate(const QString &name) {
	templateName = name == QStringLiteral("noi new") ? QStringLiteral("noi") : name;
}

void StatementBuilder::setSourceFile(const QString &path) { sourceFile = path; }

void StatementBuilder::setOutputBase(const QString &pathWithoutSuffix) { outputBase = pathWithoutSuffix; }

void StatementBuilder::log(const QString &message) { emit logMessage(message); }

void StatementBuilder::fail(const QString &message) { errorText = message; }

bool StatementBuilder::build() {
	errorText.clear();

	if (building.load()) {
		fail(tr("A statement build is already running."));
		return false;
	}

	FlagGuard guard(building);
	const QString root = templateRoot();

	if (root.isEmpty()) {
		fail(tr("Cannot find the statement templates (statement-templates)."));
		return false;
	}

	const QString pandoc = QStandardPaths::findExecutable(QStringLiteral("pandoc"));

	if (pandoc.isEmpty()) {
		fail(tr("pandoc not found in PATH."));
		return false;
	}

	const QString xelatex = QStandardPaths::findExecutable(QStringLiteral("xelatex"));

	if (xelatex.isEmpty()) {
		fail(tr("xelatex not found in PATH."));
		return false;
	}

	ToolChain tools;
	tools.pandoc = pandoc;
	tools.xelatex = xelatex;
	tools.listingsArgs = pandocListingsArgs(pandoc);

	log(tr("Building with template \"%1\" ...").arg(templateName));

	QString message;

	if (! buildStatement(tools, sourceFile, outputBase, templateName,
	                     [this](const QString &line) { log(line); }, message)) {
		fail(message.isEmpty() ? tr("Building the statement PDF failed.") : message);
		return false;
	}

	log(tr("Statement PDF written to %1").arg(outputBase + QStringLiteral(".pdf")));
	return true;
}
