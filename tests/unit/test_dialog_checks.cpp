// Phase 12 part 2.3: automated checks for every dialog of the catalogue (tests/gallery/Catalog.*), opened the way the
// application opens it:
//   * fits a 1366x768 screen (taskbar 48 px at 100 %) at the scale this run uses, title bar and borders included;
//   * no letter is the mnemonic (&x) of two visible controls at once (checked on every page of every tab widget);
//   * Tab reaches every visible, enabled control that takes focus, in reading order (no jump back up and to the left
//     except the wrap from the last control to the first), and each of them has an accessible name;
//   * Esc closes the dialog.
// CTest runs it twice: test_dialog_checks_100 and test_dialog_checks_150 (QT_SCALE_FACTOR). Entries that need the
// asyncssh test server are skipped (reported as skipped) when Python with asyncssh is not available.
#include <QAbstractButton>
#include <QAccessible>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QGroupBox>
#include <QLabel>
#include <QPlainTextEdit>
#include <QRadioButton>
#include <QScreen>
#include <QTabBar>
#include <QTabWidget>
#include <QTextEdit>
#include <QTimer>
#include <QtTest>
#include <cstdio>
#include <algorithm>
#include <map>

#include "Catalog.h"

namespace {

// ST_DIALOG_CHECKS_TRACE=1 prints each step (to find a control that hangs the checks).
void trace(const QString& text) {
    static const bool on = qEnvironmentVariableIsSet("ST_DIALOG_CHECKS_TRACE");
    if (on) {
        std::fprintf(stderr, "trace: %s\n", qPrintable(text));
        std::fflush(stderr);
    }
}

QChar mnemonic(const QString& text) {
    for (qsizetype i = 0; i + 1 < text.size(); ++i) {
        if (text[i] != QLatin1Char('&')) continue;
        if (text[i + 1] == QLatin1Char('&')) {
            ++i;
            continue;
        }
        return text[i + 1].toLower();
    }
    return {};
}

bool visibleIn(QWidget* w, QWidget* top) { return w->isVisibleTo(top) && w->window() == top; }

QString describe(QWidget* w) {
    QString text;
    if (auto* b = qobject_cast<QAbstractButton*>(w)) text = b->text();
    else if (auto* l = qobject_cast<QLabel*>(w)) text = l->text();
    else if (auto* g = qobject_cast<QGroupBox*>(w)) text = g->title();
    const QString name = w->objectName().isEmpty() ? QString() : QStringLiteral("#") + w->objectName();
    return QStringLiteral("%1%2 \"%3\"").arg(QString::fromLatin1(w->metaObject()->className()), name, text.left(40));
}

QString accessibleName(QWidget* w) {
    QAccessibleInterface* iface = QAccessible::queryAccessibleInterface(w);
    return iface != nullptr ? iface->text(QAccessible::Name).trimmed() : QString();
}

bool takesTabFocus(QWidget* w, QWidget* top) {
    return visibleIn(w, top) && w->isEnabled() && (w->focusPolicy() & Qt::TabFocus) == Qt::TabFocus && w->focusProxy() == nullptr;
}

// Mnemonics of the controls visible right now.
void checkMnemonics(QWidget* top, const QString& page, QStringList& problems) {
    std::map<QChar, QStringList> seen;
    for (QWidget* w : top->findChildren<QWidget*>()) {
        if (!visibleIn(w, top)) continue;
        QString text;
        if (auto* b = qobject_cast<QAbstractButton*>(w)) text = b->text();
        else if (auto* l = qobject_cast<QLabel*>(w); l != nullptr && l->buddy() != nullptr) text = l->text();
        else if (auto* g = qobject_cast<QGroupBox*>(w); g != nullptr && g->isCheckable()) text = g->title();
        const QChar m = mnemonic(text);
        if (!m.isNull()) seen[m] << describe(w);
    }
    for (QTabBar* bar : top->findChildren<QTabBar*>()) {
        if (!visibleIn(bar, top)) continue;
        for (int i = 0; i < bar->count(); ++i) {
            const QChar m = mnemonic(bar->tabText(i));
            if (!m.isNull()) seen[m] << QStringLiteral("tab \"%1\"").arg(bar->tabText(i));
        }
    }
    for (const auto& [letter, users] : seen) {
        if (users.size() > 1) problems << QStringLiteral("%1mnemonic &%2 used %3 times: %4").arg(page, letter).arg(users.size()).arg(users.join(QStringLiteral(", ")));
    }
}

// Presses Tab from the first control and records where focus goes.
void checkTabOrder(QWidget* top, const QString& page, QStringList& problems) {
    QList<QWidget*> expected;
    for (QWidget* w : top->findChildren<QWidget*>()) {
        if (takesTabFocus(w, top)) expected << w;
    }
    if (expected.isEmpty()) return;
    QWidget* start = expected.first();
    // The chain's first control: the earliest in Qt's focus chain among the expected ones.
    for (QWidget* w = top->nextInFocusChain(); w != top; w = w->nextInFocusChain()) {
        if (expected.contains(w)) {
            start = w;
            break;
        }
    }
    start->setFocus(Qt::TabFocusReason);
    QCoreApplication::processEvents();
    QList<QWidget*> order;
    QWidget* current = QApplication::focusWidget();
    for (int i = 0; i < expected.size() + 3 && current != nullptr; ++i) {
        if (order.contains(current)) break;
        order << current;
        trace(page + QStringLiteral("Tab from ") + describe(current));
        QTest::keyClick(current, Qt::Key_Tab);
        QCoreApplication::processEvents();
        QWidget* next = QApplication::focusWidget();
        if (next == current) {
            problems << page + QStringLiteral("Tab does not leave %1 (it keeps the Tab key)").arg(describe(current));
            break;
        }
        current = next;
    }
    for (QWidget* w : expected) {
        if (order.contains(w)) continue;
        // A view whose current cell holds a widget passes focus to that widget: reached when focus landed inside it.
        if (std::any_of(order.begin(), order.end(), [w](QWidget* o) { return w->isAncestorOf(o); })) continue;
        // In a group of exclusive radio buttons Tab reaches one of them and the arrow keys the others (Windows rule).
        if (auto* radio = qobject_cast<QRadioButton*>(w); radio != nullptr && radio->autoExclusive()) {
            bool siblingReached = false;
            for (QWidget* o : order) {
                if (qobject_cast<QRadioButton*>(o) != nullptr && o->parentWidget() == w->parentWidget()) siblingReached = true;
            }
            if (siblingReached) continue;
        }
        problems << page + QStringLiteral("%1 is not reached with Tab").arg(describe(w));
    }
    for (int i = 1; i < order.size(); ++i) {
        const QRect a(order[i - 1]->mapTo(top, QPoint(0, 0)), order[i - 1]->size());
        const QRect b(order[i]->mapTo(top, QPoint(0, 0)), order[i]->size());
        // Backwards: the next control starts clearly above the previous one and not to its right.
        if (b.top() < a.top() - 8 && b.left() <= a.left() + 4 && b.right() < a.right() + a.width()) {
            problems << page + QStringLiteral("Tab goes back from %1 to %2").arg(describe(order[i - 1]), describe(order[i]));
        }
    }
    for (QWidget* w : order) {
        if (accessibleName(w).isEmpty()) problems << page + QStringLiteral("%1 has no accessible name").arg(describe(w));
    }
}

// Runs `check` on every page of every visible tab widget (and once when there is none).
void forEachPage(QWidget* top, const std::function<void(const QString&)>& check) {
    QList<QTabWidget*> tabs;
    for (QTabWidget* t : top->findChildren<QTabWidget*>()) {
        if (visibleIn(t, top)) tabs << t;
    }
    if (tabs.isEmpty()) {
        check(QString());
        return;
    }
    QTabWidget* t = tabs.first();  // nested tab widgets are visited through their own page
    const int original = t->currentIndex();
    for (int i = 0; i < t->count(); ++i) {
        if (!t->isTabEnabled(i)) continue;
        trace(QStringLiteral("page %1").arg(t->tabText(i)));
        t->setCurrentIndex(i);
        QTest::qWait(30);
        check(QStringLiteral("[page \"%1\"] ").arg(t->tabText(i)));
    }
    t->setCurrentIndex(original);
}

}  // namespace

