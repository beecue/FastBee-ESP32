#pragma once

#include <cstdint>

namespace FastBee {
namespace Screen {

// Indices are valid only within the original, immutable layout revision.
// Never pass a borrowed snapshot, touch point or renderer to the save task.
struct AppSwap {
    uint32_t revision = 0;
    uint8_t page = 0, source = 0, target = 0;
};

enum class EditResult : uint8_t { Idle, Pending, Saved, Conflict, Failed };

struct DesktopEditor {
    static constexpr int NO_ICON = -1, CANCEL = -2, SAVE = -3;
    static constexpr uint32_t HOLD_MS = 750;
    uint32_t revision = 0;
    int page = -1, source = NO_ICON, target = NO_ICON, contact = NO_ICON;
    bool dragging = false, down = false, presented = false;
    EditResult result = EditResult::Idle;

    bool active() const { return page >= 0; }
    bool current(uint32_t rev, int index) const { return revision == rev && page == index; }
    bool pending() const { return result == EditResult::Pending; }
    bool conflict() const { return result == EditResult::Conflict; }
    bool canSave() const { return target >= 0 && !pending() && !conflict(); }

    void begin(uint32_t rev, int index, int icon) {
        *this = DesktopEditor{};
        revision = rev;
        page = index;
        source = icon;
        dragging = down = true;
    }

    void invalidate() {
        if (pending()) return;
        result = EditResult::Conflict;
        contact = NO_ICON;
        presented = false;
    }

    // Initial drag may choose an icon, never a toolbar action. A new tap
    // must start after the draft was displayed and end on the same button.
    bool input(bool pressed, int hit, bool cancelled) {
        if (cancelled || pending()) {
            down = pressed && !cancelled;
            dragging = false;
            contact = NO_ICON;
            return false;
        }
        if (pressed) {
            if (!down) contact = presented ? hit : NO_ICON;
            else if (contact != hit) contact = NO_ICON;
            down = true;
            if (dragging && !conflict()) target = hit >= 0 && hit != source ? hit : NO_ICON;
            return false;
        }
        if (!down) return false;
        down = false;
        if (dragging) {
            dragging = false;
            presented = false;
        } else if (contact == CANCEL) {
            *this = DesktopEditor{};
        } else if (contact == SAVE && canSave()) {
            presented = false;
            result = EditResult::Pending;
            return true;
        } else if (contact >= 0 && !conflict()) {
            target = contact == source ? NO_ICON : contact;
            result = EditResult::Idle;
            presented = false;
        }
        return false;
    }
};

}  // namespace Screen
}  // namespace FastBee
