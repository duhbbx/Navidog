#pragma once

struct WorkspaceTabSettings {
    enum class Insertion { End, AfterCurrent, Start };
    Insertion insertion = Insertion::End;
    bool newButtonOnLeft = false;
    bool compact = true;
    bool foldInactive = true;
    bool keepEditedVisible = true;
    bool hoverClose = true;
};
