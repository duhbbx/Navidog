#pragma once

#include <QPainter>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QTextLayout>
#include <QVariant>

namespace navidog::ui {

inline constexpr int searchHighlightRole = Qt::UserRole + 1;

inline bool paintSearchHighlights(QPainter *painter, const QStyle &style,
                                  const QStyleOptionViewItem &option, const QVariantList &highlights) {
    if (highlights.isEmpty())
        return false;
    const auto textRect = style.subElementRect(QStyle::SE_ItemViewItemText, &option, option.widget)
                               .adjusted(3, 0, -3, 0);
    if (textRect.isEmpty())
        return false;
    const auto text = option.fontMetrics.elidedText(option.text, Qt::ElideRight, textRect.width());
    const int visibleLength = int(text.size()) -
        (text != option.text && text.endsWith(QChar(0x2026)) ? 1 : 0);

    QTextCharFormat match;
    match.setBackground(QColor("#ffe2a7"));
    match.setForeground(QColor("#543508"));
    QVector<QTextLayout::FormatRange> formats;
    for (const auto &value : highlights) {
        const auto range = value.toPoint();
        if (range.x() >= 0 && range.x() < visibleLength && range.y() > 0)
            formats.append({range.x(), qMin(range.y(), visibleLength - range.x()), match});
    }
    if (formats.isEmpty())
        return false;

    QTextLayout line(text, option.font);
    line.setFormats(formats);
    line.beginLayout();
    auto row = line.createLine();
    if (row.isValid())
        row.setLineWidth(textRect.width());
    line.endLayout();
    if (!row.isValid())
        return false;

    auto background = option;
    background.text.clear();
    style.drawControl(QStyle::CE_ItemViewItem, &background, painter, background.widget);
    const auto group = !(option.state & QStyle::State_Enabled) ? QPalette::Disabled
        : (option.state & QStyle::State_Active) ? QPalette::Active : QPalette::Inactive;
    const auto role = (option.state & QStyle::State_Selected) ? QPalette::HighlightedText : QPalette::Text;
    painter->save();
    painter->setClipRect(textRect, Qt::IntersectClip);
    painter->setPen(option.palette.color(group, role));
    line.draw(painter, QPointF(textRect.left(), textRect.top() + (textRect.height() - row.height()) / 2));
    painter->restore();
    return true;
}

} // namespace navidog::ui
