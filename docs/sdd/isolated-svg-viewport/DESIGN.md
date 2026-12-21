# Isolated SVG viewport in Viewer

Viewer isolates geometry, information previews, canvas rendering and copying
for every self-contained SVG, including pasted paths. The old hidden
`--experimental-isolated-svg` flag is inert. Both default and explicit
`--image-runtime` construction use the same selection path. Viewer captures
at most 10 MiB once per load, retains fractional dimensions and renders
static markup only. The preview fits 256 × 256 pixels. Viewport output is
limited to 16,384 physical pixels per axis and 256 MiB.

Images validates SVG protocol 2 and `svgViewport: 1` on viewport requests.
Older bundles can finish a preview before failing the viewport request.
Missing, invalid or incompatible runtimes never select a direct renderer.
Other operations remain available when their own requirements are met.
A typed local-image resource rejection selects the existing filename-relative
path. Other resource rejections and runtime failures use document error
presentation. Grid thumbnails use their existing path.

Copy Image captures the document bytes, intrinsic size, orientation and shared
runtime selection. The clipboard worker acquires the current generation and
uses the Images SVG rasterizer independently of the viewport. Intrinsic
dimensions are rounded to positive pixels and scaled down as needed to fit
32,768 pixels per side, 64 million pixels and 256 MiB before orientation. Shutdown
signals cancellation. Failure leaves the clipboard intact without a local retry.

The canvas combines document orientation, fit or zoom, pan, viewport geometry
and display scale into the Images viewport request. It schedules an initial
fit as soon as the document is ready and waits for 16 ms of quiet after view
changes. It cancels superseded work and starts the latest pending view after
the active call returns from cleanup. The previous accepted frame is
reprojected while the next render is pending. Document changes clear it
immediately. Completions must match the current document and view revisions.
Hiding the canvas or shutting down cancels active work. A viewport cleanup
failure disables further viewport dispatch in the process.

Each document shares one lazily resolved runtime selection between its
information-preview, viewport and clipboard workers. Before dispatch, the worker checks
the managed runtime's `current` file identity. A switch or rollback triggers
validation on that request. A failed validation surfaces a copy or runtime
error and leaves the next request free to retry. Each request uses one sandbox
worker and holds its own generation lease through verified cleanup. Standalone
bundles continue to be verified for each request and are eligible when both
managed layout markers are absent. An idle Viewer can hold a retired generation
until its next isolated SVG request or until the document is destroyed. The
installer can prune the generation once its last lease is released.

The protected-generation regression is in the manual lane and is a required
local acceptance step. Run it as the desktop user with access to the systemd
user session, with `sudo -A` configured for the disposable root-owned fixture
under `/run`. Set `bundle` to the absolute path of a staged, standalone,
host-native Images runtime and `viewer_smoke` to the native build's
`tests/viewer-smoke` executable.

```sh
QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software QSG_RENDER_LOOP=basic \
  VIEWER_SVG_GENERATION_TEST_BUNDLE="$bundle" "$viewer_smoke" \
  --image-runtime "$bundle" \
  --gtest_filter=IsolatedViewport.RefreshesProtectedGenerationBetweenRequests
```

Require one passing test with zero skips. The local run passed the in-flight
generation switch and the switch and rollback in one Viewer window. Settled
pixels matched the reference. An unavailable selection showed the runtime
error without publishing a new viewport frame, and reopening the SVG after
restoring the generation recovered with the same selector. Closing the window
and destroying the document released the lease and left no new worker scopes.

The window acceptance test times file open, zoom and pan through a frame swap
carrying settled pixels and records the first open separately. It checks pixel parity at fit, panned 32×, rotation and
resize using the qualified fixtures. The umbrella initiative records the
performance gates, bundle compatibility and manual Wayland results.

## Default rendering qualification

The local native build passed formatting, QML imports, type checks and lint.
All 28 focused regressions passed. The CLI accepted the hidden compatibility
option and opened SVGs without it. A standalone CLI repeat missed the
corrupt PNG diagnostic within the one-second observation window. The
protected runtime CLI run passed. Both staged and relocated probes verified
the isolated preview, painted canvas and intrinsic clipboard PNG.

Portable CTest passed 23 of 24 entries. The smoke entry passed 209 cases
and reproduced only the three known thumbnail outline failures in
`ThumbnailCell.BrokenGlyphReplacesTheThumbnailOnError`,
`ThumbnailCell.SelectionTintsBehindTheThumbnailAndDrawsTheRing` and
`ThumbnailGrid.RingMarksOnlyTheSelectedCellAfterNavigation`.

The staged and installed protected native runtimes each passed all 188
host tests with zero skips. The protected generation regression passed
switching, rollback, recovery, concurrent clipboard work and lease cleanup.
The current versus older bundle checks passed. No new Images worker scopes
remained.

The offscreen Qt Quick window matrix ran 20 trials per fixture and scale.
The installed runtime passed all 18 latency gates and 24 pixel comparisons.
The first staged 1× run exceeded the latency limits during high host load
(one-minute load average 25). After load subsided, a full staged rerun
passed all 24 pixel comparisons and all 18 p95 gates with unchanged limits
of 250 ms for opening and 150 ms each for settled zoom and pan.

| Staged scale | Fixture | Open p95 (ms) | Zoom p95 (ms) | Pan p95 (ms) |
| --- | --- | ---: | ---: | ---: |
| 1× | Fractional | 186.34 | 109.57 | 115.48 |
| 1× | Embedded | 188.48 | 130.00 | 124.51 |
| 1× | Complex | 133.08 | 84.82 | 92.81 |
| 1.6× | Fractional | 111.03 | 85.25 | 84.30 |
| 1.6× | Embedded | 148.19 | 112.23 | 111.83 |
| 1.6× | Complex | 218.63 | 123.92 | 132.23 |
