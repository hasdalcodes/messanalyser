<!-- SPDX-License-Identifier: BSD-2-Clause -->
# First real camera: checklist

From "a camera on the network" to "counts I trust". Everything so far was
tested with one 848x480 clip; a real camera will differ in resolution, frame
rate, angle and lighting, so expect to tune.

## 1. Find the stream URL

The URL depends on the camera maker; check its manual or web interface. Common
forms (main stream first, sub stream second):

| Maker | URL |
|---|---|
| Hikvision | `rtsp://USER:PASS@IP:554/Streaming/Channels/101` (`102`: sub stream) |
| Dahua / Amcrest | `rtsp://USER:PASS@IP:554/cam/realmonitor?channel=1&subtype=0` (`subtype=1`: sub) |
| Reolink | `rtsp://USER:PASS@IP:554/h264Preview_01_main` (`_sub`) |
| Axis | `rtsp://USER:PASS@IP/axis-media/media.amp` |
| ONVIF cameras | the URL the ONVIF "GetStreamUri" call (or the camera's web UI) reports |

Use a camera account that can only view. Characters like `@`, `:` or `/` in the
password must be percent-encoded (`@` → `%40`).

## 2. Check the stream before messanalyser

```sh
ffprobe -rtsp_transport tcp -i 'rtsp://USER:PASS@IP:554/...' 2>&1 | grep -E 'Stream|Duration|Input'
```

- [ ] It shows `Video: h264` or `hevc`, a resolution, and a frame rate.
- [ ] Note the resolution and fps: ________

If it fails: try `-rtsp_transport udp`; check the firewall (TCP 554); try the
sub stream URL.

```sh
ffmpeg -rtsp_transport tcp -i 'rtsp://...' -t 60 -c copy /tmp/cam.mp4
```

- [ ] A 60-second recording works. Keep it: it is the benchmark clip for
  step 6.

## 3. Configure

In `/usr/local/etc/messanalyser.conf` (or a copy for testing), one block per
camera:

```ucl
cameras {
    dining {
        name = "Dining room";
        url = "rtsp://USER:PASS@IP:554/Streaming/Channels/101";
        rtsp_transport = "tcp";
        detector = "hybrid";
        tracker = "bytetrack";
        analysis_width = 848;          # see below
        cnn { model = "nanodet-plus-m-1.5x_416"; input_size = 640; }
    }
}
```

- [ ] `service messanalyser configtest` (or `messanalyser -c FILE --check-config`)
  says OK.
- **Main or sub stream?** The display and zoom crops use the stream's full
  resolution; analysis is downscaled to `analysis_width` anyway. Start with
  the main stream; switch to the sub stream if the CPU can't keep up.
- **`anchor`**: `seat` (default) for cameras on a wall or in a corner,
  `center` for a camera looking straight down.

## 4. Draw the zones

Start the service and `messanalyser-view` (or `messanalyser` with a window).

- [ ] `B` with the room empty (before opening): captures the empty-room
  reference used by the classical/hybrid detector and table suggestions.
- [ ] `E`, draw each table around its top. `+`/`-` sets the seats (caps
  duplicate counts). `I` turns a zone into an ignore area (TVs, mirrors,
  windows with people outside) or a staff-only area (bar, kitchen pass).
- [ ] For tables at the back where people look small, press `Z` (zoom).
- [ ] `U` and click a waiter's shirt a few times to learn the uniform colour.

## 5. Watch it live

For half an hour of service, watch the window and the HUD:

- [ ] HUD line 2: analysis fps close to `analysis_fps` (default 8). If the log
  says "analysis takes ... ms per frame", lower `analysis_fps` or
  `cnn.input_size`, zoom fewer tables, or use the sub stream.
- [ ] People get boxes; guests blue, staff magenta. Staff wrongly blue: more
  uniform samples (`U`), or a staff-only zone where they stand.
- [ ] Table counts match what you see most of the time. Overcounts: set the
  seats; a count that dips when someone turns away: raise `count_drop_s` for
  that table in zones.ucl.
- [ ] `top -H` shows the CPU per thread: `ma-dec-<camera>` (decoding),
  `ma-scene-<camera>` (analysis).

## 6. Measure it

With the recording from step 2 as a file camera (`url = "/tmp/cam.mp4";` in a
test config with the same zones file):

1. [ ] Write `reference.csv`: every 10 s, how many guests sit at each table
   (`time_s,table,count`, see `testdata/reference.csv`). Start after
   `arrive_s` (10 s).
2. [ ] `messanalyser -c test.conf --eval reference.csv --detectors classical,cnn,hybrid`
3. [ ] Try `Z` on the worst far table and run it again.

## What to send back

- The camera make/model, resolution and fps from step 2.
- The `--eval` output (step 6), and the config block you used.
- A screenshot (`F12`; the toast says where it was saved) during service, and `/var/log/messanalyser.log`
  lines with `camera <id>:` from the first hour.
- Anything that looked wrong, with the time it happened.
