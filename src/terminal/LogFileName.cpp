#include "terminal/LogFileName.h"

#include <QDir>
#include <QFileInfo>

namespace st::terminal {

namespace {

QString safePart(const QString& text, const QString& fallback) {
    QString out;
    out.reserve(text.size());
    for (const QChar ch : text) {
        const bool ok = ch.isLetterOrNumber() || ch == QLatin1Char('-') || ch == QLatin1Char('_') || ch == QLatin1Char('.') ||
                        ch == QLatin1Char('@');
        out += ok ? ch : QLatin1Char('_');
    }
    while (out.contains(QStringLiteral("__"))) out.replace(QStringLiteral("__"), QStringLiteral("_"));
    while (out.startsWith(QLatin1Char('.'))) out.remove(0, 1);  // no hidden files, no ".." components
    out = out.left(80);
    return out.isEmpty() ? fallback : out;
}

QString two(int v) { return QStringLiteral("%1").arg(v, 2, 10, QLatin1Char('0')); }

}  // namespace

QString expandLogFileName(const QString& pattern, const QString& host, const QString& session, const QDateTime& when) {
    QString out;
    for (qsizetype i = 0; i < pattern.size(); ++i) {
        const QChar c = pattern[i];
        if (c != QLatin1Char('%') || i + 1 >= pattern.size()) {
            out += c;
            continue;
        }
        const QChar k = pattern[++i];
        switch (k.unicode()) {
            case 'H': out += safePart(host, QStringLiteral("host")); break;
            case 'S': out += safePart(session, QStringLiteral("session")); break;
            case 'Y': out += QString::number(when.date().year()); break;
            case 'M': out += two(when.date().month()); break;
            case 'D': out += two(when.date().day()); break;
            case 'h': out += two(when.time().hour()); break;
            case 'm': out += two(when.time().minute()); break;
            case 's': out += two(when.time().second()); break;
            case '%': out += QLatin1Char('%'); break;
            default:
                out += QLatin1Char('%');
                out += k;
                break;
        }
    }
    // The template itself is validated as a file name; this is a second line of defence.
    for (const QChar bad : {QLatin1Char('/'), QLatin1Char('\\'), QLatin1Char(':'), QLatin1Char('*'), QLatin1Char('?'),
                            QLatin1Char('"'), QLatin1Char('<'), QLatin1Char('>'), QLatin1Char('|')}) {
        out.replace(bad, QLatin1Char('_'));
    }
    out = out.trimmed();
    while (out.endsWith(QLatin1Char('.'))) out.chop(1);
    return out.isEmpty() ? QStringLiteral("terminal.log") : out;
}

QString uniqueLogPath(const QString& directory, const QString& fileName) {
    const QDir dir(directory);
    QString candidate = dir.filePath(fileName);
    if (!QFileInfo::exists(candidate)) return candidate;
    const QFileInfo info(fileName);
    const QString base = info.completeBaseName();
    const QString suffix = info.suffix().isEmpty() ? QString() : QLatin1Char('.') + info.suffix();
    for (int n = 2; n < 10000; ++n) {
        candidate = dir.filePath(QStringLiteral("%1-%2%3").arg(base).arg(n).arg(suffix));
        if (!QFileInfo::exists(candidate)) return candidate;
    }
    return dir.filePath(base + QLatin1Char('-') + QString::number(QDateTime::currentMSecsSinceEpoch()) + suffix);
}

}  // namespace st::terminal
