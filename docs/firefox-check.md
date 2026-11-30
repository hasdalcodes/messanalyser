<!-- SPDX-License-Identifier: BSD-2-Clause -->
# Web dashboard: Firefox check

The dashboard was only tested in headless Chrome. This checks it in Firefox
on your desktop (about 10 minutes). Use a current Firefox; note its version.

## Setup

The service (or `make run`) needs the web block on, e.g. in the config:

```ucl
web {
    listen = "0.0.0.0:8443";
    tls { generate_self_signed = true; }
}
```

and a web user (`--add-user NAME --role operator`). Open
`https://<host>:8443/`. Version: Firefox ________

## Steps

1. Login
   1. [ ] The self-signed certificate warning appears once; accept it.
   2. [ ] A wrong password shows an error; the right one opens the live page.
2. Live page
   1. [ ] MJPEG mode (default): video plays with table outlines and labels.
   2. [ ] Switch to **Raw video**: the camera's H.264 plays, and the overlay
      (outlines, labels, person boxes) is drawn on top and stays in sync
      when people move.
      If it stays black, note the console message (F12 → Console).
   3. [ ] Switch back to MJPEG; reload the page: the mode you chose is kept.
   4. [ ] Heatmap selector: guests / staff / everyone, last hour / today.
   5. [ ] With several cameras: the camera selector switches.
3. Tables page
   1. [ ] Cards for every table, sorted by status; the sort selector works.
   2. [ ] A table with seats set shows a **Seats** row; a zoomed table shows a
      small `zoom` tag after the camera name.
   3. [ ] When a guest is briefly missed the count shows like `4 (3?)` and
      the tooltip on it says it may drop.
   4. [ ] As operator: **Reset session** asks for confirmation and resets.
4. Events page
   1. [ ] Today's events list; the day picker and camera filter work.
   2. [ ] Snapshot links open (if snapshots are on).
5. Stats page
   1. [ ] The four figures at the top, the occupancy and turns charts, and
      the heatmaps show; previous/next day buttons work.
   2. [ ] "Show as table" switches the occupancy chart to a table.
   3. [ ] Hovering a bar shows its value.
6. General
   1. [ ] Dark mode (if your desktop uses it): text readable, charts visible.
   2. [ ] A narrow window (phone width): no sideways scrolling, menus usable.
   3. [ ] Log out, then open `https://<host>:8443/tables.html`: you land on
      the login page.

## What to send back

- The Firefox version and the step numbers that failed.
- For failures: a screenshot and any red lines from the console (F12 →
  Console).
