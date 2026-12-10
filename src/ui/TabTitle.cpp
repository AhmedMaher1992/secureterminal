#include "ui/TabTitle.h"

#include <algorithm>

namespace st::ui {

namespace {

// Length of an absolute Windows path at the start of `s` (0 if there is none). The path ends at " - " (the separator
// cmd.exe puts before a running command) or at the end of the text.
qsizetype pathLength(QStringView s) {
    const bool drive = s.size() >= 3 && s[0].isLetter() && s[1] == QLatin1Char(':') && (s[2] == QLatin1Char('\\') || s[2] == QLatin1Char('/'));
    const bool unc = s.startsWith(QLatin1String("\\\\"));
    if (!drive && !unc) return 0;
    const qsizetype dash = s.indexOf(QLatin1String(" - "));
    return dash >= 0 ? dash : s.size();
}

}  // namespace

QString shortTabTitle(const QString& title) {
    const QString trimmed = title.trimmed();
    QStringView rest(trimmed);
    QString prefix;
    // "Administrator: C:\..." (an elevated console) or "Select C:\..." (cmd.exe while text is being selected).
    const qsizetype colon = rest.indexOf(QLatin1String(": "));
    if (colon > 0 && colon < 40 && pathLength(rest.mid(colon + 2)) > 0 && pathLength(rest) == 0) {
        prefix = rest.left(colon + 2).toString();
        rest = rest.mid(colon + 2);
    }
    const qsizetype len = pathLength(rest);
    if (len == 0) return title;
    QStringView path = rest.left(len).trimmed();
    const qsizetype slash = std::max(path.lastIndexOf(QLatin1Char('\\')), path.lastIndexOf(QLatin1Char('/')));
    QStringView name = path.mid(slash + 1);
    if (name.endsWith(QLatin1String(".exe"), Qt::CaseInsensitive)) name.chop(4);
    if (name.isEmpty()) return title;  // "C:\" or a folder: nothing shorter to show
    return prefix + name.toString() + rest.mid(len).toString();
}

}  // namespace st::ui
