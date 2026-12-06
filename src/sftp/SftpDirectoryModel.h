#pragma once

#include <QAbstractTableModel>
#include <QCollator>
#include <QString>
#include <vector>

#include "sftp/SftpTypes.h"

namespace st::sftp {

/// Table model of one remote directory (Qt model/view; lives on the GUI thread, fed only through queued signals).
///
/// Columns: Name, Type, Size, Modified, Permissions, Owner. Listings arrive in bounded chunks (appendChunk) so a
/// directory with tens of thousands of entries never produces one huge update. Sorting is local (the server is not
/// queried again): directories first, then the chosen column. A synthetic ".." row is shown first in every directory except
/// the root. Names are displayed exactly as the server sent them (UTF-8 decoded; invalid sequences replaced for display only).
class SftpDirectoryModel : public QAbstractTableModel {
    Q_OBJECT
public:
    enum Column { Name, Type, Size, Modified, Permissions, Owner, ColumnCount };
    enum Role { EntryTypeRole = Qt::UserRole + 1, SortKeyRole, IsParentRole, IsNavigableRole, LinkTargetRole };

    explicit SftpDirectoryModel(QObject* parent = nullptr);

    /// Starts loading `path`: clears the rows and marks the model as loading. Chunks of older requests are ignored.
    void beginLoad(const SftpPath& path, quint64 requestId);
    /// Adds a chunk of `request`; `last` finishes the load (final sort); `error` marks a failed listing.
    void appendChunk(quint64 requestId, const std::vector<SftpFileInfo>& entries, bool last, const SftpError& error);
    /// Forgets everything (disconnected / closed).
    void clear();

    [[nodiscard]] const SftpPath& path() const noexcept { return m_path; }
    [[nodiscard]] quint64 requestId() const noexcept { return m_request; }
    [[nodiscard]] bool loading() const noexcept { return m_loading; }
    [[nodiscard]] const SftpError& error() const noexcept { return m_error; }
    [[nodiscard]] int entryCount() const noexcept { return static_cast<int>(m_rows.size()); }  // without ".."
    /// The entry behind an index; nullptr for the ".." row and invalid indexes.
    [[nodiscard]] const SftpFileInfo* entryAt(const QModelIndex& index) const;
    [[nodiscard]] bool isParentRow(const QModelIndex& index) const noexcept;
    [[nodiscard]] bool contains(const std::string& name) const;
    /// Row of the entry with this name (including the ".." offset) or -1.
    [[nodiscard]] int rowOf(const std::string& name) const;

    int rowCount(const QModelIndex& parent = {}) const override;
    int columnCount(const QModelIndex& parent = {}) const override { return parent.isValid() ? 0 : ColumnCount; }
    QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;
    Qt::ItemFlags flags(const QModelIndex& index) const override;
    void sort(int column, Qt::SortOrder order = Qt::AscendingOrder) override;

    [[nodiscard]] static QString formatSize(std::uint64_t bytes);

signals:
    void loadingChanged(bool loading);
    void loadFinished(const st::sftp::SftpError& error);

private:
    struct Row {
        SftpFileInfo info;
        QString name;  // decoded once, for display and sorting
    };
    [[nodiscard]] bool hasParentRow() const noexcept { return !m_path.isRoot(); }
    [[nodiscard]] const Row* rowAt(int modelRow) const;
    [[nodiscard]] bool less(const Row& a, const Row& b) const;
    void resort();

    SftpPath m_path;
    quint64 m_request = 0;
    bool m_loading = false;
    SftpError m_error;
    std::vector<Row> m_rows;
    std::vector<int> m_order;  // displayed order: indices into m_rows
    int m_sortColumn = Name;
    Qt::SortOrder m_sortOrder = Qt::AscendingOrder;
    QCollator m_collator;
};

}  // namespace st::sftp
