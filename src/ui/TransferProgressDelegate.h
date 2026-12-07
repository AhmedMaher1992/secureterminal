#pragma once

#include <QApplication>
#include <QPainter>
#include <QStyle>
#include <QStyleOptionProgressBar>
#include <QStyledItemDelegate>

#include "sftp/SftpTransferModel.h"

namespace st::ui {

/// Draws a progress bar in the "Progress" column of a transfer table (SFTP browser, terminal transfers).
class TransferProgressDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        if (index.column() != st::sftp::SftpTransferModel::Progress) {
            QStyledItemDelegate::paint(painter, option, index);
            return;
        }
        const int percent = index.data(st::sftp::SftpTransferModel::PercentRole).toInt();
        const auto state = static_cast<st::sftp::TransferState>(index.data(st::sftp::SftpTransferModel::StateRole).toInt());
        QStyleOptionProgressBar bar;
        bar.rect = option.rect.adjusted(2, 2, -2, -2);
        bar.minimum = 0;
        bar.maximum = percent >= 0 ? 100 : 0;  // 0..0 = "busy" for unknown totals
        bar.progress = state == st::sftp::TransferState::Completed ? 100 : percent;
        bar.textVisible = true;
        bar.text = index.data(Qt::DisplayRole).toString();
        bar.state = option.state;
        QApplication::style()->drawControl(QStyle::CE_ProgressBar, &bar, painter);
    }
};

}  // namespace st::ui
