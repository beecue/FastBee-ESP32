#pragma once

#include <cstdint>

namespace FastBee {
namespace Screen {

// Indices are valid only within the original, immutable layout revision.
// Never pass a borrowed snapshot, touch point or renderer to the save task.
struct AppSwap {
    static constexpr uint8_t PLACE = UINT8_MAX;
    uint32_t revision = 0;
    uint8_t page = 0, source = 0, target = 0;
    uint16_t x = 0, y = 0;
};

enum class EditResult : uint8_t { Idle, Pending, Saved, Conflict, Failed };

struct DesktopEditor {
    static constexpr int NO_ICON = -1, CANCEL = -2, SAVE = -3;
    static constexpr uint32_t HOLD_MS = 750, FRAME_MS = 50, TAP_MS = 900;
    static constexpr int TAP_SLOP = 14;
    uint32_t revision = 0;
    int page = -1, source = NO_ICON, target = NO_ICON, contact = NO_ICON;
    bool dragging = false, down = false, presented = false;
    uint16_t grabX = 0, grabY = 0, x = 0, y = 0, baseX = 0, baseY = 0;
    uint32_t lastDraw = 0, contactAt = 0;
    bool positioned = false, blocked = false, moved = false, drawPending = false;
    EditResult result = EditResult::Idle;

    // Keep the same clearance as the Web designer for a free drop.
    static bool separated(int x, int y, int w, int h, int a, int b, int c, int d) {
        return x + w + 8 <= a || a + c + 8 <= x || y + h + 8 <= b || b + d + 8 <= y;
    }

    bool active() const { return page >= 0; }
    bool current(uint32_t rev, int index) const { return revision == rev && page == index; }
    bool pending() const { return result == EditResult::Pending; }
    bool conflict() const { return result == EditResult::Conflict; }
    bool canSave() const { return (positioned || target >= 0) && !blocked && !pending() && !conflict(); }

    // Retain a changed sample until the next refresh slot. An idle finger
    // doesn't trigger repeated snapshot rebuilds. Release always repaints.
    bool refreshDrag(bool changed, uint32_t now) {
        drawPending |= changed;
        if (!drawPending || now - lastDraw < FRAME_MS) return false;
        drawPending = false;
        lastDraw = now;
        return true;
    }

    void begin(uint32_t rev, int index, int icon, uint16_t px = 0, uint16_t py = 0) {
        *this = DesktopEditor{};
        revision = rev;
        page = index;
        source = icon;
        grabX = px;
        grabY = py;
        dragging = down = true;
    }

    void invalidate() {
        if (pending()) return;
        result = EditResult::Conflict;
        contact = NO_ICON;
        dragging = presented = false;
    }

    // Sleep and controller recovery terminate all local contacts. An accepted
    // asynchronous write still owns its result until a new snapshot arrives.
    void interrupt() {
        if (!pending()) *this = DesktopEditor{};
        down = dragging = presented = false;
        contact = NO_ICON;
    }

    // Initial drag may choose an icon, never a toolbar action. A new tap
    // must start after the draft was displayed and end on the same button.
    bool input(bool pressed, int hit, bool cancelled, uint16_t px = 0, uint16_t py = 0, uint32_t now = 0) {
        if (cancelled || pending()) {
            if (cancelled && dragging && !pending()) {
                positioned = blocked = presented = false;
                target = NO_ICON;
            }
            down = pressed && !cancelled;
            dragging = false;
            contact = NO_ICON;
            return false;
        }
        if (dragging && !conflict()) {
            target = hit >= 0 && hit != source ? hit : NO_ICON;
        } else if (pressed && !down) {
            contact = presented ? hit : NO_ICON;
            grabX = px;
            grabY = py;
            contactAt = now;
        } else if (contact != hit || now - contactAt > TAP_MS ||
                   px > grabX + TAP_SLOP || grabX > px + TAP_SLOP ||
                   py > grabY + TAP_SLOP || grabY > py + TAP_SLOP) {
            // Save spans a quarter of a large panel. A swipe entirely inside
            // that area must not become a tap, even if it returns to its start.
            contact = NO_ICON;
        }
        if (pressed) {
            down = true;
            return false;
        }
        if (!down) return false;
        down = false;
        if (dragging) {
            dragging = false;
            if (target >= 0) positioned = false;
            presented = false;
        } else if (contact == CANCEL) {
            *this = DesktopEditor{};
        } else if (contact == SAVE && canSave()) {
            presented = false;
            result = EditResult::Pending;
            return true;
        } else if (contact >= 0 && !conflict()) {
            positioned = blocked = false;
            target = contact == source ? NO_ICON : contact;
            result = EditResult::Idle;
            presented = false;
        }
        return false;
    }
};

}  // namespace Screen
}  // namespace FastBee
