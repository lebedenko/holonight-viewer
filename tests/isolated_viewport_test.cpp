// SPDX-License-Identifier: GPL-3.0-or-later
#include "../experiments/svg-viewport/fixtures.h"
#include "image_canvas.h"
#include "image_runtime.h"

#include <QElapsedTimer>
#include <QFile>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <gtest/gtest.h>

struct ViewportTestAccess {
  static bool currentFramePainted(const ImageCanvas& canvas) {
    return !canvas.viewport_frame_.isNull() && canvas.painted_viewport_revision_ == canvas.viewport_revision_;
  }
  static quint64 revision(const ImageCanvas& canvas) { return canvas.viewport_revision_; }
  static bool busy(const ImageCanvas& canvas) { return canvas.viewport_thread_ != nullptr; }
  static bool pending(const ImageCanvas& canvas) { return canvas.viewport_pending_; }
  static QImage frame(const ImageCanvas& canvas) { return canvas.viewport_frame_; }
};

namespace {
QUrl writeSvg(const QString& path, const QByteArray& bytes) {
  QFile file(path);
  if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size()) {
    ADD_FAILURE() << "Cannot write " << qPrintable(path);
    return {};
  }
  return QUrl::fromLocalFile(path);
}

QImage paintCanvas(ImageCanvas& canvas, QSize size, qreal scale) {
  QImage pixels(size, QImage::Format_ARGB32_Premultiplied);
  pixels.fill(Qt::transparent);
  QPainter painter(&pixels);
  painter.scale(scale, scale);
  canvas.paint(&painter);
  painter.end();
  return pixels;
}

QImage paintDirect(const ImageCanvas& canvas, QSvgRenderer& renderer, QSizeF documentSize, qreal scale) {
  ImageCanvas direct;
  direct.setSize(canvas.size());
  direct.setDisplayPixelRatio(scale);
  direct.setSvgSize(documentSize);
  direct.setSvgRenderer(&renderer);
  direct.setOrientation(canvas.orientation());
  if (!canvas.fitting()) {
    const auto anchor = direct.imageRect().center();
    direct.zoom(canvas.magnification() / direct.magnification(), anchor);
    direct.pan(canvas.imageRect().topLeft() - direct.imageRect().topLeft());
  }
  return paintCanvas(direct, ViewportTestAccess::frame(canvas).size(), scale);
}

void comparePixels(ImageCanvas& canvas, QSvgRenderer& renderer, QSizeF documentSize, qreal scale, const char* state) {
  const auto actual = paintCanvas(canvas, ViewportTestAccess::frame(canvas).size(), scale);
  const auto expected = paintDirect(canvas, renderer, documentSize, scale);
  int different = 0;
  QRect affected;
  for (int y = 0; y < actual.height(); ++y) {
    const auto* actualRow = reinterpret_cast<const QRgb*>(actual.constScanLine(y));
    const auto* expectedRow = reinterpret_cast<const QRgb*>(expected.constScanLine(y));
    for (int x = 0; x < actual.width(); ++x) {
      if (actualRow[x] != expectedRow[x]) {
        ++different;
        affected |= QRect(x, y, 1, 1);
      }
    }
  }
  EXPECT_EQ(different, 0) << state << " differed in " << affected.x() << "," << affected.y() << " " << affected.width()
                          << "x" << affected.height();
}

}  // namespace

