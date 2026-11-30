# messanalyser

Live restaurant table analytics from IP cameras, for FreeBSD. C++20, BSD make.

For each table it reports how many guests are seated, how long they have
been there, and when staff last visited. It logs sessions and alerts, and
shows everything as a live overlay: in a local SDL3 window
(`messanalyser-view`) and in an HTTPS web dashboard.

## Build

```sh
pkg install ffmpeg opencv sdl3 sdl3_ttf libwebsockets libucl sqlite3 curl dejavu
# ncnn (CNN detector): from ports, CPU only
echo 'misc_ncnn_UNSET+=VULKAN' >> /etc/make.conf
cd /usr/ports/misc/ncnn && make BATCH=yes install clean

make            # messanalyser, messanalyser-view, unit tests
make test       # unit tests
make models     # NanoDet-Plus models (Apache-2.0) into models/
make run        # sample config: test clip (testdata/), window, ./var
```

## Install as a service

```sh
make install                     # PREFIX=/usr/local, honours DESTDIR
make setup-user                  # as root: user messanalyser, groups messanalyser(-view)
cp /usr/local/etc/messanalyser.conf.sample /usr/local/etc/messanalyser.conf   # set cameras
su -m messanalyser -c 'messanalyser -c /usr/local/etc/messanalyser.conf --add-user NAME --role operator'
sysrc messanalyser_enable=YES
service messanalyser start       # headless: analysis, logging, web, viewer socket
messanalyser-view                # local window (group messanalyser-view: watch only;
                                 #   operators need messanalyser as well: full control)
```

`service messanalyser configtest` checks the configuration.

The service logs to `/var/log/messanalyser.log` (a rule in
`PREFIX/etc/syslog.d`, rotated daily or at 1 MB by `PREFIX/etc/newsyslog.conf.d`,
7 kept). Once after installing: `touch /var/log/messanalyser.log && service syslogd reload`.

`tools/root-smoke-test.sh` (as root) checks an installed system end to end: the
service account, the rc.d service, restart after a crash, and viewer socket
permissions. Pass `-p messanalyser-0.5.1.pkg` to install the package first and
`-v testdata/restaurant_cctv.mp4` for a test camera. It prints PASS/FAIL per step
and puts rc.conf back as it was.

The FreeBSD port is in `port/`. To use it:

1. Run `make dist`.
2. Copy the tarball to `/usr/ports/distfiles`.
3. Copy `port/` to `/usr/ports/multimedia/messanalyser`.
4. In that directory run `make makesum install`.

## Programs

| | |
|---|---|
| `messanalyser` | The analysis service. With a display and without `-n` it also opens the window in-process. |
| `messanalyser -n` | Headless (the rc.d service). |
| `messanalyser --add-user / --passwd / --del-user / --set-role / --list-users` | Web users (SQLite, SHA-512 crypt). |
| `messanalyser --check-config` | Validate the configuration. |
| `messanalyser --eval FILE.csv [--detectors a,b] [--trackers a,b]` | Accuracy benchmark against hand counts (see below). |
| `messanalyser-view` | Window for the running service (UNIX socket + shared-memory video). |

## Layout

| Path | Contents |
|---|---|
| `src/core` | config (UCL), logging (syslog), event bus, maintenance |
| `src/video` | RTSP/file input (libav), packet queue, fMP4 remux |
| `src/vision` | classical / CNN (ncnn) / hybrid detectors, trackers, staff scoring |
| `src/scene` | zones, table sessions, alerts, heatmaps, table suggestions, analysis loop |
| `src/store` | SQLite events, users, queries, snapshots, webhook |
| `src/web` | HTTPS/WebSocket server (libwebsockets), MJPEG, TLS certificates |
| `src/ui` | SDL3 window, overlay, zone editor |
| `src/viewer` | service ↔ viewer protocol, shared-memory frames, `messanalyser-view` |
| `www/` | dashboard (plain JS, no build step) |
| `etc/` | sample and production configs, rc.d script |
| `tools/` | model download, user setup, root smoke test |
| `docs/` | checklists: zone editor on a real display, first real camera, dashboard in Firefox |
| `testdata/` | test zones and reference counts (the test clip itself is not distributed) |

## Window keys

Press `H` in the window for the full list. The main ones:

| Key | Action |
|---|---|
| `E` | zone editor |
| `A` | suggest tables (in the editor) |
| `+` / `-` | seats of the selected table (in the editor); caps its head count, shown as `4+` |
| `Z` | zoom on/off for the selected table (in the editor): extra CNN pass on a close-up crop |
| `I` | cycle zone kind: table, ignore, staff (in the editor) |
| `M` / `Shift+M` | heatmap / heatmap period |
| `K` | acknowledge alerts |
| `B` | capture empty-room reference |
| `U` | sample the staff uniform colour |
| `R` | reset a table |
| `D` | detector mask |
| `G` | grid of all cameras |
| `F12` | screenshot |

