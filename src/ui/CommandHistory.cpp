#include "ui/CommandHistory.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include "common/Logger.h"
#include "platform/windows/PrivateFile.h"

namespace st::ui {

namespace {
constexpr const char* kFormat = "securet-command-history";
std::wstring native(const QString& path) { return QDir::toNativeSeparators(path).toStdWString(); }
}  // namespace

CommandHistory::CommandHistory(QObject* parent) : QObject(parent) {
    m_pool.setMaxThreadCount(1);  // in order
    m_delay.setSingleShot(true);
    m_delay.setInterval(1500);
    connect(&m_delay, &QTimer::timeout, this, &CommandHistory::save);
}

CommandHistory::~CommandHistory() { flush(); }

void CommandHistory::setStored(bool on, const QString& file) {
    if (on == m_stored && file == m_file) return;
    if (m_stored && (!on || file != m_file)) {
        m_delay.stop();
        m_pool.waitForDone();
        if (!on) {
            QFile::remove(m_file);
            ST_INFO("ui", "the command history is no longer stored; its file was deleted");
        }
    }
    m_stored = on;
    m_file = file;
    if (!on) return;
    QFile f(file);
    if (f.exists() && f.size() <= kMaxFileBytes && f.open(QIODevice::ReadOnly)) {
        const QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();
        if (root.value(QStringLiteral("format")).toString() == QLatin1String(kFormat)) {
            QStringList before;
            for (const QJsonValue& v : root.value(QStringLiteral("entries")).toArray()) {
                if (v.isString() && v.toString().size() <= kMaxEntryChars) before << v.toString();
            }
            for (const QString& mine : std::as_const(m_entries)) before.removeAll(mine);
            m_entries = (before + m_entries).mid(std::max<qsizetype>(0, before.size() + m_entries.size() - kMaxEntries));
            emit changed();
        }
    }
    if (!m_entries.isEmpty()) m_delay.start();
}

void CommandHistory::add(const QString& text) {
    if (text.trimmed().isEmpty() || text.size() > kMaxEntryChars) return;
    if (!m_entries.isEmpty() && m_entries.last() == text) return;
    m_entries.removeAll(text);
    m_entries << text;
    while (m_entries.size() > kMaxEntries) m_entries.removeFirst();
    if (m_stored) m_delay.start();
    emit changed();
}

void CommandHistory::clear() {
    m_entries.clear();
    if (m_stored) {
        m_delay.stop();
        m_pool.waitForDone();
        QFile::remove(m_file);
    }
    emit changed();
}

void CommandHistory::flush() {
    if (m_delay.isActive()) {
        m_delay.stop();
        save();
    }
    m_pool.waitForDone();
}

void CommandHistory::save() {
    if (!m_stored) return;
    m_pool.start([file = m_file, entries = m_entries] {
        const QByteArray json = QJsonDocument(QJsonObject{{QStringLiteral("format"), QString::fromLatin1(kFormat)},
                                                          {QStringLiteral("version"), 1},
                                                          {QStringLiteral("entries"), QJsonArray::fromStringList(entries)}})
                                    .toJson(QJsonDocument::Compact);
        // A new file with access for this user only from its first moment, then the name.
        const QString fresh = file + QStringLiteral(".new");
        QFile::remove(fresh);
        auto error = st::platform::win::writeNewFile(native(fresh), std::string_view(json.constData(), static_cast<std::size_t>(json.size())),
                                                     st::platform::win::NewFileAccess::UserOnly);
        if (!error) error = st::platform::win::replaceFileKeepingAccess(native(file), native(fresh)).error;
        if (error) ST_ERROR("ui", "the command history could not be stored: {}", error->describe());
    });
}

}  // namespace st::ui
