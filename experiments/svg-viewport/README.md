# Viewer SVG viewport lab

The harness drives Viewer’s `ImageCanvas` and its `ViewGeometry` and compares
direct canvas painting, installed Images whole-document rasterization, and the
private Images viewport command. The generated fixtures declare their intrinsic
geometry. The isolated paths use that geometry to drive the canvas without
loading an SVG renderer in the Viewer process.

The scheduler owns one active render and one replaceable pending view. A newer
view cancels the active request. It can start after the active call returns from
cleanup. The lab checks both document and view revisions before presenting a
frame and clears the surface on document changes. A cleanup failure discards the
pending request and surfaces the runtime error. Ordinary cancellation is silent.

The correctness run compares raw device pixels independently of timed
presentation. The timing run supplies the resulting images to a common Qt Quick
software surface and records its first frame swap. See the
[umbrella design note](../../../docs/initiatives/viewer-isolated-svg-viewport.md)
for commands, measurement scope and the decision.
