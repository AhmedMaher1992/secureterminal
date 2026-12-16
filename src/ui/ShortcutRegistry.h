#pragma once

#include <QKeySequence>
#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>
#include <optional>
#include <vector>

class QKeyEvent;

namespace st::ui {

/// The single place that defines application-level shortcuts. Terminals must keep every key that shells and
/// full-screen programs use, so each entry is checked against a list of reserved terminal keys by the tests.
enum class ActionCategory { Application, Session, Terminal };

enum class ActionId {
    NewTab, CloseTab, CloseTabIfEnded, NextTab, PreviousTab, MoveTabLeft, MoveTabRight, ReopenTab, RenameTab,
    SelectTab1, SelectTab2, SelectTab3, SelectTab4, SelectTab5, SelectTab6, SelectTab7, SelectTab8, SelectTab9,
    SplitHorizontal, SplitVertical, ClosePane, FocusNextPane, FocusPreviousPane,
    QuickConnect, Reconnect, OpenSftp,
    Copy, Paste, SelectAll, Find, CommandPalette, StartLogging, PauseLogging, StopLogging, ToggleBroadcast,
    SerialToggleDtr, SerialToggleRts, SerialSendBreak,
    TransferReceiveZmodem, TransferSendZmodem, TransferReceiveYmodem, TransferSendYmodem, TransferReceiveXmodem, TransferSendXmodem,
    TransferCancel, SendTextFile, SendBinaryFile, ReceiveIntoFile, StopReceivingIntoFile,
    MacroRecord, MacroStopRecording, MacroCancel, MacroManage, ToggleButtonBar,
    NewWindow, CloseWindow, MoveTabToNewWindow, MovePaneToNewTab, MovePaneToNewWindow, CloneTab, CloneSplit, CloneWindow,
    FullScreen, AlwaysOnTop, FocusConnectBar, ToggleConnectBar, SaveSnapshot, ManageSnapshots, ToggleActiveSessions, ToggleCommandManager, ToggleCommandWindow,
    LockSession, LockWindow, LockAll, NewScratchpad, OpenScratchpad, SaveScratchpadAs
};

struct ActionDef {
    ActionId id;
    ActionCategory category;
    const char* text;                   // menu text without shortcut
    QList<QKeySequence> keys;           // defaults
    bool installAsShortcut = true;      // Terminal-category chords are handled by the terminal view itself
    bool onlyWhenPaneEnded = false;     // the chord belongs to the terminal while its session is live (Ctrl+W)
    const char* key = "";               // stable identifier used in settings.ini ("tab.new"); never translated
};

[[nodiscard]] const std::vector<ActionDef>& actionDefs();
[[nodiscard]] const ActionDef& actionDef(ActionId id);
[[nodiscard]] std::optional<ActionId> actionByKey(const QString& key);

/// Keys that shells, editors and curses programs rely on; no application shortcut may use them.
[[nodiscard]] const QList<QKeySequence>& reservedTerminalKeys();

/// Why a key cannot be bound to an action.
struct BindProblem {
    enum class Kind {
        None,
        MultiChord,     // "Ctrl+K, Ctrl+S": only single chords are supported
        Reserved,       // in reservedTerminalKeys()
        TypesText,      // a printable key without Ctrl/Alt/Meta, or Ctrl+Alt (AltGr) + printable: it would steal typing
        Conflict,       // already bound to another action (`other`)
    };
    Kind kind = Kind::None;
    std::optional<ActionId> other;
    [[nodiscard]] explicit operator bool() const noexcept { return kind != Kind::None; }
    [[nodiscard]] QString describe(const QKeySequence& key) const;
};

/// The effective key bindings: defaults from actionDefs() plus the user's overrides. Pure data (no widgets), so it can
/// be validated, persisted and tested on its own. Every state reachable through the public API is valid: no reserved
/// key, no text-producing key, no conflict.
class ShortcutMap {
public:
    ShortcutMap();  // the defaults

    [[nodiscard]] QList<QKeySequence> keys(ActionId id) const;
    [[nodiscard]] bool isDefault(ActionId id) const;

    /// Checks one key for `id` against the reserved list and against the other actions' current keys.
    [[nodiscard]] BindProblem check(ActionId id, const QKeySequence& key) const;
    /// Replaces the keys of `id` (empty = unbound). Refused, leaving the map unchanged, when any key has a problem or
    /// the list repeats a key.
    BindProblem setKeys(ActionId id, const QList<QKeySequence>& keys);
    void reset(ActionId id);
    void resetAll();

    /// The action whose current keys contain `key` (single chord), honouring "only when the pane ended" actions.
    [[nodiscard]] std::optional<ActionId> match(const QKeySequence& key, bool paneLive) const;

    /// Persisted form: action key -> portable key text ("Ctrl+Shift+T; Ctrl+T", "" = explicitly unbound). Only
    /// actions that differ from their defaults appear.
    [[nodiscard]] QMap<QString, QString> overrides() const;
    /// Rebuilds a map from persisted overrides. Unknown actions, unparsable keys and entries that would be reserved,
    /// text-producing or conflicting are dropped (the action keeps its default) and described in `rejected`. A key the
    /// user chose beats a default that was added after 1.0 (the actions from NewWindow on).
    [[nodiscard]] static ShortcutMap fromOverrides(const QMap<QString, QString>& overrides, QStringList* rejected = nullptr);

    [[nodiscard]] bool operator==(const ShortcutMap& other) const { return m_keys == other.m_keys; }

private:
    QMap<int, QList<QKeySequence>> m_keys;  // by ActionId
};

/// The bindings the running application uses (GUI thread only). Defaults until the application loads settings.
[[nodiscard]] const ShortcutMap& activeShortcuts();
void setActiveShortcuts(const ShortcutMap& map);

/// True when the key event is an application shortcut that must NOT be delivered to the terminal.
/// `paneLive` is whether the focused terminal's session is running (conditional chords stay with the terminal then).
[[nodiscard]] bool isApplicationChord(const QKeyEvent& event, bool paneLive);

/// The Terminal-category command (Copy / Paste / SelectAll) or Find bound to this key event in activeShortcuts().
[[nodiscard]] std::optional<ActionId> viewCommandFor(const QKeyEvent& event);

}  // namespace st::ui
