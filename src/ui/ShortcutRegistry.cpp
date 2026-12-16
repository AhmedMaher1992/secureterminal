#include "ui/ShortcutRegistry.h"

#include <QCoreApplication>
#include <QKeyEvent>
#include <stdexcept>

namespace st::ui {

namespace {

using K = QKeySequence;

const char* stableKey(ActionId id) {
    switch (id) {
        case ActionId::NewTab: return "tab.new";
        case ActionId::CloseTab: return "tab.close";
        case ActionId::CloseTabIfEnded: return "tab.close-ended";
        case ActionId::NextTab: return "tab.next";
        case ActionId::PreviousTab: return "tab.previous";
        case ActionId::MoveTabLeft: return "tab.move-left";
        case ActionId::MoveTabRight: return "tab.move-right";
        case ActionId::ReopenTab: return "tab.reopen";
        case ActionId::RenameTab: return "tab.rename";
        case ActionId::SelectTab1: return "tab.select1";
        case ActionId::SelectTab2: return "tab.select2";
        case ActionId::SelectTab3: return "tab.select3";
        case ActionId::SelectTab4: return "tab.select4";
        case ActionId::SelectTab5: return "tab.select5";
        case ActionId::SelectTab6: return "tab.select6";
        case ActionId::SelectTab7: return "tab.select7";
        case ActionId::SelectTab8: return "tab.select8";
        case ActionId::SelectTab9: return "tab.select9";
        case ActionId::SplitHorizontal: return "pane.split-horizontal";
        case ActionId::SplitVertical: return "pane.split-vertical";
        case ActionId::ClosePane: return "pane.close";
        case ActionId::FocusNextPane: return "pane.focus-next";
        case ActionId::FocusPreviousPane: return "pane.focus-previous";
        case ActionId::QuickConnect: return "session.quick-connect";
        case ActionId::Reconnect: return "session.reconnect";
        case ActionId::OpenSftp: return "session.open-sftp";
        case ActionId::Copy: return "terminal.copy";
        case ActionId::Paste: return "terminal.paste";
        case ActionId::SelectAll: return "terminal.select-all";
        case ActionId::Find: return "terminal.find";
        case ActionId::CommandPalette: return "app.command-palette";
        case ActionId::StartLogging: return "logging.start";
        case ActionId::PauseLogging: return "logging.pause";
        case ActionId::StopLogging: return "logging.stop";
        case ActionId::ToggleBroadcast: return "broadcast.toggle";
        case ActionId::SerialToggleDtr: return "serial.toggle-dtr";
        case ActionId::SerialToggleRts: return "serial.toggle-rts";
        case ActionId::SerialSendBreak: return "serial.send-break";
        case ActionId::TransferReceiveZmodem: return "transfer.receive-zmodem";
        case ActionId::TransferSendZmodem: return "transfer.send-zmodem";
        case ActionId::TransferReceiveYmodem: return "transfer.receive-ymodem";
        case ActionId::TransferSendYmodem: return "transfer.send-ymodem";
        case ActionId::TransferReceiveXmodem: return "transfer.receive-xmodem";
        case ActionId::TransferSendXmodem: return "transfer.send-xmodem";
        case ActionId::TransferCancel: return "transfer.cancel";
        case ActionId::SendTextFile: return "transfer.send-text";
        case ActionId::SendBinaryFile: return "transfer.send-binary";
        case ActionId::ReceiveIntoFile: return "transfer.receive-text";
        case ActionId::StopReceivingIntoFile: return "transfer.stop-receive-text";
        case ActionId::MacroRecord: return "macro.record";
        case ActionId::MacroStopRecording: return "macro.stop-recording";
        case ActionId::MacroCancel: return "macro.cancel";
        case ActionId::MacroManage: return "macro.manage";
        case ActionId::ToggleButtonBar: return "view.button-bar";
        case ActionId::NewWindow: return "window.new";
        case ActionId::CloseWindow: return "window.close";
        case ActionId::MoveTabToNewWindow: return "tab.move-to-new-window";
        case ActionId::MovePaneToNewTab: return "pane.move-to-new-tab";
        case ActionId::MovePaneToNewWindow: return "pane.move-to-new-window";
        case ActionId::CloneTab: return "session.clone-tab";
        case ActionId::CloneSplit: return "session.clone-split";
        case ActionId::CloneWindow: return "session.clone-window";
        case ActionId::FullScreen: return "window.full-screen";
        case ActionId::AlwaysOnTop: return "window.always-on-top";
        case ActionId::FocusConnectBar: return "session.connect-bar";
        case ActionId::ToggleConnectBar: return "view.connect-bar";
        case ActionId::SaveSnapshot: return "workspace.save-snapshot";
        case ActionId::ManageSnapshots: return "workspace.manage-snapshots";
        case ActionId::ToggleActiveSessions: return "view.active-sessions";
        case ActionId::ToggleCommandManager: return "view.command-manager";
        case ActionId::ToggleCommandWindow: return "view.command-window";
        case ActionId::LockSession: return "lock.session";
        case ActionId::LockWindow: return "lock.window";
        case ActionId::LockAll: return "lock.all";
        case ActionId::NewScratchpad: return "scratchpad.new";
        case ActionId::OpenScratchpad: return "scratchpad.open";
        case ActionId::SaveScratchpadAs: return "scratchpad.save-as";
    }
    return "";
}

std::vector<ActionDef> build() {
    constexpr auto App = ActionCategory::Application;
    constexpr auto Ses = ActionCategory::Session;
    constexpr auto Term = ActionCategory::Terminal;
    std::vector<ActionDef> d = {
        {ActionId::NewTab, App, "New Tab", {K(Qt::CTRL | Qt::SHIFT | Qt::Key_T)}},
        {ActionId::CloseTab, App, "Close Tab", {K(Qt::CTRL | Qt::SHIFT | Qt::Key_W)}},
        // Ctrl+W is readline's "delete word" and vim's window prefix, so it only closes the tab once the session ended.
        {ActionId::CloseTabIfEnded, App, "Close Tab (ended session)", {K(Qt::CTRL | Qt::Key_W)}, true, true},
        {ActionId::NextTab, App, "Next Tab", {K(Qt::CTRL | Qt::Key_Tab)}},
        {ActionId::PreviousTab, App, "Previous Tab", {K(Qt::CTRL | Qt::SHIFT | Qt::Key_Tab), K(Qt::CTRL | Qt::SHIFT | Qt::Key_Backtab)}},
        {ActionId::MoveTabLeft, App, "Move Tab Left", {K(Qt::CTRL | Qt::SHIFT | Qt::Key_PageUp)}},
        {ActionId::MoveTabRight, App, "Move Tab Right", {K(Qt::CTRL | Qt::SHIFT | Qt::Key_PageDown)}},
        {ActionId::ReopenTab, App, "Reopen Closed Tab", {}},
        {ActionId::RenameTab, App, "Rename Tab...", {}},
        {ActionId::SplitHorizontal, App, "Split Horizontally (new pane below)", {K(Qt::CTRL | Qt::SHIFT | Qt::Key_H)}},
        {ActionId::SplitVertical, App, "Split Vertically (new pane to the right)", {K(Qt::CTRL | Qt::SHIFT | Qt::Key_D)}},
        {ActionId::ClosePane, App, "Close Pane", {K(Qt::CTRL | Qt::SHIFT | Qt::Key_X)}},
        {ActionId::FocusNextPane, App, "Focus Next Pane", {K(Qt::Key_F6)}},
        {ActionId::FocusPreviousPane, App, "Focus Previous Pane", {K(Qt::SHIFT | Qt::Key_F6)}},
        {ActionId::QuickConnect, Ses, "Quick Connect...", {K(Qt::CTRL | Qt::SHIFT | Qt::Key_Q)}},
        {ActionId::Reconnect, Ses, "Reconnect", {K(Qt::CTRL | Qt::SHIFT | Qt::Key_R)}},
        {ActionId::OpenSftp, Ses, "Open SFTP for This Connection", {}},
        {ActionId::Copy, Term, "Copy", {K(Qt::CTRL | Qt::SHIFT | Qt::Key_C)}, false},
        {ActionId::Paste, Term, "Paste", {K(Qt::CTRL | Qt::SHIFT | Qt::Key_V)}, false},
        {ActionId::SelectAll, Term, "Select All", {K(Qt::CTRL | Qt::SHIFT | Qt::Key_A)}, false},
        {ActionId::Find, App, "Find in Terminal...", {K(Qt::CTRL | Qt::Key_F)}},
        {ActionId::CommandPalette, App, "Command Palette...", {K(Qt::CTRL | Qt::SHIFT | Qt::Key_P)}},
        {ActionId::StartLogging, Ses, "Start Terminal Logging...", {}},
        {ActionId::PauseLogging, Ses, "Pause / Resume Terminal Logging", {}},
        {ActionId::StopLogging, Ses, "Stop Terminal Logging", {}},
        {ActionId::ToggleBroadcast, App, "Toggle Broadcast Input", {}},
        {ActionId::SerialToggleDtr, Ses, "Serial: Toggle DTR", {}},
        {ActionId::SerialToggleRts, Ses, "Serial: Toggle RTS", {}},
        {ActionId::SerialSendBreak, Ses, "Serial: Send Break", {}},
        {ActionId::TransferReceiveZmodem, Ses, "Transfer: Receive Files with ZMODEM...", {}},
        {ActionId::TransferSendZmodem, Ses, "Transfer: Send Files with ZMODEM...", {}},
        {ActionId::TransferReceiveYmodem, Ses, "Transfer: Receive Files with YMODEM...", {}},
        {ActionId::TransferSendYmodem, Ses, "Transfer: Send Files with YMODEM...", {}},
        {ActionId::TransferReceiveXmodem, Ses, "Transfer: Receive a File with XMODEM...", {}},
        {ActionId::TransferSendXmodem, Ses, "Transfer: Send a File with XMODEM...", {}},
        {ActionId::TransferCancel, Ses, "Transfer: Cancel", {}},
        {ActionId::SendTextFile, Ses, "Transfer: Send Text File...", {}},
        {ActionId::SendBinaryFile, Ses, "Transfer: Send Binary File...", {}},
        {ActionId::ReceiveIntoFile, Ses, "Transfer: Receive into File...", {}},
        {ActionId::StopReceivingIntoFile, Ses, "Transfer: Stop Receiving into File", {}},
        {ActionId::MacroRecord, Ses, "Macros: Start Recording", {}},
        {ActionId::MacroStopRecording, Ses, "Macros: Stop Recording and Review...", {}},
        {ActionId::MacroCancel, Ses, "Macros: Cancel the Running Macro", {}},
        {ActionId::MacroManage, App, "Macros: Manage Macros and Buttons...", {}},
        {ActionId::ToggleButtonBar, App, "View: Button Bar", {}},
        {ActionId::NewWindow, App, "New Window", {K(Qt::CTRL | Qt::SHIFT | Qt::Key_N)}},
        {ActionId::CloseWindow, App, "Close Window", {K(Qt::ALT | Qt::Key_F4)}},
        {ActionId::MoveTabToNewWindow, App, "Move Tab to New Window", {}},
        {ActionId::MovePaneToNewTab, App, "Move Pane to New Tab", {}},
        {ActionId::MovePaneToNewWindow, App, "Move Pane to New Window", {}},
        {ActionId::CloneTab, Ses, "Clone to New Tab", {K(Qt::CTRL | Qt::SHIFT | Qt::Key_K)}},
        {ActionId::CloneSplit, Ses, "Clone to Split", {}},
        {ActionId::CloneWindow, Ses, "Clone to New Window", {}},
        {ActionId::FullScreen, App, "Full Screen", {K(Qt::SHIFT | Qt::Key_F11)}},
        {ActionId::AlwaysOnTop, App, "Always on Top", {}},
        {ActionId::FocusConnectBar, Ses, "Connect to...", {K(Qt::CTRL | Qt::SHIFT | Qt::Key_L)}},
        {ActionId::ToggleConnectBar, App, "Connect Bar", {}},
        {ActionId::SaveSnapshot, App, "Save Snapshot...", {}},
        {ActionId::ManageSnapshots, App, "Manage Snapshots...", {}},
        {ActionId::ToggleActiveSessions, App, "Active Sessions", {}},
        {ActionId::ToggleCommandManager, App, "Command Manager", {}},
        {ActionId::ToggleCommandWindow, App, "Command Window", {}},
        {ActionId::LockSession, App, "Lock Session...", {}},
        {ActionId::LockWindow, App, "Lock Window...", {}},
        {ActionId::LockAll, App, "Lock All Windows...", {}},
        {ActionId::NewScratchpad, App, "New Scratchpad", {}},
        {ActionId::OpenScratchpad, App, "Open Text File...", {}},
        {ActionId::SaveScratchpadAs, App, "Save Scratchpad As...", {}},
    };
    static const char* const kSelectTabText[9] = {"Select Tab 1", "Select Tab 2", "Select Tab 3", "Select Tab 4", "Select Tab 5",
                                                  "Select Tab 6", "Select Tab 7", "Select Tab 8", "Select Tab 9"};
    for (int i = 0; i < 9; ++i) {
        d.push_back({static_cast<ActionId>(static_cast<int>(ActionId::SelectTab1) + i), App, kSelectTabText[i],
                     {K(Qt::CTRL | Qt::SHIFT | static_cast<Qt::Key>(Qt::Key_1 + i))}});
    }
    for (auto& def : d) {
        def.key = stableKey(def.id);
    }
    return d;
}

QKeyCombination normalized(QKeyCombination c) {
    return QKeyCombination(c.keyboardModifiers() & ~Qt::KeypadModifier, c.key());
}

QKeySequence single(QKeyCombination c) { return QKeySequence(normalized(c)); }

bool isFunctionKey(Qt::Key k) { return k >= Qt::Key_F1 && k <= Qt::Key_F35; }

// A key that types text (or is plain terminal input) when pressed with these modifiers.
bool typesText(QKeyCombination c) {
    const auto m = c.keyboardModifiers();
    const bool ctrl = (m & Qt::ControlModifier) != 0;
    const bool alt = (m & Qt::AltModifier) != 0;
    const bool meta = (m & Qt::MetaModifier) != 0;
    const bool printable = c.key() < Qt::Key_Escape;  // Qt::Key values below 0x01000000 are characters
    if (!ctrl && !alt && !meta) {
        return !isFunctionKey(c.key());  // letters, digits, Space, Return, Insert, ...: all terminal input
    }
    return printable && ctrl && alt && !meta;  // Ctrl+Alt is AltGr on many layouts (@, {, [, ...)
}

}  // namespace

const std::vector<ActionDef>& actionDefs() {
    static const std::vector<ActionDef> defs = build();
    return defs;
}

const ActionDef& actionDef(ActionId id) {
    for (const auto& d : actionDefs()) {
        if (d.id == id) {
            return d;
        }
    }
    throw std::logic_error("unknown action id");
}

std::optional<ActionId> actionByKey(const QString& key) {
    for (const auto& d : actionDefs()) {
        if (key == QLatin1String(d.key)) return d.id;
    }
    return std::nullopt;
}

const QList<QKeySequence>& reservedTerminalKeys() {
    static const QList<QKeySequence> keys = [] {
        QList<QKeySequence> k;
        for (char c = 'A'; c <= 'Z'; ++c) {  // Ctrl+F is intentionally owned by terminal search
            if (c == 'F') continue;
            k.push_back(K(Qt::CTRL | static_cast<Qt::Key>(Qt::Key_A + (c - 'A'))));
        }
        for (int f = 0; f < 12; ++f) {  // plain function keys (F6 is deliberately taken: pane switching)
            if (Qt::Key_F1 + f != Qt::Key_F6) {
                k.push_back(K(static_cast<Qt::Key>(Qt::Key_F1 + f)));
            }
        }
        for (char c = 'A'; c <= 'Z'; ++c) {  // Alt+letter is the readline/emacs meta prefix
            k.push_back(K(Qt::ALT | static_cast<Qt::Key>(Qt::Key_A + (c - 'A'))));
        }
        for (auto key : {Qt::Key_Tab, Qt::Key_Escape, Qt::Key_Left, Qt::Key_Right, Qt::Key_Up, Qt::Key_Down, Qt::Key_Home,
                         Qt::Key_End, Qt::Key_PageUp, Qt::Key_PageDown, Qt::Key_Delete, Qt::Key_Backspace}) {
            k.push_back(K(key));
        }
        return k;
    }();
    return keys;
}

// ----------------------------------------------------------------------------------------- BindProblem

QString BindProblem::describe(const QKeySequence& key) const {
    const QString text = key.toString(QKeySequence::NativeText);
    switch (kind) {
        case Kind::None: return {};
        case Kind::MultiChord: return QCoreApplication::translate("Shortcuts", "%1 is a multi-key sequence; only single key combinations are supported.").arg(text);
        case Kind::Reserved:
            return QCoreApplication::translate("Shortcuts", "%1 is reserved for programs running in the terminal (shells, editors, full-screen programs).").arg(text);
        case Kind::TypesText:
            return QCoreApplication::translate("Shortcuts", "%1 would steal typed input from the terminal. Use Ctrl+Shift, Alt+Shift or a function key.").arg(text);
        case Kind::Conflict:
            return QCoreApplication::translate("Shortcuts", "%1 is already used by \"%2\".")
                .arg(text, other ? QCoreApplication::translate("Actions", actionDef(*other).text) : QString());
    }
    return {};
}

// ----------------------------------------------------------------------------------------- ShortcutMap

ShortcutMap::ShortcutMap() { resetAll(); }

QList<QKeySequence> ShortcutMap::keys(ActionId id) const { return m_keys.value(static_cast<int>(id)); }

bool ShortcutMap::isDefault(ActionId id) const { return keys(id) == actionDef(id).keys; }

BindProblem ShortcutMap::check(ActionId id, const QKeySequence& key) const {
    BindProblem p;
    if (key.count() != 1) {
        p.kind = BindProblem::Kind::MultiChord;
        return p;
    }
    const QKeySequence k = single(key[0]);
    const ActionDef& def = actionDef(id);
    // The one grandfathered exception: Ctrl+W closes an *ended* session's tab and stays terminal input otherwise.
    const bool ownConditionalDefault = def.onlyWhenPaneEnded && def.keys.contains(k);
    if (!ownConditionalDefault && reservedTerminalKeys().contains(k)) {
        p.kind = BindProblem::Kind::Reserved;
        return p;
    }
    if (!ownConditionalDefault && typesText(k[0])) {
        p.kind = BindProblem::Kind::TypesText;
        return p;
    }
    for (auto it = m_keys.cbegin(); it != m_keys.cend(); ++it) {
        if (it.key() != static_cast<int>(id) && it.value().contains(k)) {
            p.kind = BindProblem::Kind::Conflict;
            p.other = static_cast<ActionId>(it.key());
            return p;
        }
    }
    return p;
}

BindProblem ShortcutMap::setKeys(ActionId id, const QList<QKeySequence>& keys) {
    QList<QKeySequence> clean;
    for (const QKeySequence& k : keys) {
        if (k.isEmpty()) continue;
        if (BindProblem p = check(id, k)) return p;
        const QKeySequence n = single(k[0]);
        if (clean.contains(n)) continue;
        clean.push_back(n);
    }
    m_keys[static_cast<int>(id)] = clean;
    return {};
}

void ShortcutMap::reset(ActionId id) {
    // Restoring a default must not create a conflict with a key the user moved there; that key is taken back.
    const QList<QKeySequence> defaults = actionDef(id).keys;
    for (auto it = m_keys.begin(); it != m_keys.end(); ++it) {
        if (it.key() == static_cast<int>(id)) continue;
        for (const QKeySequence& k : defaults) it.value().removeAll(k);
    }
    m_keys[static_cast<int>(id)] = defaults;
}

void ShortcutMap::resetAll() {
    m_keys.clear();
    for (const ActionDef& d : actionDefs()) {
        m_keys[static_cast<int>(d.id)] = d.keys;
    }
}

std::optional<ActionId> ShortcutMap::match(const QKeySequence& key, bool paneLive) const {
    if (key.count() != 1) return std::nullopt;
    const QKeySequence k = single(key[0]);
    for (auto it = m_keys.cbegin(); it != m_keys.cend(); ++it) {
        if (!it.value().contains(k)) continue;
        const ActionDef& def = actionDef(static_cast<ActionId>(it.key()));
        if (def.onlyWhenPaneEnded && paneLive) continue;
        return def.id;
    }
    return std::nullopt;
}

QMap<QString, QString> ShortcutMap::overrides() const {
    QMap<QString, QString> out;
    for (const ActionDef& d : actionDefs()) {
        if (isDefault(d.id)) continue;
        QStringList parts;
        for (const QKeySequence& k : keys(d.id)) parts << k.toString(QKeySequence::PortableText);
        out.insert(QString::fromLatin1(d.key), parts.join(QStringLiteral("; ")));
    }
    return out;
}

ShortcutMap ShortcutMap::fromOverrides(const QMap<QString, QString>& overrides, QStringList* rejected) {
    ShortcutMap map;
    std::vector<std::pair<ActionId, QList<QKeySequence>>> wanted;
    for (auto it = overrides.cbegin(); it != overrides.cend(); ++it) {
        const auto id = actionByKey(it.key());
        if (!id) {
            if (rejected) *rejected << QStringLiteral("%1: unknown action").arg(it.key());
            continue;
        }
        QList<QKeySequence> keys;
        bool ok = true;
        for (const QString& part : it.value().split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
            const QKeySequence k = QKeySequence::fromString(part.trimmed(), QKeySequence::PortableText);
            if (k.isEmpty() || k[0].key() == Qt::Key_unknown) {
                ok = false;
                break;
            }
            keys.push_back(k);
        }
        if (!ok) {
            if (rejected) *rejected << QStringLiteral("%1: unreadable key \"%2\"").arg(it.key(), it.value());
            continue;
        }
        wanted.emplace_back(*id, keys);
        map.m_keys[static_cast<int>(*id)].clear();  // free its defaults first so swaps between actions work
    }
    // A key the user chose before 1.1 wins over a default that 1.1 introduced: the new command starts without that key.
    for (const auto& [id, keys] : wanted) {
        for (const ActionDef& def : actionDefs()) {
            if (def.id < ActionId::NewWindow || overrides.contains(QLatin1String(def.key))) continue;
            auto& own = map.m_keys[static_cast<int>(def.id)];
            own.removeIf([&keys = keys](const QKeySequence& k) { return keys.contains(k); });
        }
    }
    for (const auto& [id, keys] : wanted) {
        if (const BindProblem p = map.setKeys(id, keys)) {
            if (rejected) *rejected << QStringLiteral("%1: %2").arg(QLatin1String(actionDef(id).key), p.describe(keys.value(0)));
            // Fall back to the default unless that is now taken by another override.
            QList<QKeySequence> fallback;
            for (const QKeySequence& k : actionDef(id).keys) {
                if (!map.check(id, k)) fallback << k;
            }
            map.m_keys[static_cast<int>(id)] = fallback;
        }
    }
    return map;
}

// ----------------------------------------------------------------------------------------- active map

namespace {
ShortcutMap& activeStorage() {
    static ShortcutMap map;
    return map;
}
}  // namespace

const ShortcutMap& activeShortcuts() { return activeStorage(); }

void setActiveShortcuts(const ShortcutMap& map) { activeStorage() = map; }

bool isApplicationChord(const QKeyEvent& event, bool paneLive) {
    const auto id = activeShortcuts().match(QKeySequence(event.keyCombination()), paneLive);
    return id && actionDef(*id).installAsShortcut;
}

std::optional<ActionId> viewCommandFor(const QKeyEvent& event) {
    const auto id = activeShortcuts().match(QKeySequence(event.keyCombination()), true);
    if (id && (*id == ActionId::Copy || *id == ActionId::Paste || *id == ActionId::SelectAll || *id == ActionId::Find)) {
        return id;
    }
    return std::nullopt;
}

}  // namespace st::ui
