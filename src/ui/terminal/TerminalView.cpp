#include "ui/Preferences.h"
#include "ui/terminal/TerminalView.h"

#include <QAccessible>
#include <QApplication>
#include <QCursor>
#include <QDesktopServices>
#include <QRegularExpression>
#include <QUrl>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QFrame>
#include <QGuiApplication>
#include <QInputMethodEvent>
#include <QLabel>
#include <QLineEdit>
#include <QHBoxLayout>
#include <QMenu>
#include <QMessageBox>
#include <QPaintEvent>
#include <QPainter>
#include <QScrollBar>
#include <QToolButton>
#include <algorithm>
#include <cmath>

#include "terminal/TerminalSession.h"
#include "ui/ShortcutRegistry.h"
#include "ui/terminal/KeyMapper.h"
#include "ui/terminal/PainterRenderer.h"
#include "ui/terminal/TerminalAccessible.h"

namespace st::ui {

using st::term::LinePoint;
using st::term::MouseAction;
using st::term::SelectionMode;

namespace {

int mouseButtonIndex(Qt::MouseButton b) noexcept {
    switch (b) {
        case Qt::LeftButton: return 0;
        case Qt::MiddleButton: return 1;
        case Qt::RightButton: return 2;
        default: return -1;
    }
}

bool isLocalChord(const QKeyEvent& e) {
    const auto m = e.modifiers();
    const bool ctrl = (m & Qt::ControlModifier) != 0;
    const bool shift = (m & Qt::ShiftModifier) != 0;
    const int k = e.key();
    if (st::ui::viewCommandFor(e)) {  // Copy / Paste / Select All / Find as currently bound (customisable)
        return true;
    }
    if (ctrl && !shift && k == Qt::Key_Insert) {
        return true;
    }
    if (shift && !ctrl && (k == Qt::Key_Insert || k == Qt::Key_PageUp || k == Qt::Key_PageDown ||
                           k == Qt::Key_Home || k == Qt::Key_End)) {
        return true;
    }
    return (ctrl && (k == Qt::Key_V || k == Qt::Key_Home || k == Qt::Key_End)) ||
           (ctrl && (k == Qt::Key_Plus || k == Qt::Key_Equal || k == Qt::Key_Minus || k == Qt::Key_0));
}

}  // namespace

TerminalView::TerminalView(QWidget* parent)
    : QAbstractScrollArea(parent), m_renderer(std::make_unique<PainterRenderer>()) {
    TerminalAccessible::install();  // Phase 13: the screen's text for assistive technology
    m_accessibleTimer.setSingleShot(true);
    m_accessibleTimer.setInterval(250);
    connect(&m_accessibleTimer, &QTimer::timeout, this, &TerminalView::notifyAccessibility);
    setFrameShape(QFrame::NoFrame);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    setFocusPolicy(Qt::StrongFocus);
    setAttribute(Qt::WA_InputMethodEnabled, true);
    viewport()->setAttribute(Qt::WA_OpaquePaintEvent, true);
    viewport()->setAutoFillBackground(false);
    viewport()->setCursor(Qt::IBeamCursor);
    viewport()->setMouseTracking(true);

    TerminalFontConfig font;
    font.family = defaultMonospaceFamily();
    m_renderer->setFont(font, devicePixelRatioF());

    connect(verticalScrollBar(), &QScrollBar::valueChanged, this, &TerminalView::onScrollBarChanged);
    m_blinkTimer.setInterval(530);
    connect(&m_blinkTimer, &QTimer::timeout, this, &TerminalView::onBlinkTimer);
    m_blinkTimer.start();

    m_searchBar = new QFrame(viewport());
    m_searchBar->setFrameShape(QFrame::StyledPanel);
    m_searchBar->setAutoFillBackground(true);
    auto* searchLayout = new QHBoxLayout(m_searchBar);
    searchLayout->setContentsMargins(6, 4, 6, 4);
    searchLayout->setSpacing(5);
    m_searchEdit = new QLineEdit(m_searchBar);
    m_searchEdit->setPlaceholderText(tr("Find in terminal"));
    m_searchEdit->setMinimumWidth(180);
    m_searchEdit->installEventFilter(this);
    m_searchCase = new QCheckBox(tr("Aa"), m_searchBar);
    m_searchCase->setToolTip(tr("Match case"));
    m_searchWholeWord = new QCheckBox(tr("Whole word"), m_searchBar);
    m_searchScope = new QComboBox(m_searchBar);
    m_searchScope->addItem(tr("All scrollback"), false);
    m_searchScope->addItem(tr("Visible screen"), true);
    auto* previous = new QToolButton(m_searchBar);
    previous->setText(QStringLiteral("↑"));
    previous->setToolTip(tr("Previous match (Shift+Enter)"));
    auto* next = new QToolButton(m_searchBar);
    next->setText(QStringLiteral("↓"));
    next->setToolTip(tr("Next match (Enter)"));
    auto* close = new QToolButton(m_searchBar);
    close->setText(QStringLiteral("×"));
    close->setToolTip(tr("Close search (Escape)"));
    m_searchStatus = new QLabel(m_searchBar);
    searchLayout->addWidget(m_searchEdit, 1);
    searchLayout->addWidget(m_searchCase);
    searchLayout->addWidget(m_searchWholeWord);
    searchLayout->addWidget(m_searchScope);
    searchLayout->addWidget(previous);
    searchLayout->addWidget(next);
    searchLayout->addWidget(m_searchStatus);
    searchLayout->addWidget(close);
    m_searchBar->hide();
    const auto restartSearch = [this] {
        m_searchMatch.reset();
        startSearch(TerminalSearchProvider::Direction::Forward);
    };
    connect(m_searchEdit, &QLineEdit::textChanged, this, restartSearch);
    connect(m_searchCase, &QCheckBox::toggled, this, restartSearch);
    connect(m_searchWholeWord, &QCheckBox::toggled, this, restartSearch);
    connect(m_searchScope, qOverload<int>(&QComboBox::currentIndexChanged), this, [restartSearch](int) { restartSearch(); });
    connect(previous, &QToolButton::clicked, this, [this] { startSearch(TerminalSearchProvider::Direction::Backward); });
    connect(next, &QToolButton::clicked, this, [this] { startSearch(TerminalSearchProvider::Direction::Forward); });
    connect(close, &QToolButton::clicked, this, &TerminalView::closeSearch);
    connect(m_searchEdit, &QLineEdit::returnPressed, this, [this] { startSearch(TerminalSearchProvider::Direction::Forward); });
    m_searchTimer.setSingleShot(true);
    connect(&m_searchTimer, &QTimer::timeout, this, &TerminalView::advanceSearch);
    m_padding = Preferences::instance().terminalPadding();
    connect(&Preferences::instance(), &Preferences::changed, this, [this] {
        if (!m_paddingOverridden) applyPadding(Preferences::instance().terminalPadding());
    });
    applyScrollBarColors();
    syncGeometryToViewport();
}

TerminalView::~TerminalView() = default;

void TerminalView::setSession(st::terminal::TerminalSession* session) {
    if (m_session != nullptr) {
        disconnect(m_session, nullptr, this, nullptr);
    }
    m_session = session;
    m_scrollOffset = 0;
    if (m_session != nullptr) {
        // Never touch a destroyed session (e.g. focus-out during window teardown).
        connect(m_session, &QObject::destroyed, this, [this] { m_session = nullptr; });
        connect(m_session, &st::terminal::TerminalSession::updated, this, &TerminalView::onSessionUpdated);
        connect(m_session, &st::terminal::TerminalSession::selectionChanged, viewport(),
                qOverload<>(&QWidget::update));
        m_lastScreenTop = m_session->terminal().screenTopLine();
        syncGeometryToViewport();
    }
    viewport()->update();
}

void TerminalView::setRenderer(std::unique_ptr<TerminalRenderer> renderer) {
    const TerminalFontConfig font = m_renderer->fontConfig();
    const TerminalPalette palette = m_renderer->palette();
    m_renderer = std::move(renderer);
    m_renderer->setFont(font, devicePixelRatioF());
    m_renderer->setPalette(palette);
    syncGeometryToViewport();
    viewport()->update();
}

void TerminalView::setFontConfig(const TerminalFontConfig& config) {
    m_renderer->setFont(config, devicePixelRatioF());
    syncGeometryToViewport();
    viewport()->update();
}

void TerminalView::setPalette(const TerminalPalette& palette) {
    m_renderer->setPalette(palette);
    applyScrollBarColors();
    viewport()->update();
}

void TerminalView::setPadding(int pixels) {
    m_paddingOverridden = true;
    applyPadding(pixels);
}

void TerminalView::applyPadding(int pixels) {
    pixels = std::clamp(pixels, 0, Preferences::kMaxTerminalPadding);
    if (pixels == m_padding) return;
    m_padding = pixels;
    syncGeometryToViewport();
    viewport()->update();
}

void TerminalView::applyScrollBarColors() {
    // Phase 12: the platform scroll bar was a light strip beside a dark terminal. It now takes the terminal's colours:
    // the track is the background, the handle a mix of background and text.
    const QColor bg = QColor::fromRgba(m_renderer->palette().background);
    const QColor fg = QColor::fromRgba(m_renderer->palette().foreground);
    const auto mix = [&](double t) {
        return QColor::fromRgbF(static_cast<float>(bg.redF() + (fg.redF() - bg.redF()) * t), static_cast<float>(bg.greenF() + (fg.greenF() - bg.greenF()) * t),
                                static_cast<float>(bg.blueF() + (fg.blueF() - bg.blueF()) * t));
    };
    const QString sheet = QStringLiteral(
                              "QScrollBar:vertical { background: %1; width: 12px; margin: 0; border: none; }"
                              "QScrollBar::handle:vertical { background: %2; min-height: 24px; border-radius: 4px; margin: 2px 2px 2px 3px; }"
                              "QScrollBar::handle:vertical:hover { background: %3; }"
                              "QScrollBar::handle:vertical:pressed { background: %4; }"
                              "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; border: none; background: none; }"
                              "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: none; }")
                              .arg(bg.name(), mix(0.28).name(), mix(0.42).name(), mix(0.55).name());
    if (verticalScrollBar()->styleSheet() != sheet) verticalScrollBar()->setStyleSheet(sheet);
}

QSize TerminalView::sizeHint() const {
    const CellMetrics& m = m_renderer->metrics();
    return QSize(static_cast<int>(std::ceil(80 * m.cellWidth)) + 2 * m_padding + verticalScrollBar()->sizeHint().width(),
                 static_cast<int>(std::ceil(24 * m.cellHeight)) + 2 * m_padding);
}

std::int64_t TerminalView::topLine() const {
    if (m_session == nullptr) {
        return 0;
    }
    return m_session->terminal().screenTopLine() - m_scrollOffset;
}

QString TerminalView::visibleText() const {
    if (m_session == nullptr || m_lock == Lock::Hidden) return {};
    const auto& term = m_session->terminal();
    std::vector<st::term::Cell> scratch;
    std::string out;
    const std::int64_t top = topLine();
    for (int r = 0; r < m_rows; ++r) {
        const std::int64_t id = top + r;
        if (r > 0) out += '\n';
        if (id < term.firstLine() || id >= term.endLine()) continue;
        bool wrapped = false;
        const auto cells = term.line(id, scratch, wrapped);
        const std::size_t start = out.size();
        for (const st::term::Cell& c : cells) {
            if (!c.isContinuation()) st::term::appendCellText(out, c, term.clusters());
        }
        while (out.size() > start && out.back() == ' ') out.pop_back();
    }
    return QString::fromStdString(out);
}

namespace {
// Start offset of every visible row in visibleText() (rows are separated by one '\n').
std::vector<int> rowStarts(const QString& text) {
    std::vector<int> starts{0};
    for (int i = 0; i < text.size(); ++i) {
        if (text[i] == QLatin1Char('\n')) starts.push_back(i + 1);
    }
    return starts;
}
}  // namespace

int TerminalView::cursorTextOffset() const {
    if (m_session == nullptr) return 0;
    const auto& cursor = m_session->terminal().cursor();
    const int row = cursor.row + m_scrollOffset;
    if (row < 0 || row >= m_rows) return 0;
    const QString text = visibleText();
    const std::vector<int> starts = rowStarts(text);
    if (row >= static_cast<int>(starts.size())) return static_cast<int>(text.size());
    const int end = row + 1 < static_cast<int>(starts.size()) ? starts[static_cast<std::size_t>(row) + 1] - 1 : static_cast<int>(text.size());
    return std::min(starts[static_cast<std::size_t>(row)] + cursor.col, end);
}

QRect TerminalView::characterRect(int offset) const {
    const QString text = visibleText();
    if (offset < 0 || offset > text.size()) return {};
    const std::vector<int> starts = rowStarts(text);
    const auto it = std::upper_bound(starts.begin(), starts.end(), offset);
    const int row = static_cast<int>(it - starts.begin()) - 1;
    const int col = offset - starts[static_cast<std::size_t>(row)];
    const CellMetrics& m = m_renderer->metrics();
    return QRect(qRound(m_padding + col * m.cellWidth), qRound(m_padding + row * m.cellHeight), qRound(m.cellWidth), qRound(m.cellHeight));
}

int TerminalView::textOffsetAt(const QPoint& viewportPos) const {
    const CellMetrics& m = m_renderer->metrics();
    const QString text = visibleText();
    const std::vector<int> starts = rowStarts(text);
    const int row = std::clamp(static_cast<int>(std::floor((viewportPos.y() - m_padding) / m.cellHeight)), 0, static_cast<int>(starts.size()) - 1);
    const int col = std::max(0, static_cast<int>(std::floor((viewportPos.x() - m_padding) / m.cellWidth)));
    const int end = row + 1 < static_cast<int>(starts.size()) ? starts[static_cast<std::size_t>(row) + 1] - 1 : static_cast<int>(text.size());
    return std::min(starts[static_cast<std::size_t>(row)] + col, end);
}

void TerminalView::notifyAccessibility() {
    if (!QAccessible::isActive()) return;
    const QString text = visibleText();
    if (text != m_accessibleText) {
        QAccessibleTextUpdateEvent update(this, 0, m_accessibleText, text);
        QAccessible::updateAccessibility(&update);
        m_accessibleText = text;
    }
    const int cursor = cursorTextOffset();
    if (cursor != m_accessibleCursor) {
        QAccessibleTextCursorEvent moved(this, cursor);
        QAccessible::updateAccessibility(&moved);
        m_accessibleCursor = cursor;
    }
}

// ----------------------------------------------------------------- geometry

void TerminalView::syncGeometryToViewport() {
    const CellMetrics& m = m_renderer->metrics();
    // The text grid starts m_padding pixels from the left and top; the same space is kept free on the right and bottom.
    const QSize size = viewport()->size() - QSize(2 * m_padding, 2 * m_padding);
    m_cols = std::max(1, static_cast<int>(std::floor(size.width() / m.cellWidth)));
    m_rows = std::max(1, static_cast<int>(std::floor(size.height() / m.cellHeight)));
    if (m_session != nullptr) {
        m_session->resize(m_cols, m_rows);
    }
    syncScrollBar();
}

void TerminalView::resizeEvent(QResizeEvent* event) {
    QAbstractScrollArea::resizeEvent(event);
    syncGeometryToViewport();
    if (m_searchBar != nullptr) {
        m_searchBar->adjustSize();
        m_searchBar->move(std::max(0, viewport()->width() - m_searchBar->width() - 12), 10);
    }
}

void TerminalView::syncScrollBar() {
    const int history = m_session != nullptr ? static_cast<int>(m_session->terminal().scrollbackSize()) : 0;
    m_syncing = true;
    QScrollBar* bar = verticalScrollBar();
    bar->setRange(0, history);
    bar->setPageStep(m_rows);
    bar->setSingleStep(1);
    bar->setValue(history - m_scrollOffset);
    m_syncing = false;
}

void TerminalView::setScrollOffset(int offset) {
    const int history = m_session != nullptr ? static_cast<int>(m_session->terminal().scrollbackSize()) : 0;
    offset = std::clamp(offset, 0, history);
    if (offset == m_scrollOffset) {
        return;
    }
    m_scrollOffset = offset;
    syncScrollBar();
    viewport()->update();
}

void TerminalView::onScrollBarChanged(int value) {
    if (m_syncing) {
        return;
    }
    setScrollOffset(verticalScrollBar()->maximum() - value);
}

void TerminalView::scrollToBottom() { setScrollOffset(0); }

void TerminalView::scrollLines(int lines) { setScrollOffset(m_scrollOffset + lines); }

void TerminalView::openSearch() {
    if (m_session == nullptr || m_searchBar == nullptr || m_lock == Lock::Hidden) return;
    m_searchBar->adjustSize();
    m_searchBar->move(std::max(0, viewport()->width() - m_searchBar->width() - 12), 10);
    m_searchBar->show();
    m_searchEdit->setFocus(Qt::ShortcutFocusReason);
    m_searchEdit->selectAll();
    if (!m_searchEdit->text().isEmpty()) startSearch(TerminalSearchProvider::Direction::Forward);
}

void TerminalView::findNext() { startSearch(TerminalSearchProvider::Direction::Forward); }
void TerminalView::findPrevious() { startSearch(TerminalSearchProvider::Direction::Backward); }
bool TerminalView::isSearchOpen() const { return m_searchBar != nullptr && m_searchBar->isVisible(); }

void TerminalView::closeSearch() {
    m_searchTimer.stop();
    m_searchProvider.cancel();
    m_searchMatch.reset();
    if (m_searchStatus != nullptr) m_searchStatus->clear();
    if (m_searchBar != nullptr) m_searchBar->hide();
    viewport()->update();
    if (m_session != nullptr) setFocus(Qt::OtherFocusReason);
}

bool TerminalView::eventFilter(QObject* watched, QEvent* event) {
    if (watched == m_searchEdit && event->type() == QEvent::KeyPress) {
        auto* key = static_cast<QKeyEvent*>(event);
        if (key->key() == Qt::Key_Escape) {
            closeSearch();
            return true;
        }
        if (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) {
            startSearch((key->modifiers() & Qt::ShiftModifier) != 0 ? TerminalSearchProvider::Direction::Backward
                                                                    : TerminalSearchProvider::Direction::Forward);
            return true;
        }
    }
    return QAbstractScrollArea::eventFilter(watched, event);
}

void TerminalView::startSearch(TerminalSearchProvider::Direction direction) {
    if (m_session == nullptr || m_searchEdit == nullptr || !m_searchBar->isVisible() || m_lock == Lock::Hidden) return;
    const QString query = m_searchEdit->text();
    m_searchTimer.stop();
    m_searchProvider.cancel();
    if (query.isEmpty()) {
        m_searchMatch.reset();
        m_searchStatus->clear();
        viewport()->update();
        return;
    }

    const auto& term = m_session->terminal();
    TerminalSearchOptions options;
    options.caseSensitive = m_searchCase->isChecked();
    options.wholeWord = m_searchWholeWord->isChecked();
    const bool visibleOnly = m_searchScope->currentData().toBool();
    if (visibleOnly) {
        options.firstLine = topLine();
        options.endLine = std::min(term.endLine(), options.firstLine + m_rows);
    }

    st::term::LinePoint from;
    if (m_searchMatch && m_searchQuery == query) {
        from = direction == TerminalSearchProvider::Direction::Forward ? m_searchMatch->end : m_searchMatch->start;
    } else if (direction == TerminalSearchProvider::Direction::Forward) {
        from = {visibleOnly ? options.firstLine : topLine(), -1};
    } else {
        from = {visibleOnly ? options.endLine - 1 : term.endLine() - 1, term.columns()};
    }
    m_searchQuery = query;
    m_searchDirection = direction;
    m_searchProvider.begin(term, query, options, from, direction, true);
    m_searchStatus->setText(tr("Searching…"));
    m_searchTimer.start(0);
}

void TerminalView::advanceSearch() {
    if (m_session == nullptr || !m_searchProvider.active()) return;
    const bool done = m_searchProvider.advance(256);
    if (m_searchProvider.found()) {
        m_searchMatch = m_searchProvider.match();
        positionAtMatch(*m_searchMatch);
        const std::int64_t number = m_searchMatch->start.line + 1;
        m_searchStatus->setText(tr("Line %1").arg(number));
        viewport()->update();
    } else if (done) {
        m_searchMatch.reset();
        m_searchStatus->setText(tr("No match"));
        viewport()->update();
    } else {
        m_searchStatus->setText(tr("Searching… %1 lines").arg(m_searchProvider.scannedLines()));
        m_searchTimer.start(0);
    }
}

void TerminalView::positionAtMatch(const TerminalSearchMatch& match) {
    if (m_session == nullptr) return;
    const std::int64_t screenTop = m_session->terminal().screenTopLine();
    setScrollOffset(static_cast<int>(screenTop - match.start.line));
}

// ------------------------------------------------------------------ updates

void TerminalView::updateRow(int visibleRow) {
    if (visibleRow < 0 || visibleRow >= m_rows) {
        return;
    }
    const qreal ch = m_renderer->metrics().cellHeight;
    const int y0 = static_cast<int>(std::floor(visibleRow * ch)) + m_padding;
    const int y1 = static_cast<int>(std::ceil((visibleRow + 1) * ch)) + m_padding;
    viewport()->update(QRect(0, y0, viewport()->width(), y1 - y0));
}

void TerminalView::onSessionUpdated() {
    if (m_session == nullptr) {
        return;
    }
    // Throttled, not debounced: a continuous flood still reports at most every 250 ms (and nothing without a listener).
    if (QAccessible::isActive() && !m_accessibleTimer.isActive()) m_accessibleTimer.start();
    st::term::Terminal& term = m_session->terminal();
    const std::int64_t prevTop = topLine();
    const std::int64_t screenTop = term.screenTopLine();
    const std::int64_t delta = screenTop - m_lastScreenTop;
    m_lastScreenTop = screenTop;

    // While reading history, keep the same lines on screen as new output arrives.
    int offset = m_scrollOffset;
    if (term.alternateScreenActive()) {
        offset = 0;
    } else if (offset > 0 && delta > 0) {
        offset += static_cast<int>(delta);
    }
    offset = std::clamp(offset, 0, static_cast<int>(term.scrollbackSize()));
    const bool offsetChanged = offset != m_scrollOffset;
    m_scrollOffset = offset;
    const std::int64_t newTop = topLine();

    bool full = term.allDirty() || (offsetChanged && newTop != prevTop);
    if (m_cols != term.cols() || m_rows != term.rows()) {
        m_cols = term.cols();
        m_rows = term.rows();
        full = true;
    }
    if (m_session->selection().revision() != m_lastSelectionRevision) {
        m_lastSelectionRevision = m_session->selection().revision();
        full = true;
    }

    const auto& cursor = term.cursor();
    if (full) {
        viewport()->update();
    } else {
        for (int r = 0; r < term.rows(); ++r) {
            if (term.rowDirty(r)) {
                updateRow(static_cast<int>(screenTop + r - newTop));
            }
        }
        if (cursor.row != m_lastCursorRow || cursor.col != m_lastCursorCol) {
            updateRow(static_cast<int>(screenTop + m_lastCursorRow - newTop));
            updateRow(static_cast<int>(screenTop + cursor.row - newTop));
        }
    }
    if (cursor.row != m_lastCursorRow || cursor.col != m_lastCursorCol) {
        m_lastCursorRow = cursor.row;
        m_lastCursorCol = cursor.col;
        m_cursorPhaseOn = true;
    }
    term.clearDamage();
    syncScrollBar();
}

void TerminalView::restartCursorBlink() {
    m_cursorPhaseOn = true;
    m_blinkTimer.start();
    if (m_session != nullptr) {
        const auto& term = m_session->terminal();
        updateRow(static_cast<int>(term.screenTopLine() + term.cursor().row - topLine()));
    }
}

void TerminalView::onBlinkTimer() {
    if (m_session == nullptr) {
        return;
    }
    const auto& term = m_session->terminal();
    const bool blinking = hasFocus() && term.cursor().visible && term.cursor().blinking;
    if (blinking) {
        m_cursorPhaseOn = !m_cursorPhaseOn;
    } else if (m_cursorPhaseOn) {
        return;
    } else {
        m_cursorPhaseOn = true;
    }
    updateRow(static_cast<int>(term.screenTopLine() + term.cursor().row - topLine()));
}

// ------------------------------------------------------------------ painting

void TerminalView::setLock(Lock lock) {
    if (m_lock == lock) return;
    m_lock = lock;
    if (lock != Lock::None) {
        m_selecting = false;
        m_pressedButton = -1;
        updateLinkHover(QPoint(-1, -1), Qt::NoModifier);
    }
    if (lock == Lock::Hidden) {
        closeSearch();
        if (m_session != nullptr) m_session->clearSelection();
        m_accessibleText.clear();
    }
    viewport()->update();
    if (QAccessible::isActive()) {
        QAccessibleEvent changed(this, QAccessible::DescriptionChanged);  // "Locked; the output is hidden."
        QAccessible::updateAccessibility(&changed);
    }
}

void TerminalView::paintEvent(QPaintEvent* event) {
    QPainter painter(viewport());
    if (m_lock == Lock::Hidden) {  // also for a picture of the view itself
        painter.fillRect(event->rect(), QColor::fromRgba(m_renderer->palette().background));
        return;
    }
    ++m_paintedFrames;
    FrameParams frame;
    if (m_session != nullptr) {
        const st::term::Terminal& term = m_session->terminal();
        frame.terminal = &term;
        frame.selection = &m_session->selection();
        frame.searchMatch = m_searchMatch;
        frame.topLine = topLine();
        frame.visibleRows = m_rows;
        frame.cursorFocused = hasFocus();
        frame.showCursor = term.cursor().visible && (!hasFocus() || !term.cursor().blinking || m_cursorPhaseOn);
    }
    m_highlighter.beginFrame();
    if (m_session != nullptr && (m_highlighter.activeRules() > 0 || m_hoverLink)) {
        frame.decorator = &m_highlighter;
    }
    if (m_padding > 0) {
        // The padding is background; the renderer paints the grid in its own coordinates.
        painter.fillRect(event->rect(), QColor::fromRgba(m_renderer->palette().background));
        painter.translate(m_padding, m_padding);
    }
    m_renderer->paint(painter, QRectF(event->rect()).translated(-m_padding, -m_padding), frame);
    painter.resetTransform();
    if (m_flashing) {
        // Visual bell: a short translucent wash over the whole terminal.
        const QRgb bg = m_renderer->palette().background;
        const bool darkBackground = qGray(bg) < 128;
        painter.fillRect(event->rect(), darkBackground ? QColor(255, 255, 255, 70) : QColor(0, 0, 0, 50));
    }
}

void TerminalView::ringBell() {
    if (m_bellMode == BellMode::None) return;
    if (m_lastBell.isValid() && m_lastBell.elapsed() < 200) return;
    m_lastBell.start();
    ++m_bellsRung;
    if (m_bellMode == BellMode::Audible) {
        QApplication::beep();
        return;
    }
    m_flashing = true;
    viewport()->update();
    QTimer::singleShot(150, this, [this] {
        m_flashing = false;
        viewport()->update();
    });
}

bool TerminalView::event(QEvent* e) {
    switch (e->type()) {
        case QEvent::ShortcutOverride: {
            auto* key = static_cast<QKeyEvent*>(e);
            if (m_appChord && m_appChord(*key)) {
                break;  // an application shortcut: not ours
            }
            const st::term::InputModes modes =
                m_session != nullptr ? m_session->terminal().inputModes() : st::term::InputModes{};
            if (isLocalChord(*key) || !encodeQtKey(*key, modes).empty()) {
                e->accept();
                return true;
            }
            if (key->key() == Qt::Key_C && (key->modifiers() & Qt::ControlModifier) != 0 && m_session != nullptr &&
                m_session->selection().active()) {
                e->accept();
                return true;
            }
            break;
        }
        case QEvent::DevicePixelRatioChange:
            m_renderer->setFont(m_renderer->fontConfig(), devicePixelRatioF());
            syncGeometryToViewport();
            viewport()->update();
            break;
        default: break;
    }
    return QAbstractScrollArea::event(e);
}

bool TerminalView::focusNextPrevChild(bool) { return false; }  // Tab belongs to the terminal

// ------------------------------------------------------------------ keyboard

void TerminalView::keyPressEvent(QKeyEvent* event) {
    if (m_session == nullptr) {
        QAbstractScrollArea::keyPressEvent(event);
        return;
    }
    if (event->key() == Qt::Key_Control) {
        updateLinkHover(viewport()->mapFromGlobal(QCursor::pos()), event->modifiers() | Qt::ControlModifier);
    }
    const auto mods = event->modifiers();
    const bool ctrl = (mods & Qt::ControlModifier) != 0;
    const bool shift = (mods & Qt::ShiftModifier) != 0;
    const int key = event->key();

    // The customisable bindings come first (ShortcutRegistry); the fixed conventions below (Ctrl+C with a selection,
    // Ctrl+Insert, Ctrl+V, Shift+Insert) are not editable and always work.
    const auto command = st::ui::viewCommandFor(*event);
    if (m_lock == Lock::Hidden) {
        event->accept();
        return;
    }
    if (command == st::ui::ActionId::Find) {
        openSearch();
    } else if (command == st::ui::ActionId::Copy) {
        copySelection();
    } else if (command == st::ui::ActionId::Paste) {
        paste();
    } else if (command == st::ui::ActionId::SelectAll) {
        selectAll();
    } else if (key == Qt::Key_Escape && m_searchBar->isVisible()) {
        closeSearch();
    } else if ((ctrl && !shift && key == Qt::Key_C && m_session->selection().active()) || (ctrl && !shift && key == Qt::Key_Insert)) {
        copySelection();
    } else if ((ctrl && !shift && key == Qt::Key_V) || (shift && !ctrl && key == Qt::Key_Insert)) {
        paste();
    } else if (ctrl && key == Qt::Key_Home) {
        scrollLines(1 << 30);
    } else if (ctrl && key == Qt::Key_End) {
        scrollToBottom();
    } else if (shift && !ctrl && key == Qt::Key_PageUp) {
        scrollLines(m_rows - 1);
    } else if (shift && !ctrl && key == Qt::Key_PageDown) {
        scrollLines(-(m_rows - 1));
    } else if (shift && !ctrl && key == Qt::Key_Home) {
        scrollLines(1 << 30);
    } else if (shift && !ctrl && key == Qt::Key_End) {
        scrollToBottom();
    } else if (m_lock != Lock::None) {
        // Only reading, scrolling and copying.
    } else if (ctrl && (key == Qt::Key_Plus || key == Qt::Key_Equal || key == Qt::Key_Minus || key == Qt::Key_0)) {
        TerminalFontConfig font = m_renderer->fontConfig();
        font.pointSize = key == Qt::Key_0 ? 11.0 : std::clamp(font.pointSize + (key == Qt::Key_Minus ? -1.0 : 1.0), 6.0, 48.0);
        setFontConfig(font);
    } else {
        const std::string bytes = encodeQtKey(*event, m_session->terminal().inputModes());
        if (!bytes.empty()) {
            scrollToBottom();
            sendKeyboardInput(QByteArray(bytes.data(), static_cast<qsizetype>(bytes.size())));
            restartCursorBlink();
        }
    }
    event->accept();
}

void TerminalView::inputMethodEvent(QInputMethodEvent* event) {
    if (m_session != nullptr && m_lock == Lock::None && !event->commitString().isEmpty()) {
        scrollToBottom();
        sendKeyboardInput(event->commitString().toUtf8());
    }
    event->accept();
}

QVariant TerminalView::inputMethodQuery(Qt::InputMethodQuery query) const {
    if (query == Qt::ImCursorRectangle && m_session != nullptr) {
        const CellMetrics& m = m_renderer->metrics();
        const auto& c = m_session->terminal().cursor();
        return QRectF(m_padding + c.col * m.cellWidth, m_padding + c.row * m.cellHeight, m.cellWidth, m.cellHeight).toAlignedRect();
    }
    return QAbstractScrollArea::inputMethodQuery(query);
}

void TerminalView::focusInEvent(QFocusEvent* event) {
    QAbstractScrollArea::focusInEvent(event);
    if (m_session != nullptr && m_lock == Lock::None) {  // a focus report is input, too
        m_session->sendFocus(true);
    }
    restartCursorBlink();
}

void TerminalView::focusOutEvent(QFocusEvent* event) {
    QAbstractScrollArea::focusOutEvent(event);
    if (m_session != nullptr) {
        if (m_lock == Lock::None) m_session->sendFocus(false);
        const auto& term = m_session->terminal();
        updateRow(static_cast<int>(term.screenTopLine() + term.cursor().row - topLine()));
    }
}

// --------------------------------------------------------------------- links and highlighting

void TerminalView::setHighlightRules(const std::vector<st::sessions::HighlightRule>& rules) {
    m_highlighter.setRules(rules);
    viewport()->update();
}

void TerminalView::setLinksEnabled(bool enabled) {
    m_linksEnabled = enabled;
    if (!enabled && m_hoverLink) {
        m_hoverLink.reset();
        m_highlighter.setLinkUnderline(std::nullopt, 0, -1);
        viewport()->unsetCursor();
        viewport()->update();
    }
}

void TerminalView::setLinkHandlers(std::function<bool(const QString&)> confirm, std::function<void(const QString&)> open) {
    m_confirmLink = std::move(confirm);
    m_openLink = std::move(open);
}

std::vector<std::pair<qsizetype, qsizetype>> TerminalView::findUrls(const QString& text) {
    // Scheme, then characters that commonly appear in URLs; trailing punctuation that usually ends a sentence is trimmed
    // and an unbalanced closing parenthesis is left out ("(see https://x/y)").
    static const QRegularExpression re(QStringLiteral(R"((?i)\bhttps?://[^\s<>"'`\x{2018}-\x{201D}]+)"));
    std::vector<std::pair<qsizetype, qsizetype>> out;
    auto it = re.globalMatch(text);
    while (it.hasNext()) {
        const auto m = it.next();
        qsizetype start = m.capturedStart();
        qsizetype end = m.capturedEnd();
        while (end > start && QStringLiteral(".,;:!?").contains(text[end - 1])) --end;
        const QString candidate = text.mid(start, end - start);
        if (candidate.endsWith(QLatin1Char(')')) && candidate.count(QLatin1Char('(')) < candidate.count(QLatin1Char(')'))) --end;
        if (end - start > 8) out.emplace_back(start, end);
    }
    return out;
}

std::optional<TerminalView::LinkHit> TerminalView::linkAt(const QPoint& pos) const {
    if (m_session == nullptr || !m_linksEnabled || pos.y() < m_padding || m_lock != Lock::None) {
        return std::nullopt;
    }
    const st::term::Terminal& term = m_session->terminal();
    const LinePoint p = pointAt(pos);
    std::vector<st::term::Cell> scratch;
    bool wrapped = false;
    const auto cells = term.line(p.line, scratch, wrapped);
    if (p.col >= static_cast<int>(cells.size())) {
        return std::nullopt;
    }
    auto accept = [](const QString& target) {
        const QUrl url(target, QUrl::StrictMode);
        const QString scheme = url.scheme().toLower();
        return url.isValid() && (scheme == QLatin1String("http") || scheme == QLatin1String("https")) && !url.host().isEmpty();
    };
    // OSC 8 first: the application said explicitly what the text links to.
    const std::uint16_t id = cells[static_cast<std::size_t>(p.col)].link;
    if (id != 0) {
        const QString target = QString::fromLatin1(term.linkTarget(id));
        if (!accept(target)) {
            return std::nullopt;  // file:, ssh:, javascript: ... are never offered
        }
        int start = p.col;
        int end = p.col;
        while (start > 0 && cells[static_cast<std::size_t>(start - 1)].link == id) --start;
        while (end + 1 < static_cast<int>(cells.size()) && cells[static_cast<std::size_t>(end + 1)].link == id) ++end;
        return LinkHit{p.line, start, end, target, true};
    }
    QString text;
    std::vector<int> columnOf;
    Highlighter::rowText(cells, term.clusters(), text, columnOf);
    for (const auto& [s, e] : findUrls(text)) {
        const int from = columnOf[static_cast<std::size_t>(s)];
        const int to = columnOf[static_cast<std::size_t>(e - 1)];
        if (p.col >= from && p.col <= to) {
            const QString target = text.mid(s, e - s);
            if (!accept(target)) return std::nullopt;
            return LinkHit{p.line, from, to, target, false};
        }
    }
    return std::nullopt;
}

void TerminalView::updateLinkHover(const QPoint& pos, Qt::KeyboardModifiers modifiers) {
    std::optional<LinkHit> hit;
    if ((modifiers & Qt::ControlModifier) != 0) {
        hit = linkAt(pos);
    }
    const bool changed = hit.has_value() != m_hoverLink.has_value() ||
                         (hit && (hit->line != m_hoverLink->line || hit->startCol != m_hoverLink->startCol || hit->target != m_hoverLink->target));
    if (!changed) {
        return;
    }
    m_hoverLink = hit;
    if (hit) {
        m_highlighter.setLinkUnderline(hit->line, hit->startCol, hit->endCol);
        viewport()->setCursor(Qt::PointingHandCursor);
        viewport()->setToolTip(hit->target);
    } else {
        m_highlighter.setLinkUnderline(std::nullopt, 0, -1);
        viewport()->unsetCursor();
        viewport()->setToolTip(QString());
    }
    viewport()->update();
}

bool TerminalView::activateLinkAt(const QPoint& pos) {
    const auto hit = linkAt(pos);
    if (!hit) {
        return false;
    }
    // Always ask, showing the whole target (an OSC 8 link's visible text can say anything).
    const bool confirmed = m_confirmLink ? m_confirmLink(hit->target)
                                         : QMessageBox::question(this, tr("Open link"),
                                                                 tr("Open this address in your browser?\n\n%1").arg(hit->target),
                                                                 QMessageBox::Open | QMessageBox::Cancel, QMessageBox::Cancel) == QMessageBox::Open;
    if (confirmed) {
        if (m_openLink) {
            m_openLink(hit->target);
        } else {
            QDesktopServices::openUrl(QUrl(hit->target, QUrl::StrictMode));
        }
    }
    return true;
}

void TerminalView::keyReleaseEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Control && m_hoverLink) {
        updateLinkHover(QPoint(-1, -1), Qt::NoModifier);
    }
    QAbstractScrollArea::keyReleaseEvent(event);
}

void TerminalView::leaveEvent(QEvent* event) {
    if (m_hoverLink) {
        updateLinkHover(QPoint(-1, -1), Qt::NoModifier);
    }
    QAbstractScrollArea::leaveEvent(event);
}

// --------------------------------------------------------------------- mouse

LinePoint TerminalView::pointAt(const QPoint& pos, bool clampRows) const {
    const CellMetrics& m = m_renderer->metrics();
    const qreal x = pos.x() - m_padding;
    const qreal y = pos.y() - m_padding;
    const int col = std::clamp(static_cast<int>(std::floor(x / m.cellWidth)), 0, m_cols - 1);
    int row = static_cast<int>(std::floor(y / m.cellHeight));
    if (clampRows) {
        row = std::clamp(row, 0, m_rows - 1);
    }
    return {topLine() + row, col};
}

bool TerminalView::mouseReportingActive(Qt::KeyboardModifiers modifiers) const {
    return m_session != nullptr && m_lock == Lock::None && m_scrollOffset == 0 && (modifiers & Qt::ShiftModifier) == 0 &&
           m_session->terminal().inputModes().mouse != st::term::MouseTracking::None;
}

st::term::MouseEvent TerminalView::mouseEventAt(const QMouseEvent& e, MouseAction action) const {
    const LinePoint p = pointAt(e.position().toPoint());
    st::term::MouseEvent out;
    out.action = action;
    out.button = mouseButtonIndex(e.button());
    out.modifiers = toModifiers(e.modifiers());
    out.col = p.col;
    out.row = static_cast<int>(p.line - topLine());
    return out;
}

void TerminalView::mousePressEvent(QMouseEvent* event) {
    setFocus(Qt::MouseFocusReason);
    if (m_session == nullptr || m_lock == Lock::Hidden) {
        return;
    }
    // Ctrl+click on a link takes precedence over selection and mouse reporting; elsewhere Ctrl+click is unchanged.
    if (event->button() == Qt::LeftButton && m_lock == Lock::None && (event->modifiers() & Qt::ControlModifier) != 0 &&
        activateLinkAt(event->position().toPoint())) {
        return;
    }
    if (mouseReportingActive(event->modifiers())) {
        m_pressedButton = mouseButtonIndex(event->button());
        m_session->sendMouse(mouseEventAt(*event, MouseAction::Press));
        return;
    }
    if (event->button() != Qt::LeftButton) {
        return;
    }
    const st::term::Terminal& term = m_session->terminal();
    const bool multi = m_clickTimer.isValid() && m_clickTimer.elapsed() < QApplication::doubleClickInterval() &&
                       (event->position().toPoint() - m_lastClickPos).manhattanLength() < 6;
    m_clickCount = multi ? std::min(m_clickCount + 1, 3) : 1;
    m_clickTimer.restart();
    m_lastClickPos = event->position().toPoint();

    const LinePoint p = pointAt(event->position().toPoint());
    st::term::Selection& selection = m_session->selection();
    if ((event->modifiers() & Qt::ShiftModifier) != 0 && selection.active()) {
        selection.extend(p, term);
    } else {
        SelectionMode mode = SelectionMode::Character;
        if (m_clickCount == 2) {
            mode = SelectionMode::Word;
        } else if (m_clickCount == 3) {
            mode = SelectionMode::Line;
        } else if ((event->modifiers() & Qt::AltModifier) != 0) {
            mode = SelectionMode::Rectangular;
        }
        selection.begin(p, mode, term);
    }
    m_selecting = true;
    m_session->notifySelectionChanged();
}

void TerminalView::mouseDoubleClickEvent(QMouseEvent* event) {
    if (m_session == nullptr || m_lock == Lock::Hidden || event->button() != Qt::LeftButton || mouseReportingActive(event->modifiers())) {
        mousePressEvent(event);
        return;
    }
    m_clickCount = 2;
    m_clickTimer.restart();
    m_lastClickPos = event->position().toPoint();
    m_session->selection().begin(pointAt(event->position().toPoint()), SelectionMode::Word, m_session->terminal());
    m_selecting = true;
    m_session->notifySelectionChanged();
}

void TerminalView::mouseMoveEvent(QMouseEvent* event) {
    if (m_session == nullptr || m_lock == Lock::Hidden) {
        return;
    }
    if (m_lock == Lock::None) updateLinkHover(event->position().toPoint(), event->modifiers());
    if (m_selecting && (event->buttons() & Qt::LeftButton) != 0) {
        const QPoint pos = event->position().toPoint();
        if (pos.y() < 0) {
            scrollLines(1);
        } else if (pos.y() >= viewport()->height()) {
            scrollLines(-1);
        }
        m_session->selection().extend(pointAt(pos), m_session->terminal());
        m_session->notifySelectionChanged();
        return;
    }
    if (mouseReportingActive(event->modifiers())) {
        st::term::MouseEvent e = mouseEventAt(*event, MouseAction::Motion);
        e.button = m_pressedButton;
        m_session->sendMouse(e);
    }
}

void TerminalView::mouseReleaseEvent(QMouseEvent* event) {
    if (m_session == nullptr) {
        return;
    }
    if (m_selecting && event->button() == Qt::LeftButton) {
        m_selecting = false;
        const auto& sel = m_session->selection();
        if (m_clickCount == 1 && sel.mode() == SelectionMode::Character && sel.start() == sel.end()) {
            m_session->clearSelection();  // a plain click clears the selection
        } else if (m_copyOnSelect) {
            copySelection();
        }
        return;
    }
    if (mouseReportingActive(event->modifiers())) {
        m_session->sendMouse(mouseEventAt(*event, MouseAction::Release));
        m_pressedButton = -1;
    }
}

void TerminalView::wheelEvent(QWheelEvent* event) {
    if (m_session == nullptr || m_lock == Lock::Hidden) {
        return;
    }
    const int delta = event->angleDelta().y();
    if ((event->modifiers() & Qt::ControlModifier) != 0 && delta != 0) {
        if (m_lock != Lock::None) return;  // another font size is another terminal size, which the server is told
        TerminalFontConfig font = m_renderer->fontConfig();
        font.pointSize = std::clamp(font.pointSize + (delta > 0 ? 1.0 : -1.0), 6.0, 48.0);
        setFontConfig(font);
        event->accept();
        return;
    }
    if (mouseReportingActive(event->modifiers())) {
        const LinePoint p = pointAt(event->position().toPoint());
        st::term::MouseEvent e;
        e.action = delta > 0 ? MouseAction::WheelUp : MouseAction::WheelDown;
        e.modifiers = toModifiers(event->modifiers());
        e.col = p.col;
        e.row = static_cast<int>(p.line - topLine());
        const int notches = std::max(1, std::abs(delta) / 120);
        for (int i = 0; i < notches; ++i) {
            m_session->sendMouse(e);
        }
        event->accept();
        return;
    }
    // Three lines per wheel notch; accumulate for smooth-scrolling devices.
    static thread_local int accumulated = 0;
    accumulated += delta;
    const int lines = accumulated / 40;
    accumulated -= lines * 40;
    if (lines != 0) {
        scrollLines(lines);
    }
    event->accept();
}

// ----------------------------------------------------------------- clipboard

void TerminalView::copySelection() {
    if (m_session == nullptr || m_lock == Lock::Hidden) {
        return;
    }
    const QString text = m_session->selectedText();
    if (!text.isEmpty()) {
        QGuiApplication::clipboard()->setText(text);
    }
}

void TerminalView::paste() {
    if (m_session == nullptr || m_lock != Lock::None) {
        return;
    }
    const QString text = QGuiApplication::clipboard()->text();
    if (!text.isEmpty()) {
        const qsizetype lineCount = text.count(QLatin1Char('\n')) + 1;
        if (lineCount > 1 && Preferences::instance().confirmMultilinePaste()) {
            QMessageBox dialog(QMessageBox::Warning, tr("Paste multiple lines?"),
                               tr("Paste %1 lines into the terminal?").arg(lineCount), QMessageBox::Yes | QMessageBox::No, this);
            auto* remember = new QCheckBox(tr("Don't ask again"), &dialog);
            dialog.setCheckBox(remember);
            if (dialog.exec() != QMessageBox::Yes) return;
            if (remember->isChecked()) Preferences::instance().setConfirmMultilinePaste(false);  // MainWindow stores it
        }
        scrollToBottom();
        if (m_pasteInput) m_pasteInput(text);
        else m_session->paste(text);
    }
}

void TerminalView::sendKeyboardInput(const QByteArray& bytes) {
    if (m_lock != Lock::None) return;
    if (m_keyboardInput) m_keyboardInput(bytes);
    else if (m_session != nullptr) m_session->sendBytes(bytes);
}

void TerminalView::selectAll() {
    if (m_session == nullptr || m_lock == Lock::Hidden) {
        return;
    }
    m_session->selection().selectAll(m_session->terminal());
    m_session->notifySelectionChanged();
}

void TerminalView::contextMenuEvent(QContextMenuEvent* event) {
    if (m_session == nullptr || m_lock != Lock::None) {
        return;
    }
    QMenu menu(this);
    QAction* copy = menu.addAction(tr("&Copy"), this, &TerminalView::copySelection);
    copy->setEnabled(m_session->selection().active());
    menu.addAction(tr("&Paste"), this, &TerminalView::paste);
    menu.addAction(tr("Select &All"), this, &TerminalView::selectAll);
    menu.addSeparator();
    const auto recording = m_session->recordingState();
    auto* startLog = menu.addAction(tr("Start Raw Logging..."), this, &TerminalView::startLoggingRequested);
    startLog->setEnabled(recording == st::terminal::TerminalRecorder::State::Stopped);
    auto* pauseLog = menu.addAction(recording == st::terminal::TerminalRecorder::State::Paused ? tr("Resume Logging") : tr("Pause Logging"),
                                    this, &TerminalView::toggleLoggingPauseRequested);
    pauseLog->setEnabled(recording == st::terminal::TerminalRecorder::State::Recording ||
                         recording == st::terminal::TerminalRecorder::State::Paused);
    auto* stopLog = menu.addAction(tr("Stop Logging"), this, &TerminalView::stopLoggingRequested);
    stopLog->setEnabled(recording == st::terminal::TerminalRecorder::State::Recording ||
                        recording == st::terminal::TerminalRecorder::State::Paused);
    menu.addSeparator();
    menu.addSeparator();
    menu.addAction(tr("Clear &Scrollback"), this, [this] {
        m_session->terminal().clearScrollback();
        m_session->clearSelection();
        setScrollOffset(0);
        syncScrollBar();
    });
    emit contextMenuOpening(&menu);
    menu.exec(event->globalPos());
}

}  // namespace st::ui
