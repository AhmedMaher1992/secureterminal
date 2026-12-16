#pragma once

#include <QDialog>

#include "sessions/Portability.h"

class QLabel;
class QPlainTextEdit;
class QTableWidget;

namespace st::sessions {
class SessionManager;
}

namespace st::ui {

/// Preview of a session import (Phase 9): every folder, profile and session of the file with its status (new,
/// already there, conflict, invalid). Conflicts default to "Skip"; the user may switch one to "Import as copy".
/// Nothing is written before Import is pressed, and nothing existing is ever replaced.
class SessionImportDialog : public QDialog {
    Q_OBJECT
public:
    SessionImportDialog(st::sessions::SessionManager& manager, st::sessions::ImportBundle bundle, QWidget* parent = nullptr);

    [[nodiscard]] QTableWidget* table() const noexcept { return m_table; }
    [[nodiscard]] QPlainTextEdit* detail() const noexcept { return m_detail; }
    [[nodiscard]] const st::sessions::ImportPlan& plan() const noexcept { return m_plan; }
    /// Applies the plan as currently chosen (also bound to the Import button).
    st::sessions::ImportReport importNow();
    [[nodiscard]] const st::sessions::ImportReport& report() const noexcept { return m_report; }

private:
    st::sessions::SessionManager& m_manager;
    st::sessions::ImportBundle m_bundle;
    st::sessions::ImportPlan m_plan;
    st::sessions::ImportReport m_report;
    QTableWidget* m_table = nullptr;
    QPlainTextEdit* m_detail = nullptr;
    QLabel* m_summary = nullptr;
};

}  // namespace st::ui
