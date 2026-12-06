#pragma once

#include <QAbstractScrollArea>
#include <QByteArray>
#include <QElapsedTimer>
#include <QPointer>
#include <QTimer>
#include <functional>
#include <memory>
#include <optional>

#include "terminal/core/Selection.h"
#include "ui/terminal/TerminalRenderer.h"
#include "ui/terminal/TerminalSearchProvider.h"

namespace st::terminal {
class TerminalSession;
}

class QCheckBox;
class QComboBox;
class QFrame;
class QLabel;
class QLineEdit;

namespace st::ui {

// Qt widget around a TerminalSession. It owns no terminal state and does no
// parsing: it draws through a TerminalRenderer, turns key/mouse/wheel events
// into session calls, and keeps the scrollbar and cell grid in sync with the
// viewport size. All content comes from the session's engine.
class TerminalView : public QAbstractScrollArea {
    Q_OBJECT
public:
    explicit TerminalView(QWidget* parent = nullptr);
    ~TerminalView() override;

    // The session is not owned. One view per session: the view consumes the
    // engine's damage information.
    void setSession(st::terminal::TerminalSession* session);
    [[nodiscard]] st::terminal::TerminalSession* session() const noexcept { return m_session; }

    void setRenderer(std::unique_ptr<TerminalRenderer> renderer);
    [[nodiscard]] TerminalRenderer& renderer() noexcept { return *m_renderer; }

    void setFontConfig(const TerminalFontConfig& config);
    [[nodiscard]] TerminalFontConfig fontConfig() const { return m_renderer->fontConfig(); }
    void setPalette(const TerminalPalette& palette);
    void setCopyOnSelect(bool enabled) noexcept { m_copyOnSelect = enabled; }
    void setWorkspaceInputHandlers(std::function<void(const QByteArray&)> keyboard,
                                   std::function<void(const QString&)> pasteHandler) {
        m_keyboardInput = std::move(keyboard);
        m_pasteInput = std::move(pasteHandler);
    }

    // Application shortcuts must reach the QAction layer instead of the terminal. The predicate is asked during
    // ShortcutOverride; returning true leaves the key to the window's shortcut system. Everything else is the terminal's.
    void setApplicationChordPredicate(std::function<bool(const QKeyEvent&)> predicate) { m_appChord = std::move(predicate); }

    [[nodiscard]] int columns() const noexcept { return m_cols; }
    [[nodiscard]] int rows() const noexcept { return m_rows; }
    [[nodiscard]] qint64 paintedFrames() const noexcept { return m_paintedFrames; }
    [[nodiscard]] int scrollOffset() const noexcept { return m_scrollOffset; }

    // Clipboard and scrolling operations (also bound to keys and the context menu).
    void copySelection();
    void paste();
    void selectAll();
    void openSearch();
    void closeSearch();
    void scrollToBottom();
    void scrollLines(int lines);

    [[nodiscard]] QSize sizeHint() const override;

signals:
    void startLoggingRequested();
    void toggleLoggingPauseRequested();
    void stopLoggingRequested();

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    bool event(QEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;
    bool focusNextPrevChild(bool next) override;
    void keyPressEvent(QKeyEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void focusInEvent(QFocusEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;
    void inputMethodEvent(QInputMethodEvent* event) override;
    QVariant inputMethodQuery(Qt::InputMethodQuery query) const override;
    void contextMenuEvent(QContextMenuEvent* event) override;

private slots:
    void onSessionUpdated();
    void onScrollBarChanged(int value);
    void onBlinkTimer();
    void advanceSearch();

private:
    [[nodiscard]] std::int64_t topLine() const;
    [[nodiscard]] st::term::LinePoint pointAt(const QPoint& pos, bool clampRows = true) const;
    [[nodiscard]] st::term::MouseEvent mouseEventAt(const QMouseEvent& e, st::term::MouseAction action) const;
    [[nodiscard]] bool mouseReportingActive(Qt::KeyboardModifiers modifiers) const;
    void syncGeometryToViewport();
    void syncScrollBar();
    void updateRow(int visibleRow);
    void restartCursorBlink();
    void setScrollOffset(int offset);
    void startSearch(TerminalSearchProvider::Direction direction);
    void positionAtMatch(const TerminalSearchMatch& match);
    void sendKeyboardInput(const QByteArray& bytes);

    st::terminal::TerminalSession* m_session = nullptr;
    std::function<bool(const QKeyEvent&)> m_appChord;
    std::function<void(const QByteArray&)> m_keyboardInput;
    std::function<void(const QString&)> m_pasteInput;
    std::unique_ptr<TerminalRenderer> m_renderer;
    int m_cols = 80;
    int m_rows = 24;
    int m_scrollOffset = 0;
    std::int64_t m_lastScreenTop = 0;
    int m_lastCursorRow = -1;
    int m_lastCursorCol = -1;
    std::uint64_t m_lastSelectionRevision = 0;

    QTimer m_blinkTimer;
    QTimer m_searchTimer;
    QFrame* m_searchBar = nullptr;
    QLineEdit* m_searchEdit = nullptr;
    QCheckBox* m_searchCase = nullptr;
    QCheckBox* m_searchWholeWord = nullptr;
    QComboBox* m_searchScope = nullptr;
    QLabel* m_searchStatus = nullptr;
    TerminalSearchProvider m_searchProvider;
    std::optional<TerminalSearchMatch> m_searchMatch;
    QString m_searchQuery;
    TerminalSearchProvider::Direction m_searchDirection = TerminalSearchProvider::Direction::Forward;
    bool m_cursorPhaseOn = true;
    bool m_copyOnSelect = false;
    bool m_selecting = false;
    int m_clickCount = 0;
    QElapsedTimer m_clickTimer;
    QPoint m_lastClickPos;
    int m_pressedButton = -1;
    qint64 m_paintedFrames = 0;
    bool m_syncing = false;
};

}  // namespace st::ui
