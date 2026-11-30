<!-- SPDX-License-Identifier: BSD-2-Clause -->
# Zone editor: test on a real display

The editor was only driven by scripted keys in an offscreen window, because a
forwarded X display hangs SDL. This list checks it by hand on a real screen
(console X/Wayland session on the machine, not over `ssh -X`). It takes about
15 minutes.

## Setup

```sh
cd messanalyser
make
make run        # window with the test clip; zones in var/zones.ucl
```

Or, against the installed service: `messanalyser-view` as a user in both
`messanalyser-view` and `messanalyser` (full control).

Keep a second terminal open on the zones file to watch it change:
`tail -f` does not work for rewrites, so use
`while :; do clear; cat var/zones.ucl; sleep 2; done`
(service: `/var/db/messanalyser/zones.ucl`).

## Steps

Tick each step; note anything that looks wrong, with the step number.

1. [ ] `H` shows the help; `H` again hides it.
2. [ ] `E` enters the editor: existing zones show their corners, the top line
   reads `EDIT ZONES · drawing TABLES ...`.
3. Draw a table:
   1. [ ] Click 4 points around a table top. Each click adds a corner.
   2. [ ] Click the first point again: the polygon closes and gets the next
      free id (`T<n>`).
   3. [ ] Draw another and close it with `Enter` instead.
   4. [ ] Start a third, place 2 points, right-click: it is cancelled.
4. Edit:
   1. [ ] Drag one corner: only that corner moves.
   2. [ ] Drag inside a table: the whole table moves.
   3. [ ] Click a table to select it, `N`, type a name, `Enter`: the label
      shows `T<n> · name`.
   4. [ ] `+` three times: label shows `· 3 seats`; `-` back to 0: the seats
      part disappears.
   5. [ ] `Z`: toast "zoom on", label shows `· zoom`; `Z` again: off.
   6. [ ] `I` on the selected table: it becomes an ignore area (new `X<n>`
      id), `I` again: staff-only area (`S<n>`), `I` again: table.
   7. [ ] `Delete` removes the selected zone.
   8. [ ] `Esc` deselects; `Esc` while drawing cancels the drawing.
5. Suggestions (needs a few minutes of the clip, or an empty-room reference
   via `B` first):
   1. [ ] `A`: "Looking for tables..." then dashed suggestion outlines, or a
      toast that there are none.
   2. [ ] Click a suggestion, `Enter`: it becomes a table.
   3. [ ] Click another, `Delete`: it is dismissed.
   4. [ ] `Shift+A` accepts all remaining.
6. [ ] `Tab` or `1`-`9` inside the editor: toast "Leave the editor (E) before
   switching cameras"; nothing switches.
7. [ ] `E` leaves the editor. The zones file now contains every change
   (names, `seats = 3;` if you left seats, `zoom = true;` if left on).
8. [ ] Within a few seconds the new tables show status colours and counts
   in view mode (the analysis picks up the change without a restart).
9. [ ] Quit (`Q`) and start again: the zones are all still there.
10. Read-only viewer (service only): run `messanalyser-view` as a user in
    `messanalyser-view` but not `messanalyser`.
    1. [ ] The HUD shows `· read-only`.
    2. [ ] `E` gives the toast "Read-only viewer: ask an operator (group
       messanalyser) for this" and the editor does not open.
11. Second viewer at the same time (service only): open two
    `messanalyser-view` windows as operators, edit in one.
    1. [ ] The other window shows the change after the first leaves the
       editor.

## What to send back

- The step numbers that failed, with what you saw.
- `var/zones.ucl` (or `/var/db/messanalyser/zones.ucl`) after step 7.
- A screenshot (`F12`; the toast says where it was saved) of anything odd.
