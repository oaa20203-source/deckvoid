.pragma library

// Moving the keyboard focus between the controls of a Glass screen with the arrow
// keys. A controller's D-pad arrives as arrow keys (SdlGamepadKeyNavigation), so this
// is how the screens are driven from a Steam Deck or any other gamepad.
//
// Every visible item with `glassNav: true` and a size is a stop. An arrow moves to the
// nearest stop that lies in that direction, preferring stops that line up with the
// current one. A screen calls handle() from its Keys.onPressed; controls that use an
// arrow themselves (a choice, a slider, a text field) accept it before it gets here.

var KEY_LEFT = 0x01000012
var KEY_UP = 0x01000013
var KEY_RIGHT = 0x01000014
var KEY_DOWN = 0x01000015

function stops(root) {
    var out = []
    function walk(item) {
        if (!item || !item.visible || item.opacity === 0) {
            return
        }
        if (item.glassNav === true && item.enabled && item.width > 0 && item.height > 0) {
            out.push(item)
        }
        var kids = item.children
        for (var i = 0; i < kids.length; i++) {
            walk(kids[i])
        }
    }
    walk(root)
    return out
}

function rectOf(item, root) {
    var p = item.mapToItem(root, 0, 0)
    return { "x": p.x, "y": p.y, "w": item.width, "h": item.height }
}

// The distance between two spans on one axis: 0 when they overlap
function spanGap(a, aLength, b, bLength) {
    if (a + aLength < b) return b - (a + aLength)
    if (b + bLength < a) return a - (b + bLength)
    return 0
}

// The nearest stop from `from` in the direction (dx, dy)
function nearest(list, from, root, dx, dy) {
    var c = rectOf(from, root)
    var cx = c.x + c.w / 2
    var cy = c.y + c.h / 2
    var best = null
    var bestScore = Infinity
    for (var i = 0; i < list.length; i++) {
        var s = list[i]
        if (s === from) continue
        var r = rectOf(s, root)
        var sx = r.x + r.w / 2
        var sy = r.y + r.h / 2
        var along, across
        if (dx !== 0) {
            // Its centre must be past the current one's edge on the side of the arrow, so a
            // wide item stacked above or below (the !ink pill over the categories) isn't "right"
            if (dx > 0 ? sx <= c.x + c.w : sx >= c.x) continue
            along = dx > 0 ? Math.max(0, r.x - (c.x + c.w)) : Math.max(0, c.x - (r.x + r.w))
            across = spanGap(r.y, r.h, c.y, c.h)
        }
        else {
            if (dy > 0 ? sy <= cy + 1 : sy >= cy - 1) continue
            along = dy > 0 ? Math.max(0, r.y - (c.y + c.h)) : Math.max(0, c.y - (r.y + r.h))
            across = spanGap(r.x, r.w, c.x, c.w)
        }
        // Lined-up stops win; the distance between centres breaks ties
        var score = along + 3 * across + 0.05 * Math.hypot(sx - cx, sy - cy)
        if (score < bestScore) {
            bestScore = score
            best = s
        }
    }
    return best
}

// Scroll every Flickable (a ListView is one) that holds the item so it is in view
function ensureVisible(item) {
    var margin = 12
    for (var p = item.parent; p; p = p.parent) {
        if (p.contentItem === undefined || p.contentY === undefined || p.flickableDirection === undefined) {
            continue
        }
        var pos = item.mapToItem(p.contentItem, 0, 0)
        if (p.contentHeight > p.height) {
            if (pos.y - margin < p.contentY) {
                p.contentY = Math.max(0, pos.y - margin)
            }
            else if (pos.y + item.height + margin > p.contentY + p.height) {
                p.contentY = Math.min(p.contentHeight - p.height, pos.y + item.height + margin - p.height)
            }
        }
        if (p.contentWidth > p.width) {
            if (pos.x - margin < p.contentX) {
                p.contentX = Math.max(0, pos.x - margin)
            }
            else if (pos.x + item.width + margin > p.contentX + p.width) {
                p.contentX = Math.min(p.contentWidth - p.width, pos.x + item.width + margin - p.width)
            }
        }
    }
}

function focusStop(root, item) {
    item.forceActiveFocus()
    ensureVisible(item)
    if (root.glassLast !== undefined) {
        root.glassLast = item
    }
}

// The stop that holds `item`, if `item` is inside `root`
function stopFor(item, root, list) {
    for (var p = item; p; p = p.parent) {
        if (list.indexOf(p) >= 0) return p
        if (p === root) return null
    }
    return null
}

// The item itself if it is a stop, else the first stop inside it
function firstStopIn(item, list) {
    if (!item) return null
    for (var i = 0; i < list.length; i++) {
        for (var p = list[i]; p; p = p.parent) {
            if (p === item) return list[i]
        }
    }
    return null
}

// Call from a screen's Keys.onPressed. `current` is the window's activeFocusItem;
// `fallback` is where the first arrow press lands when no control has the focus yet.
function handle(root, event, current, fallback) {
    var dx = 0, dy = 0
    switch (event.key) {
    case KEY_LEFT: dx = -1; break
    case KEY_RIGHT: dx = 1; break
    case KEY_UP: dy = -1; break
    case KEY_DOWN: dy = 1; break
    default: return
    }
    var list = stops(root)
    if (list.length === 0) return

    var from = current ? stopFor(current, root, list) : null
    if (!from) {
        // Nothing focused yet: start where the focus was last, or at the screen's default
        var start = root.glassLast && list.indexOf(root.glassLast) >= 0 ? root.glassLast
                  : (firstStopIn(fallback, list) || list[0])
        focusStop(root, start)
        event.accepted = true
        return
    }
    var next = nearest(list, from, root, dx, dy)
    if (next) {
        focusStop(root, next)
    }
    // At an edge the arrow does nothing, rather than reaching the window behind
    event.accepted = true
}
