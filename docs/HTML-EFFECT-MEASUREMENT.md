# HTML/canvas runtime measurement — Part of #11

> **Status (2026-11-22): report only; the runtime is parked.** The owner read
> these numbers and decided not to adopt an HTML runtime for now. The prototype
> this report measures (`bin/measure-html-effect`, `src/htmleffect.*`,
> `tests/html/rainbow.html` and the `omaneon_webengine` build flag) was **not**
> merged: it lives on the branch `night/11-html-measure` at commit `b57431e`
> (pull request #40, closed without merging). Check out that branch to
> reproduce the steps below. Issue #45 records a later spike with Hypercolor's
> effects, for when this is picked up again.

This is a measurement prototype, not an adoption or effect-format decision.
QtWebEngine 6.12.0 renders an original local HTML/canvas rainbow through a hidden
Qt Quick WebEngineView in the daemon. The existing QQuickRenderControl reads the
320×200 image; the existing daemon samples it for one virtual strip. No device
plugin, sampling, packaging, installed effect, or default build behavior changes.

## Reproduction

From the repository root:

```sh
bin/build
bin/test
ldd build/omaneon | grep -i webengine # expected: no output (grep exit 1)
mkdir -p build-webengine
(cd build-webengine && qmake6 ../omaneon.pro CONFIG+=omaneon_webengine && make -j8)
bin/measure-html-effect /tmp/omaneon-night-11 > /tmp/omaneon-night-11/measurement.txt 2>&1
```

The build flag is off by default. Only the flagged build compiles `htmleffect.*`
and links WebEngine. `OMANEON_HTML_EFFECT=/absolute/path/to/tests/html/rainbow.html`
adds the private `html-measure` ID to that daemon's catalog. Select it with
`omaneon effect html-measure`; return with `omaneon effect rainbow`, using that
daemon's isolated `XDG_RUNTIME_DIR`. This is a temporary selector, not a proposed
format or discovery convention. The HTML page is outside `effects/` and is not
bundled. Its 256 full-height hue bands, saturation and brightness match default
rainbow's complexity and hue rate; it uses requestAnimationFrame. Browser painting
may occur more often than the host's 30 fps, and that work counts in its CPU cost.

The script requires Bash, Python 3 and Linux `/proc`. It starts fresh processes
for default rainbow, flagged rainbow and flagged HTML, on each backend. Each uses
a private short runtime directory under `/run/user/1000`, temporary config with
`fps:30`, only a copied `virtual.js`, `OMANEON_VIRTUAL_DEVICES=1`, and
`OMANEON_SMBUS=0`. Software uses `QT_QPA_PLATFORM=offscreen`; OpenGL uses
`QT_QPA_PLATFORM=wayland` and the absolute session socket
`WAYLAND_DISPLAY=/run/user/1000/wayland-1`. It does not control the installed
service or write user configuration. Daemon termination and temporary-directory
cleanup run in a `finally` block, including trapped SIGTERM/KeyboardInterrupt;
remaining descendants are killed. No real hardware or PipeWire stream is opened.

No Chromium command-line flags are needed. The script explicitly removes inherited
Chromium flags and sandbox-disable variables. The Chromium sandbox remains enabled.
The view uses an off-the-record profile; the request interceptor permits only the
specified local page URL, and the page's CSP forbids remote resources and connections.
Local content's remote/file-access settings are also disabled. This is a trusted
prototype page, not a security sandbox for arbitrary third-party effect programs.

## Method and limits

Host: Intel Core i9-12900K, Linux 7.2.15-1-omarchy x86_64; Qt 6.12.0.
Base: `4f78539584db86a0c340dd6e6f4356953c7057c4`.
Five seconds of warmup follows selection. Two PNG snapshots 200 ms apart must
change and report 320×200 before measurement. Then a monotonic five-second window
measures `/proc/<pid>/stat` utime+stime divided by CLK_TCK and wall time, as percent
of one core. This includes all threads and the full descendant process tree,
including Chromium's helpers. Processes are identified by PID and start time;
periodic samples retain counters from children that exit during the window.
Children born and exiting entirely between 100 ms samples could be missed.

RSS is the peak sum of `/proc/<pid>/status` VmRSS sampled every 100 ms during that
window. The appendix also gives the daemon's own final RSS. Summed RSS counts
shared mappings in each process, intentionally following the requested whole-tree
RSS cost rather than PSS. MiB means 1,048,576 bytes; the added-memory budget is
100 MB (100,000,000 bytes). Differences use the same backend's default-build
rainbow peak, so the WebEngine linkage cost is included. Flagged rainbow is also
shown to distinguish linkage from active-browser costs. This is one short run per
case, not a statistical benchmark or a promise for other machines. No perf,
strace, package installation, or network resources were used for the prototype.

The script verifies target fps=30, observed fps≥28 and exactly one virtual device.
Canvas snapshots, process counters and retention evidence are saved alongside
logs under `/tmp/omaneon-night-11/`. An unavailable backend or non-animating canvas
is printed as NOT MEASURED, never assigned an estimated result.

## Results and budget decisions

| Backend | Default rainbow CPU | Flagged rainbow CPU | HTML CPU | HTML CPU budget | Decision |
|---|---:|---:|---:|---:|---|
| Software | 3.58% | 2.99% | 3.58% | ≤12% | **PASS** |
| OpenGL | 4.38% | 4.58% | 29.20% | ≤8% | **FAIL** |

| Backend | Default rainbow tree RSS | Flagged rainbow tree RSS | HTML tree RSS | Added RSS vs default | ≤100 MB added |
|---|---:|---:|---:|---:|---|
| Software | 112.85 MiB | 136.93 MiB | 683.05 MiB | 570.20 MiB (597.9 MB) | **FAIL** |
| OpenGL | 167.18 MiB | 190.67 MiB | 758.65 MiB | 591.47 MiB (620.2 MB) | **FAIL** |

All six cases were measured unattended. HTML reached 30.00 completed host frames
per second on both backends. The daemon alone used 284.73 MiB (software) and
368.81 MiB (OpenGL); counting only it would substantially understate the cost.
There were five processes during HTML measurement, versus one for either rainbow
baseline. Even against the flagged rainbow baseline, added RSS exceeds the budget
by a wide margin. The small software CPU difference between the two rainbow
baselines is within the limitations of a single short measurement.

Five seconds after `effect.set {"id":"rainbow"}`, `effect.get` confirmed rainbow
on each backend. `/proc/<daemon>/maps` still contained libQt6WebEngineCore and
libQt6WebEngineQuick; three QtWebEngineProcess descendants remained alive in each
case. The view/profile is destroyed when selecting QML, but WebEngine process-wide
state is retained. The default executable has no WebEngine dynamic dependency;
the flagged executable already maps WebEngine while running QML before HTML has
been selected. These observations are recorded in `*-retention.json`.

**The prototype fails the combined budgets.** Software passes CPU, OpenGL fails
CPU, and both fail added RSS. This delivers measurements for the owner to decide
adoption; it does not change the MVP engine decision, define an HTML effect
format, or propose shipping WebEngine. No backend needed relaxed sandboxing or
special Chromium flags.

## Verification

- Default `bin/build`: exit 0; `/tmp/omaneon-night-11/default-build.log`.
- Default `bin/test`: exit 0; 625 passed, 0 failed, 0 skipped, plus packaging
  checks; `/tmp/omaneon-night-11/default-test.log`.
- Default `ldd build/omaneon | grep -i webengine`: no output;
  `/tmp/omaneon-night-11/default-webengine-links.txt` is empty.
- Flagged qmake/make: exit 0; `/tmp/omaneon-night-11/webengine-build.log` and
  `/tmp/omaneon-night-11/webengine-rebuild.log`.
- Measurement: `/tmp/omaneon-night-11/measurement.txt`; backend/case logs,
  `*-proc.json`, `*-first.png`, `*-second.png`, and `*-retention.json` in the same
  directory. PNGs are the daemon canvas delivered by `canvas.get`, after sampling
  follows the usual render path. Hardware testing was intentionally not performed.

## Appendix: raw final measurement output

```text
CPU = percent of one core; RSS = sum VmRSS (MiB), entire daemon process tree
Warmup 5s; measurement 5s; RSS sampled every 100ms; sandbox retained
software-default-rainbow: CPU=3.58% RSS_peak=112.85 MiB daemon_RSS=112.66 MiB processes=1 fps=30.00 elapsed=5.028s
software-flagged-rainbow: CPU=2.99% RSS_peak=136.93 MiB daemon_RSS=136.70 MiB processes=1 fps=30.00 elapsed=5.017s
software-html: CPU=3.58% RSS_peak=683.05 MiB daemon_RSS=284.73 MiB processes=5 fps=30.00 elapsed=5.032s
software-html after rainbow: WebEngine_mapped=True helpers=[1080256, 1080258, 1080255]
opengl-default-rainbow: CPU=4.38% RSS_peak=167.18 MiB daemon_RSS=166.96 MiB processes=1 fps=30.00 elapsed=5.019s
opengl-flagged-rainbow: CPU=4.58% RSS_peak=190.67 MiB daemon_RSS=190.47 MiB processes=1 fps=30.50 elapsed=5.022s
opengl-html: CPU=29.20% RSS_peak=758.65 MiB daemon_RSS=368.81 MiB processes=5 fps=30.00 elapsed=5.137s
opengl-html after rainbow: WebEngine_mapped=True helpers=[1080520, 1080517, 1080518]
Measurement complete.
```
