#include "ui/ScratchpadRecovery.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <future>
#include <memory>
#include <thread>

#include "common/Logger.h"
#include "platform/windows/PrivateFile.h"

namespace st::ui {

namespace {
constexpr const char* kFormat = "securet-scratchpad-recovery";
constexpr qint64 kMaxFileBytes = 256 * 1024 * 1024;
constexpr int kMaxTexts = 1000;
const QString kPrefix = QStringLiteral("scratchpad-recovery-");
}  // namespace

QString writeScratchpadRecovery(const QString& dataDir, const QList<RecoveredScratchpad>& texts, int waitMs) {
    if (texts.isEmpty()) return {};
    const QString path = QDir::toNativeSeparators(
        QDir(dataDir).filePath(kPrefix + QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss-zzz")) + QStringLiteral(".json")));
    auto done = std::make_shared<std::promise<bool>>();
    std::future<bool> result = done->get_future();
    std::thread([done, path, texts] {
        QJsonArray list;
        for (const RecoveredScratchpad& t : texts) {
            list.append(QJsonObject{{QStringLiteral("path"), t.path}, {QStringLiteral("text"), t.text.text}, {QStringLiteral("bom"), t.text.bom}, {QStringLiteral("crlf"), t.text.crlf}});
        }
        const QByteArray json = QJsonDocument(QJsonObject{{QStringLiteral("format"), QString::fromLatin1(kFormat)}, {QStringLiteral("version"), 1}, {QStringLiteral("texts"), list}}).toJson(QJsonDocument::Compact);
        const auto error = st::platform::win::writeNewFile(path.toStdWString(), std::string_view(json.constData(), static_cast<std::size_t>(json.size())),
                                                           st::platform::win::NewFileAccess::UserOnly);
        if (error) ST_ERROR("ui", "unsaved scratchpads could not be kept: {}", error->describe());
        done->set_value(!error);
    }).detach();  // when the disk does not answer, the program ends without it
    const bool written = result.wait_for(std::chrono::milliseconds(waitMs)) == std::future_status::ready && result.get();
    return written ? QDir::fromNativeSeparators(path) : QString();
}

ScratchpadRecovery readScratchpadRecovery(const QString& dataDir) {
    ScratchpadRecovery out;
    const QDir dir(dataDir);
    for (const QString& name : dir.entryList({kPrefix + QStringLiteral("*.json")}, QDir::Files, QDir::Name)) {
        QFile f(dir.filePath(name));
        if (f.size() > kMaxFileBytes || !f.open(QIODevice::ReadOnly)) continue;
        const QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();
        if (root.value(QStringLiteral("format")).toString() != QLatin1String(kFormat) || root.value(QStringLiteral("version")).toInt() != 1) {
            ST_WARN("ui", "{} is not a file of unsaved scratchpads; it is left alone", name.toStdString());
            continue;
        }
        for (const QJsonValue& v : root.value(QStringLiteral("texts")).toArray()) {
            const QJsonObject t = v.toObject();
            if (out.texts.size() >= kMaxTexts || !t.value(QStringLiteral("text")).isString()) continue;
            out.texts.append({t.value(QStringLiteral("path")).toString(),
                              {t.value(QStringLiteral("text")).toString(), t.value(QStringLiteral("bom")).toBool(), t.value(QStringLiteral("crlf")).toBool()}});
        }
        out.files << f.fileName();
    }
    return out;
}

void removeScratchpadRecovery(const ScratchpadRecovery& recovery) {
    for (const QString& file : recovery.files) {
        if (!QFile::remove(file)) ST_WARN("ui", "a file of unsaved scratchpads could not be removed; it is offered again at the next start");
    }
}

}  // namespace st::ui
