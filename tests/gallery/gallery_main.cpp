// Phase 12 part 2: st_gallery (test-only). Drives the real application on the current platform (run it with
// QT_QPA_PLATFORM=windows) and saves a PNG of the main window and every dialog, dock and bar of the catalogue.
//
//   st_gallery --out <dir> [--theme light|dark] [--only name,name] [--list]
//   st_gallery --sheet <dir> --tags light-100,light-150,...   contact sheets: one PNG per entry with every variant
//
// The scale comes from the environment (tools/gallery.ps1 sets QT_SCALE_FACTOR so that 100/150/200 % are reached on
// any monitor); the theme is Qt's colour-scheme request (QStyleHints::setColorScheme), so the user's Windows setting is
// never changed. Each run writes index.txt (entry, file, size in device-independent and device pixels, problems).
#include <QApplication>
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QImage>
#include <QPainter>
#include <QRegularExpression>
#include <QTabWidget>
#include <QDialog>
#include <QScreen>
#include <QStyle>
#include <QStyleHints>
#include <QTextStream>
#include <QtTest>
#include <cstdio>

#include "Catalog.h"

namespace {

int sheets(const QString& dir, const QStringList& tags) {
    QDir base(dir);
    QStringList names;
    for (const QString& tag : tags) {
        for (const QString& f : QDir(base.filePath(tag)).entryList({QStringLiteral("*.png")}, QDir::Files)) {
            if (!names.contains(f)) names << f;
        }
    }
    QDir().mkpath(base.filePath(QStringLiteral("sheets")));
    for (const QString& name : names) {
        QList<QImage> images;
        int width = 0, height = 0;
        for (const QString& tag : tags) {
            QImage img(base.filePath(tag + QLatin1Char('/') + name));
            images << img;
            width += (img.isNull() ? 200 : img.width()) + 16;
            height = std::max(height, img.isNull() ? 60 : img.height());
        }
        QImage sheet(width + 16, height + 56, QImage::Format_RGB32);
        sheet.fill(QColor(0x80, 0x80, 0x80));
        QPainter p(&sheet);
        QFont f = p.font();
        f.setPixelSize(18);
        p.setFont(f);
        int x = 16;
        for (int i = 0; i < images.size(); ++i) {
            p.setPen(Qt::white);
            p.drawText(x, 30, tags[i] + QStringLiteral("  ") + (images[i].isNull() ? QStringLiteral("(missing)")
                                                                                     : QStringLiteral("%1x%2").arg(images[i].width()).arg(images[i].height())));
            if (!images[i].isNull()) p.drawImage(x, 44, images[i]);
            x += (images[i].isNull() ? 200 : images[i].width()) + 16;
        }
        p.end();
        sheet.save(base.filePath(QStringLiteral("sheets/") + name));
    }
    std::printf("%d sheets in %s\n", static_cast<int>(names.size()), qPrintable(base.filePath(QStringLiteral("sheets"))));
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    // Everything the application stores goes to a temporary home (removed at the end).
    QTemporaryDir home;
    qputenv("SECURETERMINAL_HOME", home.path().toLocal8Bit());
    QApplication app(argc, argv);
    QStringList args = app.arguments();
    const auto value = [&args](const QString& name) {
        const int i = args.indexOf(name);
        return i >= 0 && i + 1 < args.size() ? args[i + 1] : QString();
    };
    if (args.contains(QStringLiteral("--sheet"))) return sheets(value(QStringLiteral("--sheet")), value(QStringLiteral("--tags")).split(','));

    const QString theme = value(QStringLiteral("--theme"));
    if (theme == QStringLiteral("dark")) QGuiApplication::styleHints()->setColorScheme(Qt::ColorScheme::Dark);
    if (theme == QStringLiteral("light")) QGuiApplication::styleHints()->setColorScheme(Qt::ColorScheme::Light);
    const QStringList only = value(QStringLiteral("--only")).split(',', Qt::SkipEmptyParts);
    const QString out = value(QStringLiteral("--out"));
    const auto all = gallery::entries();
    if (args.contains(QStringLiteral("--list"))) {
        for (const auto& e : all) std::printf("%-28s %s%s\n", qPrintable(e.name), e.dialog ? "[dialog] " : "", qPrintable(e.what));
        return 0;
    }
    if (out.isEmpty()) {
        std::fprintf(stderr, "--out <dir> is required\n");
        return 2;
    }
    QDir().mkpath(out);
    QFile indexFile(QDir(out).filePath(QStringLiteral("index.txt")));
    if (!indexFile.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) return 2;
    QTextStream index(&indexFile);
    const qreal dpr = QGuiApplication::primaryScreen()->devicePixelRatio();
    index << "platform " << QGuiApplication::platformName() << ", style " << QApplication::style()->name() << ", device pixel ratio " << dpr
          << ", colour scheme " << (QGuiApplication::styleHints()->colorScheme() == Qt::ColorScheme::Dark ? "dark" : "light") << ", screen "
          << QGuiApplication::primaryScreen()->size().width() << "x" << QGuiApplication::primaryScreen()->size().height() << " (logical)\n";

    int failures = 0;
    std::unique_ptr<gallery::Env> env;
    // First-run entries get their own environment; they run first, before the shared one exists.
    std::vector<const gallery::Entry*> ordered;
    for (const auto& e : all) {
        if (e.firstRun) ordered.push_back(&e);
    }
    for (const auto& e : all) {
        if (!e.firstRun) ordered.push_back(&e);
    }
    for (const gallery::Entry* ep : ordered) {
        const gallery::Entry& e = *ep;
        if (!only.isEmpty() && !only.contains(e.name)) continue;
        if (e.firstRun) {
            gallery::Env fresh(true);
            QString problem = gallery::run(fresh, e, [&](QWidget* w) {
                const QPixmap pix = w->grab();
                pix.save(QDir(out).filePath(e.name + QStringLiteral(".png")));
                index << e.name << "\t" << w->width() << "x" << w->height() << "\t" << pix.width() << "x" << pix.height() << "\n";
            });
            if (!problem.isEmpty()) {
                ++failures;
                index << e.name << "\tPROBLEM\t" << problem << "\n";
            }
            continue;
        }
        if (!env) env = std::make_unique<gallery::Env>();
        bool saved = false;
        const QString problem = gallery::run(*env, e, [&](QWidget* w) {
            const QPixmap pix = w->grab();
            saved = pix.save(QDir(out).filePath(e.name + QStringLiteral(".png")));
            // Every other page of the dialog's first tab widget (the session editor's protocol settings are on
            // "Connection").
            if (auto* tabs = w->findChild<QTabWidget*>(); tabs != nullptr && qobject_cast<QDialog*>(w) != nullptr) {
                const int original = tabs->currentIndex();
                for (int i = 0; i < tabs->count(); ++i) {
                    if (i == original) continue;
                    tabs->setCurrentIndex(i);
                    gallery::settle(120);
                    QString page = tabs->tabText(i).remove(QLatin1Char('&')).toLower();
                    page.replace(QRegularExpression(QStringLiteral("[^a-z0-9]+")), QStringLiteral("-"));
                    w->grab().save(QDir(out).filePath(e.name + QStringLiteral("--") + page + QStringLiteral(".png")));
                }
                tabs->setCurrentIndex(original);
            }
            index << e.name << "\t" << w->width() << "x" << w->height() << "\t" << pix.width() << "x" << pix.height() << "\t"
                  << w->metaObject()->className() << "\n";
        });
        if (!problem.isEmpty() || !saved) {
            ++failures;
            index << e.name << "\tPROBLEM\t" << (problem.isEmpty() ? QStringLiteral("not saved") : problem) << "\n";
        }
        index.flush();
    }
    env.reset();
    index << "done, " << failures << " problems\n";
    std::printf("%d problems; see %s\n", failures, qPrintable(indexFile.fileName()));
    return failures == 0 ? 0 : 1;
}