## Duplicate detections

The same person is sometimes detected twice (a box inside a box). Four
settings deal with this, all per camera:

| Setting | Default | Effect |
|---|---|---|
| `cnn.containment` | 0.7 | drop a box whose area lies at least this much inside a better one |
| `tracking.merge_iou` / `merge_contain` / `merge_frames` | 0.6 / 0.8 / 3 | merge two tracks that overlap this much for this many analysis frames (older id kept) |
| `session.count_window_s` | 3 | table head count = most frequent count over this window |
| `seats` (per table, in zones.ucl or `+`/`-` in the editor) | 0 (off) | head count never exceeds it; capped counts show as `4+` |

Set any of them to 0 to turn it off.

## Missed guests

The opposite problem: a guest with their back to the camera, or hidden by
another, is missed for a few seconds. The head count therefore rises at
once but only drops after the lower count has held for
`session.count_drop_s` (default 10 s). Override it per table in zones.ucl
with `count_drop_s = 20;` in the table's block. The event log and
statistics use the same held count that the screen shows.
While a lower count is waiting, the window and the dashboard show it as a
hint: `4 (3?)` means 4 guests are held and 3 are seen right now.
`session.count_stable_s` from earlier versions is no longer used; a config
that still sets it starts normally and logs a warning.

## Which table a person is at

A person belongs to the table whose zone contains one point of their box,
set per camera with `anchor`:

| `anchor` | Point | For |
|---|---|---|
| `seat` (default) | a quarter of the box height up from the bottom | angled cameras; lands on the table even when the feet are hidden or stick out in front |
| `foot` | bottom centre | angled cameras with zones drawn around table and chairs |
| `center` | box centre | cameras looking straight down |

## Far tables (zoom)

People at the back of the room can be too small for the CNN. Mark such a
table with `Z` in the editor (or `zoom = true;` in zones.ucl): each CNN run
then also looks at a close-up crop around it, cut from the camera's full
resolution; zoomed tables carry a `zoom` tag on the dashboard's Tables page.
The crop is the table's bounds widened by `cnn.zoom_margin` (0.5) of its
width on each side and its height below, and `cnn.zoom_up` (1.5) of its
height above. Overlapping crops are merged when the merged crop is no
bigger than the two apart. Boxes cut by a crop edge are dropped; the rest are
merged with the full-frame boxes.

Each crop is one more CNN run, so zoom only the far, small tables (a large
near table gives a large crop and little magnification). If analysis can no
longer keep up with `analysis_fps`, the log says so once a minute. The
`hybrid` detector runs the CNN only a few times per second and is the
cheaper choice with zoom.

A smaller CNN input for the crops does not make zoom cheaper: on the test
clip the gain disappears below 640 px, because it comes from enlarging the
crop.

Known limit: a guest seen from behind with dark hair against a dark chair
scores only 0.13-0.20 with NanoDet-Plus, even zoomed, below the 0.3 that
ByteTrack needs to start a track (back-middle table of the test clip). A
sharper or closer camera helps; lowering `tracking.high_score` counts more
false "guests".

## Accuracy benchmark

```sh
messanalyser -c my.conf --eval testdata/reference.csv --detectors classical,cnn,hybrid
messanalyser -c my.conf --eval testdata/reference.csv --trackers centroid,sort,bytetrack
```

plays the camera's file as fast as the CPU allows, analyses it exactly as
live (`analysis_fps` on the file's own clock), and compares the count shown
for each table with a CSV of hand counts (`time_s,table,count`, `#`
comments). It prints the mean absolute error, the share of exact and ±1
counts, the per-table error and every compared count. `--detectors` and
`--trackers` combine (every detector with every tracker). `--camera ID`
picks the camera when there are several. Snapshots are off and events are not stored.

Trackers on the test clip (CNN, zoom on the back tables): ByteTrack MAE 1.07,
SORT 1.76, centroid 1.85. A camera that sets no `tracker` therefore gets
ByteTrack with the `cnn` and `hybrid` detectors and centroid with `classical`
(whose blobs carry no useful confidence). Count settings: the 10 s drop hold
lowers the error from 1.22 to 1.07; the 3 s window made little difference.

`testdata/reference.csv` holds counts for the test clip against
`testdata/zones.sample.ucl` (point `zones_file` there). Results with
`hybrid`/`cnn` (1.5x model at 640 px):

| | MAE | within ±1 | CNN ms/frame |
|---|---|---|---|
| cnn, no zoom | 1.56 | 50 % | 79 |
| cnn, zoom on T4–T6 | 1.07 | 76 % | 273 |
| hybrid, zoom on T4–T6 | 1.37 | 67 % | 122 |

## Licence

BSD 2-Clause, see `LICENSE`. The test clip in `testdata/` is not part of the
project and is not redistributed.
