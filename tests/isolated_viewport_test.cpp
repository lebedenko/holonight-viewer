// SPDX-License-Identifier: GPL-3.0-or-later
#include "../experiments/svg-viewport/fixtures.h"
#include "image_canvas.h"
#include "image_runtime.h"

#include <QBuffer>
#include <QClipboard>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QMimeData>
#include <QProcess>
#include <QProcessEnvironment>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QSet>
#include <QSvgRenderer>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <gtest/gtest.h>
#include <sys/file.h>
#include <unistd.h>

struct ViewportTestAccess {
  static QTransform transform(const ImageCanvas& canvas) { return canvas.documentToCanvas(); }
  static bool currentFramePainted(const ImageCanvas& canvas) {
    return !canvas.viewport_frame_.isNull() && canvas.painted_viewport_revision_ == canvas.viewport_revision_;
  }
  static quint64 revision(const ImageCanvas& canvas) { return canvas.viewport_revision_; }
  static quint64 renderedRevision(const ImageCanvas& canvas) { return canvas.frame_revision_; }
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
  QImage pixels(ViewportTestAccess::frame(canvas).size(), QImage::Format_ARGB32_Premultiplied);
  pixels.fill(Qt::transparent);
  QPainter painter(&pixels);
  painter.scale(scale, scale);
  painter.setClipRect(canvas.boundingRect());
  painter.setRenderHint(QPainter::SmoothPixmapTransform, canvas.magnification() < 1);
  painter.setTransform(ViewportTestAccess::transform(canvas), true);
  renderer.render(&painter, QRectF({}, documentSize));
  return pixels;
}

void comparePixels(ImageCanvas& canvas, QSvgRenderer& renderer, QSizeF documentSize, qreal scale, const char* state) {
  const auto actual = paintCanvas(canvas, ViewportTestAccess::frame(canvas).size(), scale);
  const auto expected = paintDirect(canvas, renderer, documentSize, scale);
  int different = 0;
  QRect affected;
  for (int row = 0; row < actual.height(); ++row) {
    for (int column = 0; column < actual.width(); ++column) {
      if (actual.pixel(column, row) != expected.pixel(column, row)) {
        ++different;
        affected |= QRect(column, row, 1, 1);
      }
    }
  }
  EXPECT_EQ(different, 0) << state << " differed in " << affected.x() << "," << affected.y() << " " << affected.width()
                          << "x" << affected.height();
}

