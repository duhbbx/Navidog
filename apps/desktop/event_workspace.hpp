#pragma once

#include "workspace_pane.hpp"
#include "navidog/catalog.hpp"
#include <functional>
#include <optional>

using EventProfileProvider = std::function<std::optional<navidog::ConnectionProfile>()>;

class EventEditorPane : public WorkspacePane {
public:
    using WorkspacePane::WorkspacePane;
    std::function<void()> saved, closeRequested;
    virtual bool hasDraftChanges() const = 0;
    virtual bool isSaving() const = 0;
};
