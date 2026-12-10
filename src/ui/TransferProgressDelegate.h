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
        // The Windows 11 style draws a thin bar without its label (Phase 12 gallery: at 1 % the column looked empty), so
        // the percentage is written by the delegate, on the right, in the view's text colour.
        bar.textVisible = false;
        QApplication::style()->drawControl(QStyle::CE_ProgressBar, &bar, painter);
        QString label = bar.text;
        if (label.isEmpty() && percent >= 0) label = QStringLiteral("%1 %").arg(bar.progress);
        if (!label.isEmpty()) {
            painter->save();
            painter->setPen(option.palette.color(option.state & QStyle::State_Selected ? QPalette::HighlightedText : QPalette::Text));
            painter->drawText(option.rect.adjusted(4, 0, -6, 0), Qt::AlignRight | Qt::AlignVCenter, label);
            painter->restore();
        }
    }
};

}  // namespace st::ui
