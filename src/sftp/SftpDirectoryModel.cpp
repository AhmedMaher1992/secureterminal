#include "sftp/SftpDirectoryModel.h"

#include <QDateTime>
#include <QLocale>
#include <algorithm>
#include <numeric>

namespace st::sftp {

namespace {
QString decode(const std::string& s) { return QString::fromUtf8(s.data(), static_cast<qsizetype>(s.size())); }
}  // namespace

SftpDirectoryModel::SftpDirectoryModel(QObject* parent) : QAbstractTableModel(parent) {
    m_collator.setNumericMode(true);
    m_collator.setCaseSensitivity(Qt::CaseInsensitive);
}

QString SftpDirectoryModel::formatSize(std::uint64_t bytes) {
    static const char* units[] = {"B", "KB", "MB", "GB", "TB"};
    double v = static_cast<double>(bytes);
    int u = 0;
    while (v >= 1024.0 && u < 4) {
        v /= 1024.0;
        ++u;
    }
    return u == 0 ? QStringLiteral("%1 B").arg(bytes) : QStringLiteral("%1 %2").arg(v, 0, 'f', v < 10 ? 1 : 0).arg(QLatin1String(units[u]));
}

void SftpDirectoryModel::beginLoad(const SftpPath& path, quint64 requestId) {
    beginResetModel();
    m_path = path;
    m_request = requestId;
    m_rows.clear();
    m_order.clear();
    m_error = {};
    const bool was = m_loading;
    m_loading = true;
    endResetModel();
    if (!was) {
        emit loadingChanged(true);
    }
}

void SftpDirectoryModel::clear() {
    beginResetModel();
    m_rows.clear();
    m_order.clear();
    m_error = {};
    m_request = 0;
    const bool was = m_loading;
    m_loading = false;
    endResetModel();
    if (was) {
        emit loadingChanged(false);
    }
}

void SftpDirectoryModel::appendChunk(quint64 requestId, const std::vector<SftpFileInfo>& entries, bool last, const SftpError& error) {
    if (requestId != m_request || !m_loading) {
        return;  // a stale result of a directory the user already left
    }
    if (!entries.empty()) {
        const int first = rowCount();
        beginInsertRows({}, first, first + static_cast<int>(entries.size()) - 1);
        const int base = static_cast<int>(m_rows.size());
        m_rows.reserve(m_rows.size() + entries.size());
        for (const SftpFileInfo& e : entries) {
            m_rows.push_back({e, decode(e.name)});
            m_order.push_back(static_cast<int>(m_rows.size()) - 1);
        }
        (void)base;
        endInsertRows();
    }
    if (last) {
        m_error = error;
        m_loading = false;
        resort();
        emit loadingChanged(false);
        emit loadFinished(error);
    }
}

const SftpDirectoryModel::Row* SftpDirectoryModel::rowAt(int modelRow) const {
    const int offset = hasParentRow() ? 1 : 0;
    const int i = modelRow - offset;
    if (i < 0 || i >= static_cast<int>(m_order.size())) {
        return nullptr;
    }
    return &m_rows[static_cast<std::size_t>(m_order[static_cast<std::size_t>(i)])];
}

const SftpFileInfo* SftpDirectoryModel::entryAt(const QModelIndex& index) const {
    if (!index.isValid()) {
        return nullptr;
    }
    const Row* r = rowAt(index.row());
    return r != nullptr ? &r->info : nullptr;
}

bool SftpDirectoryModel::isParentRow(const QModelIndex& index) const noexcept { return index.isValid() && hasParentRow() && index.row() == 0; }

bool SftpDirectoryModel::contains(const std::string& name) const {
    return std::any_of(m_rows.begin(), m_rows.end(), [&](const Row& r) { return r.info.name == name; });
}

int SftpDirectoryModel::rowOf(const std::string& name) const {
    const int offset = hasParentRow() ? 1 : 0;
    for (std::size_t i = 0; i < m_order.size(); ++i) {
        if (m_rows[static_cast<std::size_t>(m_order[i])].info.name == name) {
            return static_cast<int>(i) + offset;
        }
    }
    return -1;
}

int SftpDirectoryModel::rowCount(const QModelIndex& parent) const {
    if (parent.isValid()) {
        return 0;
    }
    return static_cast<int>(m_order.size()) + (hasParentRow() ? 1 : 0);
}

QVariant SftpDirectoryModel::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() < 0 || index.row() >= rowCount()) {
        return {};
    }
    if (isParentRow(index)) {
        switch (role) {
            case Qt::DisplayRole: return index.column() == Name ? QVariant(QStringLiteral("..")) : (index.column() == Type ? QVariant(tr("Directory")) : QVariant());
            case IsParentRole: return true;
            case IsNavigableRole: return true;
            case EntryTypeRole: return static_cast<int>(SftpFileType::Directory);
            default: return {};
        }
    }
    const Row* r = rowAt(index.row());
    if (r == nullptr) {
        return {};
    }
    const SftpFileInfo& e = r->info;
    switch (role) {
        case Qt::DisplayRole:
            switch (index.column()) {
                case Name: return r->name;
                case Type:
                    if (e.type == SftpFileType::Symlink) {
                        return e.linkTargetIsDirectory ? tr("Symbolic link (to directory)") : tr("Symbolic link");
                    }
                    return tr(toString(e.type));
                case Size: return e.type == SftpFileType::Directory || !e.hasSize ? QVariant() : QVariant(formatSize(e.size));
                case Modified:
                    return e.modified ? QVariant(QLocale().toString(QDateTime::fromSecsSinceEpoch(*e.modified), QLocale::ShortFormat)) : QVariant();
                case Permissions: return e.permissions.known ? QVariant(QString::fromStdString(e.permissions.symbolic())) : QVariant();
                case Owner: return decode(e.owner.empty() ? std::string() : e.owner + (e.group.empty() ? "" : ":" + e.group));
                default: return {};
            }
        case Qt::TextAlignmentRole: return index.column() == Size ? QVariant(int(Qt::AlignRight | Qt::AlignVCenter)) : QVariant();
        case Qt::ToolTipRole: {
            QString tip = r->name;
            if (e.linkTarget) {
                tip += tr("\nLink target: %1").arg(decode(*e.linkTarget));
            }
            if (e.permissions.known) {
                tip += tr("\nPermissions: %1 (%2)").arg(QString::fromStdString(e.permissions.symbolic()), QString::fromStdString(e.permissions.octal()));
            }
            return tip;
        }
        case EntryTypeRole: return static_cast<int>(e.type);
        case IsParentRole: return false;
        case IsNavigableRole: return e.isNavigable();
        case LinkTargetRole: return e.linkTarget ? QVariant(decode(*e.linkTarget)) : QVariant();
        case SortKeyRole: return r->name;
        default: return {};
    }
}

