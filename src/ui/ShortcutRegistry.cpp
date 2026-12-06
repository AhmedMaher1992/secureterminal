#include "ui/ShortcutRegistry.h"

#include <QKeyEvent>
#include <stdexcept>

namespace st::ui {

namespace {

using K = QKeySequence;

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
        {ActionId::StartLogging, Ses, "Start Raw Terminal Logging...", {}},
        {ActionId::PauseLogging, Ses, "Pause / Resume Terminal Logging", {}},
        {ActionId::StopLogging, Ses, "Stop Terminal Logging", {}},
        {ActionId::ToggleBroadcast, App, "Toggle Broadcast Input", {}},
    };
    for (int i = 0; i < 9; ++i) {
        d.push_back({static_cast<ActionId>(static_cast<int>(ActionId::SelectTab1) + i), App, "Select Tab",
                     {K(Qt::CTRL | Qt::SHIFT | static_cast<Qt::Key>(Qt::Key_1 + i))}});
    }
    return d;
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

bool isApplicationChord(const QKeyEvent& event, bool paneLive) {
    const QKeySequence pressed(event.keyCombination());
    for (const auto& d : actionDefs()) {
        if (!d.installAsShortcut || (d.onlyWhenPaneEnded && paneLive)) {
            continue;
        }
        for (const auto& k : d.keys) {
            if (k == pressed) {
                return true;
            }
        }
    }
    return false;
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

}  // namespace st::ui
