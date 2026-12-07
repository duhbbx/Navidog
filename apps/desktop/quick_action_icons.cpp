#include "quick_action_icons.hpp"
#include <QHash>
#include <QPainter>
#include <QPixmap>
#include <unordered_map>

namespace quesail::ui {
namespace {
enum class Tone { Blue, Teal, Violet, Amber, Slate, Red };
struct Glyph {
    const char* path;
    Tone tone;
};
using Icon = QuickActionIcon;

const std::unordered_map<Icon, Glyph> glyphs{
    {Icon::Connection, {"plug-zap", Tone::Teal}},
    {Icon::NewQuery, {"file-plus", Tone::Teal}},
    {Icon::NewTable, {"table-2", Tone::Blue}},
    {Icon::EditTable, {"table-2", Tone::Blue}},
    {Icon::Tables, {":/navigation-icons/table.png", Tone::Blue}},
    {Icon::Views, {":/navigation-icons/view.png", Tone::Violet}},
    {Icon::Functions, {":/navigation-icons/function.png", Tone::Violet}},
    {Icon::Procedures, {":/navigation-icons/procedure.png", Tone::Amber}},
    {Icon::Users, {":/navigation-icons/users.png", Tone::Violet}},
    {Icon::Events, {":/navigation-icons/event.png", Tone::Amber}},
    {Icon::Query, {":/navigation-icons/query.png", Tone::Teal}},
    {Icon::Backup, {"archive", Tone::Slate}},
    {Icon::Automation, {"zap", Tone::Teal}},
    {Icon::Model, {":/navigation-icons/network.png", Tone::Amber}},
    {Icon::Bi, {"chart-no-axes-column", Tone::Violet}},
    {Icon::Stop, {"square", Tone::Red}},
    {Icon::Folder, {":/navigation-icons/folder.png", Tone::Blue}},
    {Icon::Document, {"file-text", Tone::Blue}},
    {Icon::Plug, {"plug", Tone::Teal}},
    {Icon::Search, {"search", Tone::Slate}},
    {Icon::Open, {"folder-open", Tone::Blue}},
    {Icon::Save, {"save", Tone::Blue}},
    {Icon::Run, {"play", Tone::Teal}},
    {Icon::Format, {"align-left", Tone::Blue}},
    {Icon::Compare, {"arrow-left-right", Tone::Violet}},
    {Icon::Outline, {":/navigation-icons/columns.png", Tone::Violet}},
    {Icon::Export, {"download", Tone::Blue}},
    {Icon::Refresh, {"refresh-cw", Tone::Blue}},
    {Icon::Add, {"plus", Tone::Teal}},
    {Icon::Remove, {"trash-2", Tone::Red}},
    {Icon::Undo, {"undo-2", Tone::Slate}},
    {Icon::Check, {"check", Tone::Teal}},
    {Icon::Previous, {"chevron-left", Tone::Slate}},
    {Icon::Next, {"chevron-right", Tone::Slate}},
    {Icon::First, {"chevrons-left", Tone::Slate}},
    {Icon::Filter, {"filter", Tone::Blue}},
    {Icon::Link, {":/navigation-icons/link.png", Tone::Violet}},
    {Icon::Sequence, {":/navigation-icons/sequence.png", Tone::Amber}},
    {Icon::Message, {"message-square", Tone::Blue}},
    {Icon::Network, {":/navigation-icons/network.png", Tone::Violet}},
    {Icon::Settings, {"sliders-horizontal", Tone::Slate}},
    {Icon::Columns, {":/navigation-icons/column.png", Tone::Slate}},
    {Icon::Copy, {"copy", Tone::Slate}},
    {Icon::Edit, {"pencil", Tone::Blue}},
    {Icon::Import, {"upload", Tone::Teal}},
    {Icon::Close, {"x", Tone::Slate}},
    {Icon::Disconnect, {"unplug", Tone::Slate}},
    {Icon::Protection, {"shield-check", Tone::Violet}},
    {Icon::Repair, {"wrench", Tone::Amber}},
    {Icon::Terminal, {"terminal", Tone::Teal}},
    {Icon::Cut, {"scissors", Tone::Slate}},
    {Icon::Paste, {"clipboard-paste", Tone::Slate}},
    {Icon::Redo, {"redo-2", Tone::Slate}},
    {Icon::SelectAll, {"scan", Tone::Slate}},
    {Icon::Disable, {"eye-off", Tone::Slate}},
    {Icon::Info, {"info", Tone::Slate}},
    {Icon::Debug, {"bug", Tone::Amber}},
    {Icon::Fold, {"fold-vertical", Tone::Slate}},
    {Icon::Unfold, {"unfold-vertical", Tone::Slate}},
    {Icon::Database, {":/navigation-icons/database.png", Tone::Amber}},
    {Icon::NewFolder, {"folder-plus", Tone::Blue}},
    {Icon::Erase, {"eraser", Tone::Red}},
    {Icon::Up, {"arrow-up", Tone::Slate}},
    {Icon::Down, {"arrow-down", Tone::Slate}},
    {Icon::Locate, {"crosshair", Tone::Slate}},
    {Icon::Key, {":/navigation-icons/key.png", Tone::Amber}},
    {Icon::LayoutBelow, {"panel-bottom", Tone::Blue}},
    {Icon::LayoutBeside, {"panel-right", Tone::Blue}},
    {Icon::Focus, {"scan-line", Tone::Slate}},
    {Icon::Indent, {"indent-increase", Tone::Slate}},
    {Icon::Outdent, {"indent-decrease", Tone::Slate}},
    {Icon::Sidebar, {"panel-left", Tone::Blue}},
    {Icon::SaveAs, {"file-pen-line", Tone::Blue}},
    {Icon::Help, {"circle-help", Tone::Slate}},
    {Icon::Tasks, {"list-checks", Tone::Blue}},
    {Icon::Pause, {"pause", Tone::Slate}}
};

struct Palette {
    QColor stroke;
    QColor tile;
};
const Palette palettes[]{
    {"#236bb4", "#e2effb"}, {"#107f78", "#e1f2ed"}, {"#7250a9", "#eee8fa"},
    {"#935819", "#f7ecdb"}, {"#456079", "#e6edf5"}, {"#a64652", "#fae7e9"}
};

QPixmap tintedGlyph(const char* path, const QColor& color) {
    const auto name = QString::fromLatin1(path);
    QPixmap pixmap(name.startsWith(':') ? name : ":/action-icons/" + name + ".png");
    if (!pixmap.isNull()) {
        QPainter painter(&pixmap);
        painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
        painter.fillRect(pixmap.rect(), color);
    }
    return pixmap;
}
} // namespace

QIcon quickActionIcon(QuickActionIcon action, bool withTile, const QColor& foreground) {
    if (action == Icon::Terminal && withTile && !foreground.isValid()) {
        static const QIcon terminal(":/database-icons/ssh.png");
        if (!terminal.isNull()) return terminal;
    }

    static QHash<quint64, QIcon> icons;
    const quint64 tintKey = foreground.isValid() ? (quint64(foreground.rgba()) << 16) | 2 : 0;
    const quint64 key = tintKey | (quint64(action) << 2) | (withTile ? 1 : 0);
    const auto cached = icons.constFind(key);
    if (cached != icons.cend()) return *cached;

    const auto glyph = glyphs.find(action);
    if (glyph == glyphs.end()) return {};
    const auto [path, tone] = glyph->second;
    const auto& palette = palettes[static_cast<int>(tone)];
    const auto symbol = tintedGlyph(path, foreground.isValid() ? foreground : palette.stroke);
    if (symbol.isNull()) return {};

    QPixmap artwork(64, 64);
    artwork.fill(Qt::transparent);
    artwork.setDevicePixelRatio(2);
    {
        QPainter painter(&artwork);
        painter.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
        if (withTile) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(palette.tile);
            painter.drawRoundedRect(QRectF(1, 1, 30, 30), 8, 8);
        }
        const auto area = withTile ? QRect(4, 4, 24, 24) : QRect(1, 1, 30, 30);
        painter.drawPixmap(area, symbol);
        if (action == Icon::NewTable || action == Icon::EditTable) {
            const bool add = action == Icon::NewTable;
            painter.setPen(QPen(Qt::white, 1));
            painter.setBrush(add ? palettes[static_cast<int>(Tone::Teal)].stroke
                                 : palettes[static_cast<int>(Tone::Amber)].stroke);
            painter.drawEllipse(QRectF(20, 20, 10, 10));
            const auto badge = tintedGlyph(add ? "plus" : "pencil", Qt::white);
            painter.drawPixmap(QRect(21, 21, 8, 8), badge);
        }
    }
    return *icons.insert(key, QIcon(artwork));
}
} // namespace quesail::ui
