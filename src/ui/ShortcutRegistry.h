#pragma once

#include <QKeySequence>
#include <QList>
#include <QString>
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
    Copy, Paste, SelectAll, Find, CommandPalette, StartLogging, PauseLogging, StopLogging, ToggleBroadcast
};

struct ActionDef {
    ActionId id;
    ActionCategory category;
    const char* text;                   // menu text without shortcut
    QList<QKeySequence> keys;
    bool installAsShortcut = true;      // Terminal-category chords are handled by the terminal view itself
    bool onlyWhenPaneEnded = false;     // the chord belongs to the terminal while its session is live (Ctrl+W)
};

[[nodiscard]] const std::vector<ActionDef>& actionDefs();
[[nodiscard]] const ActionDef& actionDef(ActionId id);

/// True when the key event is an application shortcut that must NOT be delivered to the terminal.
/// `paneLive` is whether the focused terminal's session is running (conditional chords stay with the terminal then).
[[nodiscard]] bool isApplicationChord(const QKeyEvent& event, bool paneLive);

/// Keys that shells, editors and curses programs rely on; no application shortcut may use them.
[[nodiscard]] const QList<QKeySequence>& reservedTerminalKeys();

}  // namespace st::ui
