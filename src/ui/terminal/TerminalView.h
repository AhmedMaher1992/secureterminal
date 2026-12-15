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
#include "sessions/Model.h"
#include "ui/terminal/Highlighter.h"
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
    /// Space between the text grid and the edges, in device-independent pixels (Phase 12; Options > Terminal padding).
    /// Views follow Preferences::terminalPadding() unless this is called.
    void setPadding(int pixels);
    [[nodiscard]] int padding() const noexcept { return m_padding; }
    void setCopyOnSelect(bool enabled) noexcept { m_copyOnSelect = enabled; }

    /// Keyword highlighting (profile rules; applied when visible rows are painted).
    void setHighlightRules(const std::vector<st::sessions::HighlightRule>& rules);
    [[nodiscard]] Highlighter& highlighter() noexcept { return m_highlighter; }
    /// Links: http/https URLs in the text and OSC 8 hyperlinks. Ctrl+hover underlines, Ctrl+click asks for
    /// confirmation (showing the full target) and only then opens. Off when the profile switches links off.
    void setLinksEnabled(bool enabled);
    [[nodiscard]] bool linksEnabled() const noexcept { return m_linksEnabled; }
    struct LinkHit {
        std::int64_t line = 0;
        int startCol = 0;
        int endCol = 0;
        QString target;
        bool fromOsc8 = false;
    };
    /// The link under a viewport position, if any (http/https only).
    [[nodiscard]] std::optional<LinkHit> linkAt(const QPoint& pos) const;
    [[nodiscard]] const std::optional<LinkHit>& hoveredLink() const noexcept { return m_hoverLink; }
    /// Replaces the confirmation dialog and the opener (tests). The confirmation receives the full target.
    void setLinkHandlers(std::function<bool(const QString&)> confirm, std::function<void(const QString&)> open);
    /// Ctrl+click on `pos`: returns true when a link was there (opened or declined).
    bool activateLinkAt(const QPoint& pos);
    /// Finds http/https URLs in plain text (exposed for tests): [start, end) UTF-16 ranges.
    [[nodiscard]] static std::vector<std::pair<qsizetype, qsizetype>> findUrls(const QString& text);

    /// What BEL (0x07) from the terminal does. Bells are rate-limited (one per 200 ms) so a program printing BEL in a
    /// loop cannot flood the desktop with sounds or flashes.
    enum class BellMode { None, Visual, Audible };
    void setBellMode(BellMode mode) noexcept { m_bellMode = mode; }
    [[nodiscard]] BellMode bellMode() const noexcept { return m_bellMode; }
    void ringBell();
    [[nodiscard]] int bellsRung() const noexcept { return m_bellsRung; }      // after rate limiting (tests)
    [[nodiscard]] bool isFlashing() const noexcept { return m_flashing; }
    void setWorkspaceInputHandlers(std::function<void(const QByteArray&)> keyboard,
                                   std::function<void(const QString&)> pasteHandler) {
        m_keyboardInput = std::move(keyboard);
        m_pasteInput = std::move(pasteHandler);
    }

    /// docs/security/locking.md. ReadOnly: the text can be read, scrolled and copied; nothing the user does here reaches the
    /// session. Hidden: nothing of the text leaves the view either: not painted, not readable through UI Automation, not
    /// copied, not found.
    enum class Lock { None, ReadOnly, Hidden };
    void setLock(Lock lock);
    [[nodiscard]] Lock lock() const noexcept { return m_lock; }

    // Application shortcuts must reach the QAction layer instead of the terminal. The predicate is asked during
    // ShortcutOverride; returning true leaves the key to the window's shortcut system. Everything else is the terminal's.
    void setApplicationChordPredicate(std::function<bool(const QKeyEvent&)> predicate) { m_appChord = std::move(predicate); }

    [[nodiscard]] int columns() const noexcept { return m_cols; }
    [[nodiscard]] int rows() const noexcept { return m_rows; }
    [[nodiscard]] qint64 paintedFrames() const noexcept { return m_paintedFrames; }
    [[nodiscard]] int scrollOffset() const noexcept { return m_scrollOffset; }
    /// Phase 13: the rows shown now, top to bottom, joined by '\n', trailing blanks removed (accessibility).
    [[nodiscard]] QString visibleText() const;
    /// Phase 13 (accessibility): the cursor's offset in visibleText() (0 when it is not on screen), the rectangle of the
    /// character at `offset` in viewport coordinates, and the offset of the character at a viewport point.
    [[nodiscard]] int cursorTextOffset() const;
    [[nodiscard]] QRect characterRect(int offset) const;
    [[nodiscard]] int textOffsetAt(const QPoint& viewportPos) const;

    // Clipboard and scrolling operations (also bound to keys and the context menu).
    void copySelection();
    void paste();
    void selectAll();
    void openSearch();
    void closeSearch();
    void findNext();      // the find bar's down arrow / Enter
    void findPrevious();  // the find bar's up arrow / Shift+Enter

    // Find bar state (tests and accessibility).
    [[nodiscard]] bool isSearchOpen() const;
    [[nodiscard]] QLineEdit* searchEdit() const noexcept { return m_searchEdit; }
    [[nodiscard]] QCheckBox* searchCaseOption() const noexcept { return m_searchCase; }
    [[nodiscard]] QCheckBox* searchWholeWordOption() const noexcept { return m_searchWholeWord; }
    [[nodiscard]] QComboBox* searchScopeOption() const noexcept { return m_searchScope; }
    [[nodiscard]] std::optional<TerminalSearchMatch> currentSearchMatch() const { return m_searchMatch; }
    [[nodiscard]] bool searchInProgress() const noexcept { return m_searchTimer.isActive(); }
    void scrollToBottom();
    void scrollLines(int lines);

    [[nodiscard]] QSize sizeHint() const override;

