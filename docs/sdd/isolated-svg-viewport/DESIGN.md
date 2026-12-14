# Isolated SVG viewport in Viewer

`--experimental-isolated-svg` opts into isolated geometry, information
preview and canvas rendering for self-contained static SVGs. Viewer loads the
bounded source once and retains those bytes for subsequent viewport work.
A typed local-image resource rejection selects the existing filename-relative
path. Other resource rejections and runtime failures use document error
presentation. Clipboard rendering and grid thumbnails use their existing paths.

The canvas combines document orientation, fit or zoom, pan, viewport geometry
and display scale into the Images viewport request. It schedules an initial
fit as soon as the document is ready and waits for 16 ms of quiet after view
changes. It cancels superseded work and starts the latest pending view after
the active call returns from cleanup. The previous accepted frame is
reprojected while the next render is pending. Document changes clear it
immediately. Completions must match the current document and view revisions.
Hiding the canvas or shutting down cancels active work. A viewport cleanup
failure disables further viewport dispatch in the process.

Each opt-in document shares one lazily resolved runtime selection between its
information-preview and viewport workers. Before dispatch, the worker checks
the managed runtime's `current` file identity. A switch or rollback triggers
validation on that request. A failed validation surfaces the usual runtime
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
