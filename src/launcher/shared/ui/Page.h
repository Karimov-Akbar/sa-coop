#pragma once
#include "shared/ui/Ui.h"

namespace coop::launcher::ui {

// A screen of the launcher. Frame draws it and reacts to the pass's input (Ui is immediate-mode).
class Page {
public:
    virtual ~Page() = default;
    virtual void Frame(Ui& ui) = 0;
    virtual int FirstFocus() const { return 0; }  // the item under the cursor when the page opens
    virtual bool Busy() const { return false; }   // something moves on it (progress, a wait): frames on a timer
    virtual uint64_t FrameAt() const { return 0; }  // a pass is wanted at this GetTickCount64() (an animation), 0: none
    virtual bool Capturing() const { return false; }  // a key is being set: every key goes to the page, Esc too
    virtual void Shown() {}  // on top again: the page over it closed (it may have changed what this one shows)
};

}  // namespace coop::launcher::ui