class DialogChecksTest : public QObject {
    Q_OBJECT
    std::unique_ptr<gallery::Env> m_env;
    std::vector<gallery::Entry> m_entries;
    QStringList m_all;

private slots:
    void initTestCase() {
        m_entries = gallery::entries();
        m_env = std::make_unique<gallery::Env>();
        const QScreen* s = QGuiApplication::primaryScreen();
        qInfo("platform %s, device pixel ratio %.2f, screen %dx%d", qPrintable(QGuiApplication::platformName()), s->devicePixelRatio(),
              s->size().width(), s->size().height());
    }
    void cleanupTestCase() {
        m_env.reset();
        if (!m_all.isEmpty()) qInfo("%s", qPrintable(QStringLiteral("all problems:\n") + m_all.join(QLatin1Char('\n'))));
    }

    void dialog_data() {
        QTest::addColumn<int>("index");
        const auto entries = gallery::entries();
        for (int i = 0; i < static_cast<int>(entries.size()); ++i) {
            if (entries[static_cast<size_t>(i)].dialog) QTest::newRow(qPrintable(entries[static_cast<size_t>(i)].name)) << i;
        }
    }
    void dialog() {
        QFETCH(int, index);
        const gallery::Entry& e = m_entries[static_cast<size_t>(index)];
        if (e.needsServer && m_env->sshPort() == 0) QSKIP("needs the asyncssh test server (Python with asyncssh)");
        QStringList problems;
        bool escClosed = false;
        // The modelled screen: 1366x768 pixels with a 48-pixel taskbar (at 100 %), at the scale ST_DIALOG_SCALE (1 or
        // 1.5). Sizes are measured in device-independent pixels at the platform's own scale; Qt keeps those
        // independent of the scale (the offscreen platform does not under QT_SCALE_FACTOR, which is why the scale is
        // modelled instead of applied).
        const double scale = qEnvironmentVariableIsSet("ST_DIALOG_SCALE") ? qEnvironmentVariable("ST_DIALOG_SCALE").toDouble() : 1.0;
        // Sizes are only meaningful with the real Windows fonts: the offscreen platform measures text about twice as wide
        // (Quick Connect: 982 against 480 device-independent pixels). Run with -DST_UI_TEST_QPA=windows for them.
        const bool measureSizes = QGuiApplication::platformName() == QLatin1String("windows");
        if (!measureSizes) qInfo("sizes not measured on the %s platform (its fonts are not the Windows fonts)", qPrintable(QGuiApplication::platformName()));
        const QString runProblem = gallery::run(*m_env, e, [&](QWidget* top) {
            if (measureSizes) {
            // Title bar and borders: 39 and 16 device-independent pixels.
            const QSize available(qFloor(1366 / scale) - 16, qFloor((768 - 48 * scale) / scale) - 39);
            const QSize minimum = top->minimumSizeHint();
            if (minimum.width() > available.width() || minimum.height() > available.height()) {
                problems << QStringLiteral("minimum size %1x%2 does not fit a 1366x768 screen at %3 % (%4x%5)")
                                .arg(minimum.width()).arg(minimum.height()).arg(qRound(scale * 100)).arg(available.width()).arg(available.height());
            }
            // As opened, it fits the screen it is on (dialogs larger than their screen are shrunk when shown).
            const QRect screen = top->screen()->availableGeometry();
            const QSize size = top->size();
            if (size.width() > screen.width() - 16 || size.height() > screen.height() - 39) {
                problems << QStringLiteral("opened at %1x%2 on a %3x%4 screen area").arg(size.width()).arg(size.height()).arg(screen.width()).arg(screen.height());
            }
            if (size.width() > available.width() || size.height() > available.height()) {
                qInfo("%s: opened at %dx%d, larger than a 1366x768 screen at %d %% (%dx%d); there it opens smaller and scrolls", qPrintable(e.name),
                      size.width(), size.height(), qRound(scale * 100), available.width(), available.height());
            }
            }
            forEachPage(top, [&](const QString& page) {
                checkMnemonics(top, page, problems);
                checkTabOrder(top, page, problems);
            });
            QWidget* focus = QApplication::focusWidget() != nullptr && QApplication::focusWidget()->window() == top ? QApplication::focusWidget() : top;
            // A question that Esc raises (for example "Discard changes?" after the checks typed into a field) is
            // reported and answered with Esc/reject so the run goes on.
            const QPointer<QWidget> guard(top);
            QTimer nested;
            nested.setInterval(50);
            QObject::connect(&nested, &QTimer::timeout, [&] {
                QWidget* m = QApplication::activeModalWidget();
                if (m == nullptr || m == top) return;
                QString text;
                for (QLabel* l : m->findChildren<QLabel*>()) text += l->text() + QLatin1Char(' ');
                problems << QStringLiteral("Esc opened \"%1\": %2").arg(m->windowTitle(), text.simplified().left(120));
                if (auto* d = qobject_cast<QDialog*>(m)) d->reject();
                else m->close();
            });
            nested.start();
            QTest::keyClick(focus, Qt::Key_Escape);
            QTest::qWait(150);
            nested.stop();
            escClosed = guard.isNull() || !top->isVisible();  // some delete themselves when closed
            if (!escClosed) {
                if (auto* d = qobject_cast<QDialog*>(top)) d->QDialog::reject();
            }
        });
        if (!runProblem.isEmpty()) problems << runProblem;
        if (runProblem.isEmpty() && !escClosed) problems << QStringLiteral("Esc does not close it");
        for (const QString& p : problems) m_all << e.name + QStringLiteral(": ") + p;
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join(QLatin1Char('\n'))));
    }
};

QTEST_MAIN(DialogChecksTest)
#include "test_dialog_checks.moc"
