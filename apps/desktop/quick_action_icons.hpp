#pragma once

#include <QColor>
#include <QIcon>

namespace navidog::ui {

enum class QuickActionIcon {
    Connection, NewQuery, NewTable, EditTable, Tables, Views,
    Functions, Procedures, Users, Events, Query, Backup, Automation, Model, Bi, Stop,
    Folder, Document, Plug, Search, Open, Save, Run, Format, Compare, Outline,
    Export, Refresh, Add, Remove, Undo, Check, Previous, Next, First, Filter,
    Link, Sequence, Message, Network, Settings, Columns, Copy,
    Edit, Import, Close, Disconnect, Protection, Repair, Terminal, Cut, Paste, Redo,
    SelectAll, Disable, Info, Debug, Fold, Unfold, Database, NewFolder, Erase, Up, Down, Locate, Key, LayoutBelow, LayoutBeside, Focus, Indent, Outdent, Sidebar, SaveAs, Help,
    Tasks, Pause
};

QIcon quickActionIcon(QuickActionIcon action, bool withTile = true,
                      const QColor& foreground = {});

} // namespace navidog::ui
