#pragma once

#include <QDialog>
#include <functional>

#include "sessions/Model.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;

namespace st::sessions {
class SessionManager;
}

namespace st::ui {

/// One credential set: name, user name, kind, "always ask", and its secret, which goes straight to the Windows credential
/// store (docs/sessions/session-manager.md).
class CredentialSetEditor : public QDialog {
    Q_OBJECT
public:
    /// An empty id: a new set.
    CredentialSetEditor(st::sessions::SessionManager& manager, st::sessions::CredentialSet set, QWidget* parent = nullptr);
    [[nodiscard]] QLineEdit* nameEdit() const noexcept { return m_name; }
    [[nodiscard]] QLineEdit* userEdit() const noexcept { return m_user; }
    [[nodiscard]] QComboBox* kindBox() const noexcept { return m_kind; }
    [[nodiscard]] QCheckBox* alwaysAskCheck() const noexcept { return m_alwaysAsk; }
    [[nodiscard]] QLineEdit* secretEdit() const noexcept { return m_secret; }
    [[nodiscard]] QCheckBox* removeSecretCheck() const noexcept { return m_remove; }
    [[nodiscard]] QLabel* problem() const noexcept { return m_problem; }
    [[nodiscard]] const st::sessions::Id& savedId() const noexcept { return m_set.id; }

public slots:
    void accept() override;
    void reject() override;

private:
    void refresh();
    st::sessions::SessionManager& m_manager;
    st::sessions::CredentialSet m_set;
    bool m_hasSecret = false;
    QLineEdit* m_name = nullptr;
    QLineEdit* m_user = nullptr;
    QComboBox* m_kind = nullptr;
    QCheckBox* m_alwaysAsk = nullptr;
    QLabel* m_secretLabel = nullptr;
    QLineEdit* m_secret = nullptr;
    QLabel* m_state = nullptr;
    QCheckBox* m_remove = nullptr;
    QLabel* m_problem = nullptr;
};

/// Sessions > Credential Sets...: create, edit, delete.
class CredentialSetsDialog : public QDialog {
    Q_OBJECT
public:
    explicit CredentialSetsDialog(st::sessions::SessionManager& manager, QWidget* parent = nullptr);
    ~CredentialSetsDialog() override;
    [[nodiscard]] QListWidget* list() const noexcept { return m_list; }
    [[nodiscard]] QLabel* details() const noexcept { return m_details; }
    /// Tests: the question before a set is deleted; its text names the sessions that use it.
    std::function<bool(const QString& question)> confirm;

    void addSet();
    void editSelected();
    void deleteSelected();

private:
    void reload();
    void refresh();
    [[nodiscard]] QString selectedId() const;
    st::sessions::SessionManager& m_manager;
    QListWidget* m_list = nullptr;
    QLabel* m_details = nullptr;
    QPushButton* m_edit = nullptr;
    QPushButton* m_delete = nullptr;
    int m_observer = 0;
};

}  // namespace st::ui
