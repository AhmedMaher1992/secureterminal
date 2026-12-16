#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <QThreadPool>
#include <QTimer>

namespace st::ui {

/// What was sent from the command window, for every window of the program (docs/productivity/commands.md). In memory only, unless
/// the user switches storing on; then also in a file that only this user can open, written on a thread of its own. Never in
/// the session database, an export or a log. GUI thread.
class CommandHistory final : public QObject {
    Q_OBJECT
public:
    explicit CommandHistory(QObject* parent = nullptr);
    ~CommandHistory() override;

    /// The file it is stored in while storing is on. Reads what is there; `on` false: deletes the file.
    void setStored(bool on, const QString& file);
    [[nodiscard]] bool stored() const noexcept { return m_stored; }

    /// The newest is last. The same text again moves to the end; an empty or overlong one is not kept.
    void add(const QString& text);
    void clear();
    [[nodiscard]] const QStringList& entries() const noexcept { return m_entries; }
    /// Waits until the file is written (the end of the program, tests).
    void flush();

    static constexpr int kMaxEntries = 500;
    static constexpr int kMaxEntryChars = 20000;
    static constexpr qint64 kMaxFileBytes = 32 * 1024 * 1024;

signals:
    void changed();

private:
    void save();
    QStringList m_entries;
    bool m_stored = false;
    QString m_file;
    QTimer m_delay;
    QThreadPool m_pool;
};

}  // namespace st::ui