signals:
    void startLoggingRequested();
    /// The context menu is complete and about to open; the window may add to it.
    void contextMenuOpening(QMenu* menu);
    void toggleLoggingPauseRequested();
    void stopLoggingRequested();

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    bool event(QEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;
    bool focusNextPrevChild(bool next) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    void leaveEvent(QEvent* event) override;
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
    void applyPadding(int pixels);
    void applyScrollBarColors();
    [[nodiscard]] std::int64_t topLine() const;
    [[nodiscard]] st::term::LinePoint pointAt(const QPoint& pos, bool clampRows = true) const;
    [[nodiscard]] st::term::MouseEvent mouseEventAt(const QMouseEvent& e, st::term::MouseAction action) const;
    [[nodiscard]] bool mouseReportingActive(Qt::KeyboardModifiers modifiers) const;
    void updateLinkHover(const QPoint& pos, Qt::KeyboardModifiers modifiers);
    void syncGeometryToViewport();
    void syncScrollBar();
    void updateRow(int visibleRow);
    void restartCursorBlink();
    void setScrollOffset(int offset);
    void startSearch(TerminalSearchProvider::Direction direction);
    void positionAtMatch(const TerminalSearchMatch& match);
    void sendKeyboardInput(const QByteArray& bytes);

    st::terminal::TerminalSession* m_session = nullptr;
    Lock m_lock = Lock::None;
    std::function<bool(const QKeyEvent&)> m_appChord;
    std::function<void(const QByteArray&)> m_keyboardInput;
    std::function<void(const QString&)> m_pasteInput;
    std::unique_ptr<TerminalRenderer> m_renderer;
    int m_cols = 80;
    int m_padding = 4;
    bool m_paddingOverridden = false;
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
    Highlighter m_highlighter;
    bool m_linksEnabled = true;
    std::optional<LinkHit> m_hoverLink;
    std::function<bool(const QString&)> m_confirmLink;
    std::function<void(const QString&)> m_openLink;
    BellMode m_bellMode = BellMode::Visual;
    QElapsedTimer m_lastBell;
    int m_bellsRung = 0;
    bool m_flashing = false;
    bool m_selecting = false;
    int m_clickCount = 0;
    QElapsedTimer m_clickTimer;
    QPoint m_lastClickPos;
    int m_pressedButton = -1;
    qint64 m_paintedFrames = 0;
    // Phase 13: text-changed notifications for assistive technology, at most every 250 ms, only while one listens.
    QTimer m_accessibleTimer;
    QString m_accessibleText;
    int m_accessibleCursor = -1;
    void notifyAccessibility();
    bool m_syncing = false;
};

}  // namespace st::ui
