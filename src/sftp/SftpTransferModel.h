#pragma once

#include <QAbstractTableModel>
#include <map>
#include <vector>

#include "sftp/SftpTypes.h"

namespace st::sftp {

/// One row per transfer of a connection (Qt model/view, GUI thread). Updated from SftpConnection::transferChanged, which is
/// already throttled by the service (about 10 updates per second per transfer), so a row update is cheap.
/// Finished rows stay until clearFinished(); the number of rows is bounded by the service's finished-history limit.
class SftpTransferModel : public QAbstractTableModel {
    Q_OBJECT
public:
    enum Column { Name, Direction, Progress, Size, Speed, Status, ColumnCount };
    enum Role { PercentRole = Qt::UserRole + 1, StateRole, TransferIdRole, IsFinalRole };

    explicit SftpTransferModel(QObject* parent = nullptr) : QAbstractTableModel(parent) {}

    /// Inserts or updates the row of `progress.id`.
    void update(const TransferProgress& progress);
    void clearFinished();
    void clear();

    [[nodiscard]] TransferId idAt(int row) const;
    [[nodiscard]] int rowFor(TransferId id) const;
    [[nodiscard]] const TransferProgress* find(TransferId id) const;
    [[nodiscard]] int activeCount() const;  // not final
    [[nodiscard]] bool hasFinished() const;

    int rowCount(const QModelIndex& parent = {}) const override { return parent.isValid() ? 0 : static_cast<int>(m_rows.size()); }
    int columnCount(const QModelIndex& parent = {}) const override { return parent.isValid() ? 0 : ColumnCount; }
    QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;

    /// "12.3 MB/s" style text.
    [[nodiscard]] static QString formatRate(double bytesPerSecond);
    /// Human-readable description of a transfer's outcome (error text, skipped/kept notes).
    [[nodiscard]] static QString describe(const TransferProgress& p);

private:
    std::vector<TransferProgress> m_rows;
};

}  // namespace st::sftp