TEST(IsolatedViewport, CurrentAndOlderRuntime) {
  ASSERT_TRUE(viewer_test::explicitRuntime);
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const auto url = writeSvg(directory.filePath("image.svg"), SvgViewportFixtures::fixtures()[0].bytes);
  const auto local = writeSvg(directory.filePath("linked.svg"),
                              R"(<svg width="20" height="20"><image width="10" height="10" href="pixel.png"/></svg>)");
  const auto remote =
      writeSvg(directory.filePath("remote.svg"),
               R"(<svg width="20" height="20"><image width="10" height="10" href="https://example.org/a.png"/></svg>)");
  QImage pixel(1, 1, QImage::Format_ARGB32);
  pixel.fill(Qt::red);
  ASSERT_TRUE(pixel.save(directory.filePath("pixel.png")));
  const std::atomic_bool cancelled{false};
  const auto direct = decodeImageWithRuntime(url, cancelled, {"/missing-runtime"});
  ASSERT_FALSE(direct.svg_data.isEmpty());
  EXPECT_FALSE(direct.svg_isolated);
  const auto unavailable = decodeImageWithRuntime(url, cancelled, {"/missing-runtime"}, true);
  EXPECT_EQ(unavailable.runtime, HolonightImages::RuntimeStatus::Unavailable);
  const auto isolated = decodeImageWithRuntime(url, cancelled, viewer_test::imageRuntime, true);
  ASSERT_EQ(isolated.runtime, HolonightImages::RuntimeStatus::Success) << qPrintable(isolated.error);
  EXPECT_TRUE(isolated.svg_isolated);
  EXPECT_EQ(isolated.svg_data, direct.svg_data);
  EXPECT_EQ(isolated.svg_size, direct.svg_size);
  EXPECT_EQ(isolated.svg_preview, direct.svg_preview.convertToFormat(isolated.svg_preview.format()));
  const auto linked = decodeImageWithRuntime(local, cancelled, viewer_test::imageRuntime, true);
  EXPECT_TRUE(linked.svg_local_images) << qPrintable(linked.error);
  EXPECT_FALSE(linked.svg_isolated);
  const auto rejected = decodeImageWithRuntime(remote, cancelled, viewer_test::imageRuntime, true);
  EXPECT_FALSE(rejected.error.isEmpty());
  EXPECT_TRUE(rejected.svg_data.isEmpty());
  if (const auto older = qEnvironmentVariable("VIEWER_OLDER_SVG_RUNTIME"); !older.isEmpty()) {
    ImageDocument document({older}, true);
    QQmlApplicationEngine engine;
    engine.setInitialProperties({{QStringLiteral("document"), QVariant::fromValue(&document)}});
    engine.loadFromModule("HolonightViewer", "Main");
    ASSERT_EQ(engine.rootObjects().size(), 1);
    const auto preview = decodeImageWithRuntime(url, cancelled, {older}, true);
    ASSERT_TRUE(preview.svg_isolated) << qPrintable(preview.error);
    document.open({url});
    ASSERT_TRUE(QTest::qWaitFor([&] { return document.state() == ImageDocument::Error; }, 5000));
    EXPECT_EQ(document.error(), HolonightFileBrowser::imageRuntimeError(HolonightImages::RuntimeStatus::Unavailable));
  }
}

TEST(IsolatedViewport, RealWindowAcceptance) {
  ASSERT_TRUE(viewer_test::explicitRuntime);
  ASSERT_EQ(qgetenv("QSG_RENDER_LOOP"), "basic");
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  ImageDocument document(viewer_test::imageRuntime, true);
  QQmlApplicationEngine engine;
  engine.setInitialProperties({{QStringLiteral("document"), QVariant::fromValue(&document)}});
  engine.loadFromModule("HolonightViewer", "Main");
  ASSERT_EQ(engine.rootObjects().size(), 1);
  auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
  ASSERT_NE(window, nullptr);
  auto* canvas = window->findChild<ImageCanvas*>("imageCanvas");
  ASSERT_NE(canvas, nullptr);
  window->resize(800, 560);
  ASSERT_TRUE(QTest::qWaitForWindowExposed(window));
  const auto scale = qEnvironmentVariable("QT_SCALE_FACTOR", "1").toDouble();
  ASSERT_NEAR(canvas->displayPixelRatio(), scale, 0.01);
  QElapsedTimer clock;
  bool measuring = false;
  qint64 swapped = -1;
  quint64 previousRevision = 0;
  QObject::connect(window, &QQuickWindow::frameSwapped, window, [&] {
    if (measuring && swapped < 0 && ViewportTestAccess::revision(*canvas) != previousRevision &&
        ViewportTestAccess::currentFramePainted(*canvas)) {
      swapped = clock.nsecsElapsed();
    }
  });
  const auto frame = [&](const auto& trigger) {
    swapped = -1;
    previousRevision = ViewportTestAccess::revision(*canvas);
    clock.start();
    measuring = true;
    trigger();
    const bool settled =
        QTest::qWaitFor([&] { return swapped >= 0 || document.state() == ImageDocument::Error; }, 5000);
    measuring = false;
    EXPECT_TRUE(settled);
    EXPECT_GE(swapped, 0) << qPrintable(document.error());
    return swapped / 1e6;
  };
  const auto fixtures = SvgViewportFixtures::fixtures();
  QUrl previous;
  for (const auto& fixture : fixtures) {
    SCOPED_TRACE(fixture.name.constData());
    const auto url = writeSvg(directory.filePath(QString::fromLatin1(fixture.name) + ".svg"), fixture.bytes);
    QSvgRenderer direct;
    direct.setOptions(QtSvg::DisableAnimations);
    ASSERT_TRUE(direct.load(fixture.bytes));
    std::array<std::vector<double>, 3> samples;
    for (int trial = 0; trial < 20; ++trial) {
      window->resize(800, 560);
      const auto open = frame([&] { document.open({url}); });
      ASSERT_GE(open, 0);
      samples[0].push_back(open);
      if (trial == 0) {
        comparePixels(*canvas, direct, document.svgSize(), scale, "fit pixels");
      }
      const auto zoom = frame([&] { canvas->zoom(100, canvas->imageRect().center()); });
      ASSERT_GE(zoom, 0);
      samples[1].push_back(zoom);
      const auto pan = frame([&] { canvas->pan({61, -37}); });
      ASSERT_GE(pan, 0);
      samples[2].push_back(pan);
      if (trial == 0) {
        comparePixels(*canvas, direct, document.svgSize(), scale, "panned 32x pixels");
        ASSERT_GE(frame([&] { document.transform(1); }), 0);
        comparePixels(*canvas, direct, document.svgSize(), scale, "rotated pixels");
        ASSERT_GE(frame([&] { window->resize(752, 520); }), 0);
        comparePixels(*canvas, direct, document.svgSize(), scale, "resized pixels");
      }
    }
    for (std::size_t i = 0; i < samples.size(); ++i) {
      auto& times = samples[i];
      std::ranges::sort(times);
      const auto p95 = times[18];
      const auto key = fixture.name + "_" + std::array{"open", "zoom", "pan"}[i] + "_p95_ms";
      RecordProperty(key.constData(), QString::number(p95, 'f', 2).toStdString());
      EXPECT_LE(p95, i == 0 ? 250 : 150) << key.constData();
    }
    if (!previous.isEmpty()) {
      canvas->zoom(1.25, canvas->imageRect().center());
      ASSERT_TRUE(QTest::qWaitFor([&] { return ViewportTestAccess::busy(*canvas); }, 5000));
      ASSERT_GE(frame([&] {
                  document.open({previous});
                  EXPECT_TRUE(ViewportTestAccess::frame(*canvas).isNull());
                }),
                0);
      EXPECT_EQ(document.localPath(), previous.toLocalFile());
    }
    previous = url;
  }
  canvas->zoom(1.25, canvas->imageRect().center());
  ASSERT_TRUE(QTest::qWaitFor([&] { return ViewportTestAccess::busy(*canvas); }, 5000));
  canvas->setVisible(false);
  EXPECT_FALSE(ViewportTestAccess::pending(*canvas));
  ASSERT_TRUE(QTest::qWaitFor([&] { return !ViewportTestAccess::busy(*canvas); }, 5000));
  ASSERT_GE(frame([&] { canvas->setVisible(true); }), 0);
  canvas->zoom(1.25, canvas->imageRect().center());
  ASSERT_TRUE(QTest::qWaitFor([&] { return ViewportTestAccess::busy(*canvas); }, 5000));
  window->close();
  document.shutdown();
  EXPECT_FALSE(ViewportTestAccess::pending(*canvas));
  EXPECT_TRUE(QTest::qWaitFor([&] { return !ViewportTestAccess::busy(*canvas); }, 5000));
}
