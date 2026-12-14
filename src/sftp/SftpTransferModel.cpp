#include "sftp/SftpTransferModel.h"

#include <algorithm>

#include "sftp/SftpDirectoryModel.h"

namespace st::sftp {

namespace {
QString decode(const std::string& s) { return QString::fromUtf8(s.data(), static_cast<qsizetype>(s.size())); }
}  // namespace

QString SftpTransferModel::formatRate(double bps) {
    if (bps <= 0) {
        return {};
    }
    return SftpDirectoryModel::formatSize(static_cast<std::uint64_t>(bps)) + QStringLiteral("/s");
}

QString SftpTransferModel::describe(const TransferProgress& p) {
    QString text;
    switch (p.state) {
        case TransferState::Completed:
            text = tr("Completed");
            if (p.filesSkipped > 0) {
                text += tr(" (%1 skipped)").arg(p.filesSkipped);
            }
            break;
        case TransferState::Failed: text = decode(p.error.message.empty() ? std::string("Failed") : p.error.message); break;
        case TransferState::Cancelled: text = tr("Cancelled"); break;
        default: text = tr(toString(p.state)); break;
    }
    if (p.resumedFrom > 0) {
        text += tr(" (resumed at %1 KiB)").arg(p.resumedFrom / 1024);
    } else if (p.restarted) {
        text += tr(" (restarted: the source changed since the interruption)");
    }
    if (p.permissionsLost > 0 && isFinal(p.state)) {
        // Phase 14: the file was replaced, but not with its old permissions.
        text += p.direction == TransferDirection::Upload
                    ? tr(" — the server refused to restore the old permissions of %n replaced file(s): only your account can open them now", nullptr,
                         static_cast<int>(p.permissionsLost))
                    : tr(" — the old permissions of %n replaced file(s) could not be restored: check who can open them", nullptr,
                         static_cast<int>(p.permissionsLost));
    }
    if (p.state == TransferState::Failed && p.resume) {
        text += tr(" — will resume after reconnecting");
    }
    if (!p.keptPartial.empty()) {
        text += tr(" — a partial file was left behind: %1").arg(decode(p.keptPartial));
    }
    return text;
}

void SftpTransferModel::update(const TransferProgress& p) {
    const int row = rowFor(p.id);
    if (row < 0) {
        beginInsertRows({}, static_cast<int>(m_rows.size()), static_cast<int>(m_rows.size()));
        m_rows.push_back(p);
        endInsertRows();
        return;
    }
    TransferProgress& cur = m_rows[static_cast<std::size_t>(row)];
    // A failed submission has no name; keep the one we already know.
    const std::string name = p.name.empty() ? cur.name : p.name;
    const TransferDirection dir = cur.direction;
    cur = p;
    cur.name = name;
    cur.direction = p.name.empty() ? dir : p.direction;
    emit dataChanged(index(row, 0), index(row, ColumnCount - 1));
}

void SftpTransferModel::clearFinished() {
    for (int i = static_cast<int>(m_rows.size()) - 1; i >= 0; --i) {
        if (isFinal(m_rows[static_cast<std::size_t>(i)].state)) {
            beginRemoveRows({}, i, i);
            m_rows.erase(m_rows.begin() + i);
            endRemoveRows();
        }
    }
}

void SftpTransferModel::clear() {
    beginResetModel();
    m_rows.clear();
    endResetModel();
}

TransferId SftpTransferModel::idAt(int row) const {
    return row >= 0 && row < static_cast<int>(m_rows.size()) ? m_rows[static_cast<std::size_t>(row)].id : 0;
}

int SftpTransferModel::rowFor(TransferId id) const {
    for (std::size_t i = 0; i < m_rows.size(); ++i) {
        if (m_rows[i].id == id) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

const TransferProgress* SftpTransferModel::find(TransferId id) const {
    const int r = rowFor(id);
    return r >= 0 ? &m_rows[static_cast<std::size_t>(r)] : nullptr;
}

int SftpTransferModel::activeCount() const {
    return static_cast<int>(std::count_if(m_rows.begin(), m_rows.end(), [](const TransferProgress& p) { return !isFinal(p.state); }));
}

bool SftpTransferModel::hasFinished() const {
    return std::any_of(m_rows.begin(), m_rows.end(), [](const TransferProgress& p) { return isFinal(p.state); });
}

QVariant SftpTransferModel::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() >= static_cast<int>(m_rows.size())) {
        return {};
    }
    const TransferProgress& p = m_rows[static_cast<std::size_t>(index.row())];
    const int percent = p.bytesTotal > 0 ? static_cast<int>(std::min<std::uint64_t>(100, p.bytesDone * 100 / p.bytesTotal)) : -1;
    switch (role) {
        case Qt::DisplayRole:
            switch (index.column()) {
                case Name: return decode(p.currentFile.empty() ? p.name : p.name + " / " + p.currentFile);
                case Direction: return p.direction == TransferDirection::Upload ? tr("Upload") : tr("Download");
                case Progress:
                    return percent >= 0 ? QVariant(QStringLiteral("%1%").arg(percent)) : QVariant(SftpDirectoryModel::formatSize(p.bytesDone));
                case Size:
                    return p.bytesTotal > 0 ? QVariant(tr("%1 / %2").arg(SftpDirectoryModel::formatSize(p.bytesDone), SftpDirectoryModel::formatSize(p.bytesTotal)))
                                            : QVariant(tr("%1 transferred").arg(SftpDirectoryModel::formatSize(p.bytesDone)));
                case Speed: return p.state == TransferState::Running ? QVariant(formatRate(p.bytesPerSecond)) : QVariant();
                case Status: return describe(p);
                default: return {};
            }
        case Qt::ToolTipRole: return describe(p);
        case PercentRole: return percent;
        case StateRole: return static_cast<int>(p.state);
        case TransferIdRole: return static_cast<qulonglong>(p.id);
        case IsFinalRole: return isFinal(p.state);
        default: return {};
    }
}

QVariant SftpTransferModel::headerData(int section, Qt::Orientation orientation, int role) const {
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole) {
        return {};
    }
    switch (section) {
        case Name: return tr("File");
        case Direction: return tr("Direction");
        case Progress: return tr("Progress");
        case Size: return tr("Transferred");
        case Speed: return tr("Rate");
        case Status: return tr("Status");
        default: return {};
    }
}

}  // namespace st::sftp