bool leased(const QString& directory) {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
  const auto descriptor = ::open(QFile::encodeName(directory).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (descriptor < 0) {
    ADD_FAILURE() << "Cannot open generation " << qPrintable(directory);
    return false;
  }
  const bool held = ::flock(descriptor, LOCK_EX | LOCK_NB) != 0 && errno == EWOULDBLOCK;
  ::close(descriptor);
  return held;
}

QSet<QByteArray> workerScopes() {
  QProcess process;
  process.start("systemctl",
                {"--user", "list-units", "--all", "--plain", "--no-legend", "--no-pager", "holonight-image*.scope"});
  if (!process.waitForFinished(5000) || process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
    ADD_FAILURE() << "Cannot list Images worker scopes: " << process.readAllStandardError().constData();
  }
  QSet<QByteArray> scopes;
  for (const auto& line : process.readAllStandardOutput().split('\n')) {
    if (!line.trimmed().isEmpty()) {
      scopes.insert(line.trimmed().split(' ').first());
    }
  }
  return scopes;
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
  const auto unavailable = decodeImageWithRuntime(url, cancelled, {.directory = "/missing-runtime"});
  EXPECT_FALSE(unavailable.svg_data);
  EXPECT_EQ(unavailable.runtime, HolonightImages::RuntimeStatus::Unavailable);
  ASSERT_TRUE(writeSvg(directory.filePath("manifest.json"), "{}").isLocalFile());
  const auto invalid = decodeImageWithRuntime(url, cancelled, {.directory = directory.path()});
  EXPECT_NE(invalid.runtime, HolonightImages::RuntimeStatus::Success);
  EXPECT_FALSE(invalid.svg_data);
  SvgRuntimeSelection currentRuntime(viewer_test::imageRuntime.directory);
  const auto isolated = decodeImageWithRuntime(url, cancelled, viewer_test::imageRuntime, &currentRuntime);
  ASSERT_EQ(isolated.runtime, HolonightImages::RuntimeStatus::Success) << qPrintable(isolated.error);
  const auto bytes = SvgViewportFixtures::fixtures()[0].bytes;
  const auto direct =
      HolonightImages::rasterizeSvg(bytes, {.bound = QSize(256, 256), .outputBytes = 256 * 256 * 4}, cancelled);
  ASSERT_TRUE(isolated.svg_data);
  EXPECT_TRUE(isolated.svg_data->resources.isEmpty());
  EXPECT_EQ(isolated.svg_data->bytes, bytes);
  EXPECT_EQ(isolated.svg_size, direct.inspection.facts.documentSize);
  EXPECT_EQ(isolated.svg_preview, direct.image.convertToFormat(isolated.svg_preview.format()));
  const auto linked = decodeImageWithRuntime(local, cancelled, viewer_test::imageRuntime, &currentRuntime);
  ASSERT_TRUE(linked.svg_data && linked.svg_data->resources.contains("pixel.png")) << qPrintable(linked.error);
  const auto rejected = decodeImageWithRuntime(remote, cancelled, viewer_test::imageRuntime, &currentRuntime);
  EXPECT_FALSE(rejected.error.isEmpty());
  EXPECT_FALSE(rejected.svg_data);
  if (const auto older = qEnvironmentVariable("VIEWER_OLDER_SVG_RUNTIME"); !older.isEmpty()) {
    ImageDocument document({.directory = older});
    QQmlApplicationEngine engine;
    engine.setInitialProperties({{QStringLiteral("document"), QVariant::fromValue(&document)}});
    engine.loadFromModule("HolonightViewer", "Main");
    ASSERT_EQ(engine.rootObjects().size(), 1);
    SvgRuntimeSelection olderRuntime(older);
    const auto incompatible = decodeImageWithRuntime(local, cancelled, {.directory = older}, &olderRuntime);
    EXPECT_EQ(incompatible.runtime, HolonightImages::RuntimeStatus::Unavailable);
    EXPECT_FALSE(incompatible.svg_data);
    const auto preview = decodeImageWithRuntime(url, cancelled, {.directory = older}, &olderRuntime);
    ASSERT_FALSE(preview.svg_preview.isNull()) << qPrintable(preview.error);
    document.open({url});
    ASSERT_TRUE(QTest::qWaitFor([&] { return document.state() == ImageDocument::Error; }, 5000));
    EXPECT_EQ(document.error(), HolonightFileBrowser::imageRuntimeError(HolonightImages::RuntimeStatus::Unavailable));
  }
}

namespace {
void prepareLinkedFixtures(const QTemporaryDir& directory, auto& fixtures) {
  for (int i = 0; i < 8; ++i) {
    QImage tile(512, 256, QImage::Format_ARGB32);
    tile.fill(QColor(20 * i, 100, 230, 180));
    QPainter painter(&tile);
    painter.fillRect(150, 40, 210, 150, QColor(235, 30, 70, 190));
    painter.end();
    ASSERT_TRUE(tile.save(directory.filePath(QString("tile%1.png").arg(i))));
  }
  for (int i = 0; i < 3; ++i) {
    QByteArray xml = "<svg xmlns='http://www.w3.org/2000/svg' width='631.5' height='397.25'>";
    for (int tileIndex = 0; tileIndex < (i == 0 ? 1 : 8); ++tileIndex) {
      xml += "<image width='600' height='300' x='" + QByteArray::number(tileIndex * 4) + "' y='40' href='tile" +
             QByteArray::number(i == 2 ? tileIndex : 0) + ".png'/>";
    }
    fixtures.at(i) = {
        .name = std::array{"simple", "repeated", "multi"}.at(i),
        .bytes = xml + "</svg>",
    };
  }
}

void recordTimings(std::array<std::vector<double>, 4>& samples, const SvgViewportFixtures::Fixture& fixture,
                   bool linked) {
  for (std::size_t i = 0; i < samples.size(); ++i) {
    auto& times = samples.at(i);
    if (times.empty()) {
      continue;
    }
    std::ranges::sort(times);
    const auto p95 = times[18];
    const auto key = fixture.name + "_" + std::array{"open", "zoom", "pan", "copy"}.at(i) + "_p95_ms";
    auto medianKey = key;
    medianKey.replace("p95", "median");
    testing::Test::RecordProperty(medianKey.constData(),
                                  QString::number((times[9] + times[10]) / 2, 'f', 2).toStdString());
    testing::Test::RecordProperty(key.constData(), QString::number(p95, 'f', 2).toStdString());
    if (!linked) {
      EXPECT_LE(p95, i == 0 ? 250 : 150) << key.constData();
    }
  }
}

void measureClipboardCopy(ImageDocument& document, std::vector<double>& samples) {
  QGuiApplication::clipboard()->clear();
  QElapsedTimer copy;
  copy.start();
  document.copyImage();
  ASSERT_TRUE(QTest::qWaitFor([&] { return !document.clipboard()->busy(); }));
  samples.push_back(static_cast<double>(copy.nsecsElapsed()) / 1e6);
  ASSERT_TRUE(QGuiApplication::clipboard()->mimeData()->hasFormat("image/png"));
}

void checkTransformedFrames(ImageCanvas* canvas, QSvgRenderer& direct, ImageDocument& document, double scale,
                            const auto& frame, QQuickWindow* window) {
  comparePixels(*canvas, direct, document.svgSize(), scale, "panned 32x pixels");
  ASSERT_GE(frame([&] { document.transform(1); }), 0);
  comparePixels(*canvas, direct, document.svgSize(), scale, "rotated pixels");
  ASSERT_GE(frame([&] { window->resize(752, 520); }), 0);
  comparePixels(*canvas, direct, document.svgSize(), scale, "resized pixels");
}

void windowAcceptance(bool linked) {
  ASSERT_TRUE(viewer_test::explicitRuntime);
  ASSERT_EQ(qgetenv("QSG_RENDER_LOOP"), "basic");
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  ImageDocument document(viewer_test::imageRuntime);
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
    return static_cast<double>(swapped) / 1e6;
  };
  auto fixtures = SvgViewportFixtures::fixtures();
  if (linked) {
    ASSERT_NO_FATAL_FAILURE(prepareLinkedFixtures(directory, fixtures));
  }
  QUrl previous;
  for (const auto& fixture : fixtures) {
    SCOPED_TRACE(fixture.name.constData());
    const auto url = writeSvg(directory.filePath(QString::fromLatin1(fixture.name) + ".svg"), fixture.bytes);
    QSvgRenderer direct;
    direct.setOptions(QtSvg::DisableAnimations);
    ASSERT_TRUE(direct.load(url.toLocalFile()));
    std::array<std::vector<double>, 4> samples;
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
      if (trial == 0) {
        comparePixels(*canvas, direct, document.svgSize(), scale, "32x pixels");
      }
      const auto pan = frame([&] { canvas->pan({61, -37}); });
      ASSERT_GE(pan, 0);
      samples[2].push_back(pan);
      if (linked) {
        ASSERT_NO_FATAL_FAILURE(measureClipboardCopy(document, samples[3]));
      }
      if (trial == 0) {
        ASSERT_NO_FATAL_FAILURE(checkTransformedFrames(canvas, direct, document, scale, frame, window));
      }
    }
    if (previous.isEmpty()) {
      testing::Test::RecordProperty("first_open_ms", QString::number(samples[0].front(), 'f', 2).toStdString());
    }
    recordTimings(samples, fixture, linked);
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

}  // namespace
TEST(IsolatedViewport, RealWindowAcceptance) { windowAcceptance(false); }
TEST(IsolatedViewport, LinkedWindowAcceptance) { windowAcceptance(true); }

TEST(IsolatedViewport, RefreshesProtectedGenerationBetweenRequests) {
  using namespace HolonightImages;
  const auto bundle = qEnvironmentVariable("VIEWER_SVG_GENERATION_TEST_BUNDLE");
  ASSERT_FALSE(bundle.isEmpty())
      << "Set VIEWER_SVG_GENERATION_TEST_BUNDLE to a standalone native bundle and configure sudo -A.";
  ASSERT_EQ(qgetenv("QSG_RENDER_LOOP"), "basic");

  struct Fixture {
    QProcess process;

    Fixture() = default;
    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;
    Fixture(Fixture&&) = delete;
    Fixture& operator=(Fixture&&) = delete;
    ~Fixture() {
      process.closeWriteChannel();
      if (process.state() != QProcess::NotRunning) {
        EXPECT_TRUE(process.waitForFinished(5000));
      }
    }
    QByteArray line() {
      while (!process.canReadLine() && process.waitForReadyRead(30000)) {
      }
      return process.readLine().trimmed();
    }
    bool command(const QByteArray& action) {
      return process.write(action + '\n') == action.size() + 1 && process.waitForBytesWritten(5000) && line() == "ok";
    }
  } fixture;

  // The askpass dialog needs the desktop even when the test window is offscreen.
  auto environment = QProcessEnvironment::systemEnvironment();
  environment.remove("QT_QPA_PLATFORM");
  fixture.process.setProcessEnvironment(environment);
  fixture.process.setProcessChannelMode(QProcess::ForwardedErrorChannel);
  fixture.process.start("sudo", {"-A", "python3", VIEWER_SVG_GENERATION_STAGER, bundle});
  ASSERT_TRUE(fixture.process.waitForStarted());
  const auto managed = QFile::decodeName(fixture.line());
  const auto first = QFile::decodeName(fixture.line());
  const auto second = QFile::decodeName(fixture.line());
  ASSERT_FALSE(managed.isEmpty());
  ASSERT_FALSE(first.isEmpty());
  ASSERT_FALSE(second.isEmpty());

  const auto scopesBefore = workerScopes();

  {
    SvgRuntimeSelection selection(managed);
    QString diagnostic;
    auto active = selection.client(diagnostic);
    ASSERT_TRUE(active) << qPrintable(diagnostic);
    EXPECT_TRUE(leased(first));
    EXPECT_FALSE(leased(second));
    auto unchanged = selection.client(diagnostic);
    ASSERT_TRUE(unchanged);
    // A second validation would open another directory descriptor for the same generation.
    const QDir descriptors("/proc/self/fd");
    int firstDescriptors = 0;
    for (const auto& descriptor : descriptors.entryList(QDir::AllEntries | QDir::NoDotAndDotDot)) {
      firstDescriptors += QFile::symLinkTarget(descriptors.filePath(descriptor)) == first ? 1 : 0;
    }
    EXPECT_EQ(firstDescriptors, 1);
    unchanged.reset();

    QBuffer source;
    source.setData(SvgViewportFixtures::fixtures()[0].bytes);
    ASSERT_TRUE(source.open(QIODevice::ReadOnly));
    bool switched = false;
    const auto result = active->svgSourceTransaction(source, 1024 * 1024, 1024 * 1024, std::atomic_bool{false},
                                                     [&](const SvgInspection&) -> std::optional<QSize> {
                                                       switched = fixture.command("second");
                                                       EXPECT_TRUE(switched);
                                                       const auto next = selection.client(diagnostic);
                                                       EXPECT_TRUE(next) << qPrintable(diagnostic);
                                                       EXPECT_TRUE(leased(first));
                                                       EXPECT_TRUE(leased(second));
                                                       return QSize(32, 32);
                                                     });
    ASSERT_TRUE(switched);
    ASSERT_EQ(result.runtime, RuntimeStatus::Success) << qPrintable(result.diagnostic);
    ASSERT_FALSE(result.result->image.isNull());
    active.reset();
    EXPECT_FALSE(leased(first));

    ASSERT_TRUE(fixture.command("first"));
    ASSERT_TRUE(selection.client(diagnostic)) << qPrintable(diagnostic);
    EXPECT_TRUE(leased(first));
    EXPECT_FALSE(leased(second));

    ASSERT_TRUE(fixture.command("hide-second"));
    ASSERT_TRUE(fixture.command("second"));
    EXPECT_FALSE(selection.client(diagnostic));
    EXPECT_FALSE(diagnostic.isEmpty());
    EXPECT_FALSE(leased(first));

    // Repair the generation without replacing the selector. The next request must retry validation.
    ASSERT_TRUE(fixture.command("restore-second"));
    ASSERT_TRUE(selection.client(diagnostic)) << qPrintable(diagnostic);
    EXPECT_TRUE(leased(second));
  }
  EXPECT_FALSE(leased(second));

  ASSERT_TRUE(fixture.command("first"));
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const auto bytes = SvgViewportFixtures::fixtures()[0].bytes;
  const auto url = writeSvg(directory.filePath("image.svg"), bytes);
  ASSERT_TRUE(url.isLocalFile());
  QSvgRenderer direct;
  direct.setOptions(QtSvg::DisableAnimations);
  ASSERT_TRUE(direct.load(bytes));

  {
    ImageDocument document({.directory = managed});
    QObject::connect(qGuiApp, &QGuiApplication::lastWindowClosed, &document, &ImageDocument::shutdown);
    quint64 swappedRevision = 0;
    QQmlApplicationEngine engine;
    engine.setInitialProperties({{QStringLiteral("document"), QVariant::fromValue(&document)}});
    engine.loadFromModule("HolonightViewer", "Main");
    ASSERT_EQ(engine.rootObjects().size(), 1);
    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    ASSERT_NE(window, nullptr);
    auto* canvas = window->findChild<ImageCanvas*>("imageCanvas");
    ASSERT_NE(canvas, nullptr);
    auto* feedback = window->findChild<QQuickItem*>("documentFeedback");
    ASSERT_NE(feedback, nullptr);
    window->resize(800, 560);
    ASSERT_TRUE(QTest::qWaitForWindowExposed(window));

    QObject::connect(window, &QQuickWindow::frameSwapped, window, [&] {
      if (ViewportTestAccess::currentFramePainted(*canvas)) {
        swappedRevision = ViewportTestAccess::revision(*canvas);
      }
    });
    const auto checkFrame = [&](const auto& trigger, const char* state) {
      SCOPED_TRACE(state);
      const auto before = ViewportTestAccess::revision(*canvas);
      trigger();
      const auto settled = [&] {
        return document.state() == ImageDocument::Ready && swappedRevision > before &&
               swappedRevision == ViewportTestAccess::revision(*canvas) &&
               ViewportTestAccess::currentFramePainted(*canvas) && !ViewportTestAccess::busy(*canvas) &&
               !ViewportTestAccess::pending(*canvas);
      };
      if (!QTest::qWaitFor([&] { return settled() || document.state() == ImageDocument::Error; }, 5000) || !settled()) {
        ADD_FAILURE() << "No settled frame: " << qPrintable(document.error());
        return false;
      }
      comparePixels(*canvas, direct, document.svgSize(), canvas->displayPixelRatio(), state);
      return true;
    };
    const auto open = [&] { document.open({url}); };
    const auto zoom = [&] { canvas->zoom(2, canvas->imageRect().center()); };

    ASSERT_TRUE(checkFrame(open, "initial open on A"));
    EXPECT_TRUE(leased(first));
    EXPECT_FALSE(leased(second));

    ASSERT_TRUE(fixture.command("second"));
    EXPECT_TRUE(leased(first));
    EXPECT_FALSE(leased(second));
    auto* clipboard = QGuiApplication::clipboard();
    clipboard->setText("previous");
    document.copyImage();
    ASSERT_TRUE(QTest::qWaitFor([&] { return !document.clipboard()->busy(); }));
    EXPECT_TRUE(clipboard->mimeData()->hasFormat("image/png"));
    EXPECT_FALSE(leased(first));
    EXPECT_TRUE(leased(second));

    ASSERT_TRUE(fixture.command("first"));
    ASSERT_TRUE(checkFrame(open, "reopen on A"));
    ASSERT_TRUE(fixture.command("second"));
    ASSERT_TRUE(checkFrame(zoom, "viewport on B"));
    EXPECT_FALSE(leased(first));
    EXPECT_TRUE(leased(second));

    ASSERT_TRUE(fixture.command("first"));
    ASSERT_TRUE(checkFrame(open, "rollback open on A"));
    ASSERT_TRUE(checkFrame(zoom, "rollback viewport on A"));
    EXPECT_TRUE(leased(first));
    EXPECT_FALSE(leased(second));

    ASSERT_TRUE(fixture.command("hide-second"));
    ASSERT_TRUE(fixture.command("second"));
    clipboard->setText("previous");
    document.copyImage();
    ASSERT_TRUE(QTest::qWaitFor([&] { return !document.clipboard()->busy(); }));
    EXPECT_EQ(clipboard->text(), "previous");
    EXPECT_TRUE(document.clipboard()->feedback().startsWith("Could not prepare"));
    EXPECT_EQ(document.state(), ImageDocument::Ready);
    const auto renderedBeforeFailure = ViewportTestAccess::renderedRevision(*canvas);
    zoom();
    ASSERT_TRUE(QTest::qWaitFor([&] { return document.state() == ImageDocument::Error; }, 5000));
    const auto error = HolonightFileBrowser::imageRuntimeError(RuntimeStatus::Unavailable);
    EXPECT_EQ(document.error(), error);
    EXPECT_TRUE(feedback->isVisible());
    EXPECT_EQ(feedback->property("rawText").toString(), error);
    EXPECT_EQ(ViewportTestAccess::renderedRevision(*canvas), renderedBeforeFailure);
    EXPECT_TRUE(ViewportTestAccess::frame(*canvas).isNull());
    EXPECT_FALSE(leased(first));

    ASSERT_TRUE(fixture.command("restore-second"));
    ASSERT_TRUE(checkFrame(open, "repaired open on B"));
    EXPECT_FALSE(feedback->isVisible());
    EXPECT_TRUE(leased(second));

    QImage tile(8, 4, QImage::Format_ARGB32);
    tile.fill(Qt::cyan);
    ASSERT_TRUE(tile.save(directory.filePath("linked.png")));
    const auto linked = writeSvg(directory.filePath("linked.svg"),
                                 "<svg width='8' height='4'><image width='8' height='4' href='linked.png'/></svg>");
    ASSERT_TRUE(direct.load(linked.toLocalFile()));
    ASSERT_TRUE(checkFrame([&] { document.open({linked}); }, "linked open on B"));
    ASSERT_TRUE(QFile::remove(directory.filePath("linked.png")));
    ASSERT_TRUE(fixture.command("first"));
    clipboard->setText("previous");
    document.copyImage();
    ASSERT_TRUE(checkFrame(zoom, "linked rollback while copying"));
    ASSERT_TRUE(QTest::qWaitFor([&] { return !document.clipboard()->busy(); }));
    EXPECT_EQ(QImage::fromData(clipboard->mimeData()->data("image/png"), "PNG").pixelColor(4, 2), QColor(Qt::cyan));
    EXPECT_TRUE(leased(first));
    EXPECT_FALSE(leased(second));
    EXPECT_TRUE(window->close());
  }

  EXPECT_FALSE(leased(first));
  EXPECT_FALSE(leased(second));
  EXPECT_TRUE((workerScopes() - scopesBefore).isEmpty());
}

TEST(IsolatedHost, LinkedSvgRetainsPixelsUntilExplicitReload) {
  QTemporaryDir dir;
  const auto path = dir.filePath("retained.png");
  QImage tile(8, 4, QImage::Format_ARGB32);
  tile.fill(Qt::red);
  ASSERT_TRUE(tile.save(path));
  const auto url = writeSvg(
      dir.filePath("retained.svg"),
      "<svg width='8.5' height='4.25' viewBox='0 0 8 4'><image href='retained.png' width='8' height='4'/></svg>");
  ImageDocument document(viewer_test::imageRuntime);
  ImageCanvas canvas;
  canvas.setSize({200, 100});
  canvas.setViewportDocument(&document);
  const auto settled = [&] {
    return QTest::qWaitFor([&] {
      return document.state() == ImageDocument::Ready && !ViewportTestAccess::frame(canvas).isNull() &&
             ViewportTestAccess::renderedRevision(canvas) == ViewportTestAccess::revision(canvas);
    });
  };
  document.tryOpenPastedPath(url);
  ASSERT_TRUE(settled()) << qPrintable(document.error());
  ASSERT_EQ(document.svgSize(), QSizeF(8.5, 4.25));
  const auto fittedRevision = ViewportTestAccess::revision(canvas);
  canvas.pan({20, 10});
  EXPECT_EQ(ViewportTestAccess::revision(canvas), fittedRevision);
  const auto first = document.isolatedSvg();
  const auto preview = document.previewImage();
  ASSERT_EQ(preview.pixelColor(128, 64), QColor(Qt::red));
  tile.fill(Qt::blue);
  ASSERT_TRUE(tile.save(path));
  canvas.zoom(2, canvas.imageRect().center());
  ASSERT_TRUE(settled());
  EXPECT_EQ(ViewportTestAccess::frame(canvas).pixelColor(100, 50), QColor(Qt::red));
  EXPECT_EQ(document.previewImage(), preview);
  document.refresh();
  EXPECT_TRUE(ViewportTestAccess::frame(canvas).isNull());
  ASSERT_TRUE(settled());
  EXPECT_NE(first, document.isolatedSvg());
  EXPECT_EQ(first->bytes, document.isolatedSvg()->bytes);
  EXPECT_EQ(ViewportTestAccess::frame(canvas).pixelColor(100, 50), QColor(Qt::blue));
  ASSERT_TRUE(QFile::remove(path));
  ASSERT_TRUE(QFile::remove(url.toLocalFile()));
  canvas.setOrientation(1);
  ASSERT_TRUE(settled());
  EXPECT_EQ(ViewportTestAccess::frame(canvas).pixelColor(100, 50), QColor(Qt::blue));
  document.refresh();
  ASSERT_TRUE(QTest::qWaitFor([&] { return document.state() == ImageDocument::Error; }));
  EXPECT_FALSE(document.isolatedSvg());
  EXPECT_TRUE(document.previewImage().isNull());
  EXPECT_TRUE(ViewportTestAccess::frame(canvas).isNull());
}

TEST(IsolatedHost, LinkedSvgFormatsAndRejections) {
  QTemporaryDir dir;
  for (const auto* name : {
           "sample.jpg",
           "sample.bmp",
           "sample.png",
           "extended.webp",
           "compact.webp",
           "sample.gif",
           "sample.tif",
           "missing.png",
       }) {
    SCOPED_TRACE(name);
    if (QByteArray(name) != "missing.png") {
      ASSERT_TRUE(QFile::copy(QStringLiteral(RELEASE_FIXTURE_DIR) + "/" + name, dir.filePath(name)));
    }
    const auto url =
        writeSvg(dir.filePath("linked.svg"),
                 QByteArray("<svg width='12' height='6'><image width='12' height='6' href='") + name + "'/></svg>");
    const auto decoded = viewer_test::decode(url, false);
    const bool supported = QStringList{"sample.jpg", "sample.bmp", "sample.png", "extended.webp"}.contains(name);
    EXPECT_EQ(bool(decoded.svg_data), supported) << qPrintable(decoded.error);
    EXPECT_EQ(!decoded.svg_preview.isNull(), supported);
  }
  for (const auto* markup :
       {"<image href='https://example.org/a.png'/>", "<image href='../sample.png'/>", "<text>live</text>"}) {
    const auto url = writeSvg(dir.filePath("mixed.svg"),
                              QByteArray("<svg width='12' height='6'><image href='sample.png'/>") + markup + "</svg>");
    const auto decoded = viewer_test::decode(url, false);
    EXPECT_FALSE(decoded.svg_data);
    EXPECT_TRUE(decoded.svg_preview.isNull());
  }
}
