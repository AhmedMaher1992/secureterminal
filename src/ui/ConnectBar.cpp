#include "ui/ConnectBar.h"

#include <QAbstractItemView>
#include <QCompleter>
#include <QFocusEvent>
#include <QKeyEvent>
#include <QLineEdit>
#include <QListView>
#include <QPushButton>
#include <QStandardItemModel>
#include <algorithm>

#include "sessions/SessionManager.h"
#include "ssh/SshUri.h"
#include "ui/SessionBrowser.h"

namespace st::ui {

using st::sessions::Change;
using st::sessions::Protocol;

namespace {
constexpr int kSessionRole = Qt::UserRole + 1;
constexpr int kTargetRole = Qt::UserRole + 2;

QString q(const std::string& s) { return QString::fromStdString(s); }

QString targetText(const st::sessions::RecentTarget& t) {
    const QString host = t.host.find(':') != std::string::npos ? QStringLiteral("[%1]").arg(q(t.host)) : q(t.host);
    QString text = t.username.empty() ? host : q(t.username) + QLatin1Char('@') + host;
    if (t.port != 22) text += QStringLiteral(":%1").arg(t.port);
    return text;
}
}  // namespace

ConnectBar::ConnectBar(st::sessions::SessionManager* manager, QWidget* parent) : QToolBar(tr("Connect Bar"), parent), m_manager(manager) {
    setObjectName(QStringLiteral("connectBar"));
    m_field = new QLineEdit(this);
    m_field->setObjectName(QStringLiteral("connectField"));
    m_field->setPlaceholderText(tr("Session, host or user@host"));
    m_field->setAccessibleName(tr("Connect to a session or host"));
    m_field->setToolTip(tr("The name of a saved session, or an SSH server: host, user@host:port or ssh://user@host:port"));
    m_field->setClearButtonEnabled(true);
    // Room for an ordinary address with its user and port (and the button that clears the field) in the user's font.
    const QFontMetrics fm(m_field->font());
    const int address = fm.horizontalAdvance(QStringLiteral("administrator@server-01.example.com:2222")) + 3 * fm.height();
    m_field->setMinimumWidth(address);
    m_field->setMaximumWidth(address * 3 / 2);
    m_field->installEventFilter(this);
    addWidget(m_field);
    m_model = new QStandardItemModel(this);
    m_completer = new QCompleter(m_model, this);
    m_completer->setCaseSensitivity(Qt::CaseInsensitive);
    m_completer->setFilterMode(Qt::MatchContains);
    m_completer->setMaxVisibleItems(12);
    // Every row has the same height: without this the list measures each of its rows when it opens.
    if (auto* list = qobject_cast<QListView*>(m_completer->popup())) list->setUniformItemSizes(true);
    m_completer->popup()->setMinimumWidth(address * 3 / 2);  // name, folder and address of a suggestion
    m_field->setCompleter(m_completer);
    // Choosing an entry connects; typing and Enter is submit().
    connect(m_completer, qOverload<const QModelIndex&>(&QCompleter::activated), this, &ConnectBar::choose);
    connect(m_field, &QLineEdit::returnPressed, this, &ConnectBar::submit);
    if (m_manager != nullptr) {
        m_observer = m_manager->addObserver([this](const Change& c) {
            using K = Change::Kind;
            if (c.kind == K::Sessions || c.kind == K::Folders || c.kind == K::Recent) m_stale = true;
        });
    }
}

ConnectBar::~ConnectBar() {
    if (m_manager != nullptr) m_manager->removeObserver(m_observer);
}

void ConnectBar::setRecentAllowed(bool on) {
    if (m_recentAllowed == on) return;
    m_recentAllowed = on;
    m_stale = true;
}

void ConnectBar::focusField() {
    show();
    m_field->setFocus(Qt::ShortcutFocusReason);
    m_field->selectAll();
}

void ConnectBar::rebuild() {
    if (!m_stale || m_manager == nullptr) return;
    m_stale = false;
    // All rows in one step: the completer filters again after every change of its model.
    QList<QStandardItem*> rows;
    const auto folders = m_manager->listFolders();
    if (const auto sessions = m_manager->listSessions(); sessions.ok()) {
        for (const auto& s : sessions.value()) {
            if (!s.enabled) continue;
            QString text = q(s.name);
            if (s.folderId && folders.ok()) text += QStringLiteral("  (%1)").arg(folderPath(folders.value(), *s.folderId));
            if (const QString at = q(st::sessions::endpointOf(s)); !at.isEmpty()) text += QStringLiteral("  ") + at;
            auto* item = new QStandardItem(text);
            item->setData(q(s.id), kSessionRole);
            rows.append(item);
        }
    }
    if (const auto recent = m_recentAllowed ? m_manager->recentTargets() : decltype(m_manager->recentTargets())(std::vector<st::sessions::RecentTarget>{}); recent.ok()) {
        for (const auto& t : recent.value()) {
            if (t.protocol != Protocol::Ssh) continue;  // this field opens SSH connections only
            auto* item = new QStandardItem(targetText(t));
            item->setData(targetText(t), kTargetRole);
            rows.append(item);
        }
    }
    m_model->clear();
    m_model->invisibleRootItem()->appendRows(rows);
}

bool ConnectBar::eventFilter(QObject* watched, QEvent* event) {
    if (watched == m_field) {
        if (event->type() == QEvent::FocusIn) rebuild();
        if (event->type() == QEvent::KeyPress) {
            rebuild();
            const auto* key = static_cast<QKeyEvent*>(event);
            if (key->key() == Qt::Key_Escape && !m_completer->popup()->isVisible()) {
                m_field->clear();
                emit left();
                return true;
            }
        }
    }
    return QToolBar::eventFilter(watched, event);
}

void ConnectBar::done() { m_field->clear(); }

void ConnectBar::choose(const QModelIndex& index) {
    const QString session = index.data(kSessionRole).toString();
    const QString target = index.data(kTargetRole).toString();
    // QLineEdit writes the chosen text into the field after this signal: clear it afterwards.
    QMetaObject::invokeMethod(this, &ConnectBar::done, Qt::QueuedConnection);
    if (!session.isEmpty()) {
        emit openSession(session);
    } else if (const auto parsed = st::ssh::parseConnectTarget(target.toStdString()); std::holds_alternative<st::ssh::SshUri>(parsed)) {
        emit openTarget(std::get<st::ssh::SshUri>(parsed));
    }
}

void ConnectBar::submit() {
    const QString text = m_field->text().trimmed();
    // An entry that is highlighted in the open list is chosen by the completer, not typed.
    if (m_completer->popup()->isVisible() && m_completer->popup()->currentIndex().isValid()) return;
    if (text.isEmpty()) return;
    if (m_manager != nullptr) {
        if (const auto sessions = m_manager->listSessions(); sessions.ok()) {
            std::vector<const st::sessions::SavedSession*> named;
            for (const auto& s : sessions.value()) {
                if (s.enabled && q(s.name).compare(text, Qt::CaseInsensitive) == 0) named.push_back(&s);
            }
            if (named.size() == 1) {
                const QString id = q(named.front()->id);
                done();
                emit openSession(id);
                return;
            }
            if (named.size() > 1) {
                rebuild();
                m_completer->setCompletionPrefix(text);
                m_completer->complete();
                emit refused(tr("%1 sessions have this name: choose one from the list.").arg(named.size()));
                return;
            }
        }
    }
    const auto parsed = st::ssh::parseConnectTarget(text.toStdString());
    if (const auto* error = std::get_if<st::ssh::SshUriError>(&parsed)) {
        emit refused(q(error->message) + QLatin1Char('.'));  // the message never repeats what was typed
        return;
    }
    done();
    emit openTarget(std::get<st::ssh::SshUri>(parsed));
}

}  // namespace st::ui