QVariant SftpDirectoryModel::headerData(int section, Qt::Orientation orientation, int role) const {
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole) {
        return {};
    }
    switch (section) {
        case Name: return tr("Name");
        case Type: return tr("Type");
        case Size: return tr("Size");
        case Modified: return tr("Modified");
        case Permissions: return tr("Permissions");
        case Owner: return tr("Owner");
        default: return {};
    }
}

Qt::ItemFlags SftpDirectoryModel::flags(const QModelIndex& index) const {
    if (!index.isValid()) {
        return Qt::NoItemFlags;
    }
    return Qt::ItemIsEnabled | (isParentRow(index) ? Qt::ItemFlags() : (Qt::ItemIsSelectable | Qt::ItemIsDragEnabled));
}

bool SftpDirectoryModel::less(const Row& a, const Row& b) const {
    const bool da = a.info.type == SftpFileType::Directory, db = b.info.type == SftpFileType::Directory;
    if (da != db) {
        return da;  // directories first, whatever the direction
    }
    const bool asc = m_sortOrder == Qt::AscendingOrder;
    const auto byName = [&](bool ascending) { return ascending ? m_collator.compare(a.name, b.name) < 0 : m_collator.compare(a.name, b.name) > 0; };
    switch (m_sortColumn) {
        case Size:
            if (a.info.size != b.info.size) return asc ? a.info.size < b.info.size : a.info.size > b.info.size;
            break;
        case Modified: {
            const std::int64_t ma = a.info.modified.value_or(0), mb = b.info.modified.value_or(0);
            if (ma != mb) return asc ? ma < mb : ma > mb;
            break;
        }
        case Type:
            if (a.info.type != b.info.type) return asc ? a.info.type < b.info.type : a.info.type > b.info.type;
            break;
        case Permissions:
            if (a.info.permissions.mode != b.info.permissions.mode) return asc ? a.info.permissions.mode < b.info.permissions.mode : a.info.permissions.mode > b.info.permissions.mode;
            break;
        case Owner:
            if (a.info.owner != b.info.owner) return asc ? a.info.owner < b.info.owner : a.info.owner > b.info.owner;
            break;
        default: return byName(asc);
    }
    return m_collator.compare(a.name, b.name) < 0;  // stable tie-break
}

void SftpDirectoryModel::sort(int column, Qt::SortOrder order) {
    m_sortColumn = column;
    m_sortOrder = order;
    resort();
}

void SftpDirectoryModel::resort() {
    if (m_order.empty()) {
        return;
    }
    emit layoutAboutToBeChanged({}, QAbstractItemModel::VerticalSortHint);
    // Remember which entry every persistent index (selection, current item) points at, then re-map after sorting.
    const QModelIndexList persistent = persistentIndexList();
    std::vector<std::pair<int, int>> before;  // entry index, column
    before.reserve(static_cast<std::size_t>(persistent.size()));
    const int offset = hasParentRow() ? 1 : 0;
    for (const QModelIndex& p : persistent) {
        before.emplace_back(p.row() - offset >= 0 && p.row() - offset < static_cast<int>(m_order.size()) ? m_order[static_cast<std::size_t>(p.row() - offset)] : -1, p.column());
    }
    std::stable_sort(m_order.begin(), m_order.end(),
                     [this](int x, int y) { return less(m_rows[static_cast<std::size_t>(x)], m_rows[static_cast<std::size_t>(y)]); });
    std::vector<int> position(m_rows.size());
    for (std::size_t i = 0; i < m_order.size(); ++i) {
        position[static_cast<std::size_t>(m_order[i])] = static_cast<int>(i);
    }
    QModelIndexList updated;
    for (std::size_t i = 0; i < before.size(); ++i) {
        updated << (before[i].first >= 0 ? index(position[static_cast<std::size_t>(before[i].first)] + offset, before[i].second) : persistent[static_cast<qsizetype>(i)]);
    }
    changePersistentIndexList(persistent, updated);
    emit layoutChanged({}, QAbstractItemModel::VerticalSortHint);
}

}  // namespace st::sftp
