#include "image_document.h"

#include "fake_frame_source.h"
#include "frame_source.h"
#include "gif_fixture.h"
#include "image_canvas.h"
#include "image_loader_test_access.h"
#include "image_runtime.h"
#include "manual_playback_clock.h"
#include "pasted_path_p.h"
#include "viewer_controller.h"

#include <QBuffer>
#include <QClipboard>
#include <QCryptographicHash>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImageReader>
#include <QPainter>
#include <QScopeGuard>
#include <QSemaphore>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QTransform>

#include <HolonightFileBrowser/preview/image_limits.h>
#include <algorithm>
#include <atomic>
#include <gtest/gtest.h>

struct ImageDocumentTestAccess {
  static bool busy(const ImageDocument& document) { return document.loader_.busy(); }
  static std::pair<qint64, qint64> cacheBudget(ImageDocument& document) {
    return ImageLoaderTestAccess::cacheBudget(document.loader_);
  }
};

namespace {
QString fixturePath(const QString& name) {
  QDir().mkpath(QStringLiteral(VIEWER_FIXTURE_DIR));
  return QStringLiteral(VIEWER_FIXTURE_DIR) + '/' + name;
}
QUrl writeFixture(const QString& name, const QByteArray& bytes) {
  QFile file(fixturePath(name));
  if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size()) {
    return {};
  }
  return QUrl::fromLocalFile(file.fileName());
}
QByteArray encodedImage(const char* format) {
  QImage image(40, 20, QImage::Format_ARGB32);
  image.fill(QColor(255, 0, 0, 128));
  for (int row = 0; row < image.height(); ++row) {
    for (int column = 20; column < image.width(); ++column) {
      image.setPixelColor(column, row, row < 10 ? Qt::green : Qt::blue);
    }
  }
  QByteArray bytes;
  QBuffer buffer(&bytes);
  buffer.open(QIODevice::WriteOnly);
  if (!image.save(&buffer, format)) {
    return {};
  }
  return bytes;
}
bool settled(ImageDocument& document) {
  return QTest::qWaitFor([&document] { return document.state() != ImageDocument::Loading; });
}
DecodeResult solidResult() {
  QImage image(4, 2, QImage::Format_ARGB32_Premultiplied);
  image.fill(Qt::red);
  return {.image = image, .error = {}, .information = {}, .svg_data = {}};
}
}  // namespace

TEST(Document, FormatsAlphaPathsAndRecovery) {
  ImageDocument document{viewer_test::imageRuntime};
  ASSERT_TRUE(QImageReader::supportedImageFormats().contains("png"));
  ASSERT_TRUE(QImageReader::supportedImageFormats().contains("jpeg"));
  EXPECT_EQ(QImageReader::allocationLimit(), 256);
  for (const auto* format : {"PNG", "JPEG"}) {
    const auto bytes = encodedImage(format);
    ASSERT_FALSE(bytes.isEmpty());
    const auto url = writeFixture(QString::fromUtf8("зображення space.") + format, bytes);
    ASSERT_TRUE(url.isValid());
    document.open({url});
    EXPECT_EQ(document.state(), ImageDocument::Loading);
    ASSERT_TRUE(settled(document));
    ASSERT_EQ(document.state(), ImageDocument::Ready) << document.error().toStdString();
    EXPECT_EQ(document.image().size(), QSize(40, 20));
    EXPECT_EQ(document.image().devicePixelRatio(), 1);
    if (QByteArray(format) == "PNG") {
      EXPECT_EQ(document.image().pixelColor(0, 0).alpha(), 128);
    }
    QFile original(url.toLocalFile());
    ASSERT_TRUE(original.open(QIODevice::ReadOnly));
    EXPECT_EQ(original.readAll(), bytes);
  }
  document.open({writeFixture("extensionless", encodedImage("PNG"))});
  ASSERT_TRUE(settled(document));
  EXPECT_EQ(document.state(), ImageDocument::Ready);
  const QList<QUrl> failures{
      QUrl::fromLocalFile(fixturePath("missing.png")), QUrl::fromLocalFile(QStringLiteral(VIEWER_FIXTURE_DIR)),
      writeFixture("unsupported.txt", "not an image"), writeFixture("corrupt.png", encodedImage("PNG").left(45)),
      QUrl("https://example.org/image.png"),
  };
  for (const auto& url : failures) {
    document.open({url});
    ASSERT_TRUE(settled(document));
    EXPECT_EQ(document.state(), ImageDocument::Error);
    EXPECT_FALSE(document.error().isEmpty());
    EXPECT_TRUE(document.image().isNull());
  }
  document.open({});
  EXPECT_EQ(document.state(), ImageDocument::Error);
  document.open({failures.first(), failures.last()});
  EXPECT_EQ(document.state(), ImageDocument::Error);
  document.open({writeFixture("recovered.png", encodedImage("PNG"))});
  ASSERT_TRUE(settled(document));
  EXPECT_EQ(document.state(), ImageDocument::Ready);
}

TEST(Document, Orientation) {
  ImageDocument policy{viewer_test::imageRuntime};
  const auto jpeg = encodedImage("JPEG");
  ASSERT_FALSE(jpeg.isEmpty());
  const auto base = QImage::fromData(jpeg);
  const std::atomic_bool cancel{false};
  for (int orientation = 1; orientation <= 8; ++orientation) {
    auto exif = QByteArray::fromHex("ffe1002245786966000049492a0008000000010012010300010000000100000000000000");
    exif[28] = static_cast<char>(orientation);
    const auto url =
        writeFixture(QStringLiteral("orientation-%1.jpg").arg(orientation), jpeg.left(2) + exif + jpeg.mid(2));
    const auto result = viewer_test::decode(url, cancel);
    ASSERT_FALSE(result.image.isNull()) << result.error.toStdString();
    EXPECT_EQ(result.information.decoded_size, result.image.size());
    EXPECT_EQ(result.information.format, "JPEG");
    for (int temporary = 0; temporary < 8; ++temporary) {
      EXPECT_EQ(ImageOrientation::apply(result.image, temporary).size(),
                ImageOrientation::dimensions(temporary, result.image.size()));
    }
    const auto width = base.width();
    const auto height = base.height();
    EXPECT_EQ(result.image.size(), orientation < 5 ? base.size() : QSize(height, width));
    for (int row = 0; row < height; ++row) {
      for (int column = 0; column < width; ++column) {
        QPoint target;
        switch (orientation) {
          case 1:
            target = {column, row};
            break;
          case 2:
            target = {width - 1 - column, row};
            break;
          case 3:
            target = {width - 1 - column, height - 1 - row};
            break;
          case 4:
            target = {column, height - 1 - row};
            break;
          case 5:
            target = {row, column};
            break;
          case 6:
            target = {height - 1 - row, column};
            break;
          case 7:
            target = {height - 1 - row, width - 1 - column};
            break;
          case 8:
            target = {row, width - 1 - column};
            break;
          default:
            break;
        }
        ASSERT_EQ(result.image.pixelColor(target), base.pixelColor(column, row)) << orientation;
      }
    }
  }
}

TEST(Document, LimitsAndCancellation) {
  ImageDocument document{viewer_test::imageRuntime};
  QImage wide(32769, 1, QImage::Format_RGB32);
  wide.fill(Qt::red);
  const auto path = fixturePath("too-wide.png");
  ASSERT_TRUE(wide.save(path));
  document.open({QUrl::fromLocalFile(path)});
  ASSERT_TRUE(settled(document));
  EXPECT_EQ(document.state(), ImageDocument::Error);
  EXPECT_TRUE(document.error().contains("limit"));
  QByteArray bitmap;
  QDataStream header(&bitmap, QIODevice::WriteOnly);
  header.setByteOrder(QDataStream::LittleEndian);
  header << quint16{0x4d42} << quint32{54} << quint32{0} << quint32{54} << quint32{40} << qint32{8000} << qint32{8001}
         << quint16{1} << quint16{24} << quint32{0} << quint32{0} << qint32{0} << qint32{0} << quint32{0} << quint32{0};
  document.open({writeFixture("too-many-pixels.bmp", bitmap)});
  ASSERT_TRUE(settled(document));
  EXPECT_EQ(document.state(), ImageDocument::Error);
  EXPECT_TRUE(document.error().contains("64 million"));
  QFile sparse(fixturePath("too-big.png"));
  ASSERT_TRUE(sparse.open(QIODevice::WriteOnly));
  ASSERT_TRUE(sparse.resize((256LL * 1024 * 1024) + 1));
  sparse.close();
  document.open({QUrl::fromLocalFile(sparse.fileName())});
  ASSERT_TRUE(settled(document));
  EXPECT_EQ(document.state(), ImageDocument::Error);
  EXPECT_TRUE(document.error().contains("256 MiB"));
  const std::atomic_bool cancelled{true};
  EXPECT_TRUE(viewer_test::decode(QUrl::fromLocalFile(path), cancelled).image.isNull());
}

TEST(Document, OnlyNewestPendingRequestRuns) {
  QSemaphore entered;
  QSemaphore release;
  std::atomic_int started{0};
  ImageDocument document(
      [&](const QUrl&, const std::atomic_bool&) {
        if (++started == 1) {
          entered.release();
          release.acquire();
        }
        return solidResult();
      },
      // No speculative neighbors from fixtures created by other tests.
      [](const QUrl& url, const ScanCancellation&) { return DirectoryResult{.urls = {url}, .error = {}}; });
  const auto cleanup = qScopeGuard([&] { release.release(); });
  int presentations = 0;
  QObject::connect(&document, &ImageDocument::stateChanged, [&] {
    if (document.state() == ImageDocument::Ready) {
      ++presentations;
    }
  });
  const auto url = QUrl::fromLocalFile(fixturePath("first.png"));
  document.open({url});
  ASSERT_TRUE(entered.tryAcquire(1, 5000));
  for (int i = 0; i < 1000; ++i) {
    document.open({QUrl::fromLocalFile(fixturePath(QString::number(i) + ".png"))});
  }
  EXPECT_EQ(started.load(), 1);
  EXPECT_EQ(document.fileName(), "999.png");
  release.release();
  ASSERT_TRUE(settled(document));
  EXPECT_EQ(started.load(), 2);
  EXPECT_EQ(presentations, 1);
  EXPECT_EQ(document.state(), ImageDocument::Ready);
  EXPECT_EQ(document.fileName(), "999.png");
}

TEST(Document, StaleErrorAndValidationCannotReplaceNewestState) {
  std::atomic_bool release{false};
  std::atomic_int started{0};
  ImageDocument document([&](const QUrl&, const std::atomic_bool&) {
    if (++started == 1) {
      while (!release.load()) {
        QThread::msleep(1);
      }
      return DecodeResult{.image = {}, .error = "stale failure", .information = {}, .svg_data = {}};
    }
    return solidResult();
  });
  const auto cleanup = qScopeGuard([&] { release.store(true); });
  QSignalSpy failures(&document, &ImageDocument::openingFailed);
  const auto local = QUrl::fromLocalFile(fixturePath("latest.png"));
  document.open({local});
  ASSERT_TRUE(QTest::qWaitFor([&] { return started.load() == 1; }));
  document.open({QUrl("https://example.org/no.png")});
  EXPECT_EQ(failures.size(), 1);
  const auto validation = document.error();
  release.store(true);
  QTest::qWait(30);
  EXPECT_EQ(document.error(), validation);
  EXPECT_EQ(started.load(), 1);
  document.open({local});
  ASSERT_TRUE(settled(document));
  EXPECT_EQ(document.state(), ImageDocument::Ready);
  EXPECT_TRUE(document.error().isEmpty());
  EXPECT_EQ(failures.size(), 1);
}

TEST(Document, ShutdownDrainsWithoutBlockingEventLoop) {
  std::atomic_bool entered{false};
  std::atomic_bool release{false};
  ImageDocument document([&](const QUrl&, const std::atomic_bool&) {
    entered.store(true);
    while (!release.load()) {
      QThread::msleep(1);
    }
    return DecodeResult{.image = {}, .error = "canceled failure", .information = {}, .svg_data = {}};
  });
  const auto cleanup = qScopeGuard([&] { release.store(true); });
  QSignalSpy failures(&document, &ImageDocument::openingFailed);
  QSignalSpy finished(&document, &ImageDocument::shutdownFinished);
  const auto url = QUrl::fromLocalFile(fixturePath("closing.png"));
  document.open({url});
  ASSERT_TRUE(QTest::qWaitFor([&] { return entered.load(); }));
  document.open({url});
  document.shutdown();
  QTest::qWait(10);
  EXPECT_TRUE(finished.isEmpty());
  release.store(true);
  ASSERT_TRUE(QTest::qWaitFor([&] { return !finished.isEmpty(); }));
  EXPECT_TRUE(document.image().isNull());
  EXPECT_TRUE(failures.isEmpty());
}

TEST(Document, CommandLinePathsAndRemoteRejection) {
  const auto url = writeFixture(QString::fromUtf8("frame:1 фото.png"), encodedImage("PNG"));
  const auto relative = QDir::current().relativeFilePath(url.toLocalFile());
  const auto original = QDir::currentPath();
  ASSERT_TRUE(QDir::setCurrent(QFileInfo(url.toLocalFile()).absolutePath()));
  const auto restore = qScopeGuard([&] { QDir::setCurrent(original); });
  for (const auto& argument : {url.fileName(), "./" + url.fileName(), url.toLocalFile(), url.toString()}) {
    EXPECT_EQ(commandLineUrl(argument), url);
  }
  EXPECT_FALSE(ImageDocument::isLocalUrl(commandLineUrl("missing:1.png")));
  EXPECT_EQ(commandLineUrl("./missing:1.png").toLocalFile(), QDir::current().absoluteFilePath("./missing:1.png"));
  EXPECT_EQ(commandLineUrl(QString::fromUtf8("фото space.png")).toLocalFile(),
            QDir::current().absoluteFilePath(QString::fromUtf8("фото space.png")));
  EXPECT_TRUE(ImageDocument::isLocalUrl(commandLineUrl("/tmp/a#b%.png")));
  EXPECT_FALSE(ImageDocument::isLocalUrl(commandLineUrl("https://example.org/a.png")));
  EXPECT_FALSE(ImageDocument::isLocalUrl(commandLineUrl("file://host/a.png")));
  EXPECT_FALSE(ImageDocument::isLocalUrl(commandLineUrl("file:///tmp/a.png?query")));
  EXPECT_FALSE(ImageDocument::isLocalUrl(commandLineUrl("file:///tmp/a.png#fragment")));
  ASSERT_TRUE(QDir::setCurrent(original));
  EXPECT_EQ(commandLineUrl(relative), url);
}

TEST(Document, FailureEventsIgnoreDirectoryChangesAndRepeatPerRequest) {
  std::atomic_bool release_scan{false};
  std::atomic_bool scan_started{false};
  ImageDocument document(
      [](const QUrl&, const std::atomic_bool&) {
        return DecodeResult{.image = {}, .error = "expected failure", .information = {}, .svg_data = {}};
      },
      [&](const QUrl&, const ScanCancellation&) {
        scan_started.store(true);
        while (!release_scan.load()) {
          QThread::msleep(1);
        }
        return DirectoryResult{};
      });
  const auto cleanup = qScopeGuard([&] { release_scan.store(true); });
  QSignalSpy failures(&document, &ImageDocument::openingFailed);
  QSignalSpy changes(&document, &ImageDocument::changed);
  const auto url = QUrl::fromLocalFile(fixturePath("event-failure.png"));
  document.open({url});
  ASSERT_TRUE(settled(document));
  ASSERT_TRUE(QTest::qWaitFor([&] { return scan_started.load(); }));
  ASSERT_EQ(failures.size(), 1);
  EXPECT_EQ(failures.first().at(0).toString(), "event-failure.png");
  EXPECT_EQ(failures.first().at(1).toString(), "expected failure");
  const auto before_scan = changes.size();
  release_scan.store(true);
  ASSERT_TRUE(QTest::qWaitFor([&] { return !document.scanning(); }));
  EXPECT_GT(changes.size(), before_scan);
  EXPECT_EQ(failures.size(), 1);
  document.resetTransform();
  EXPECT_EQ(failures.size(), 1);
  document.open({url});
  ASSERT_TRUE(settled(document));
  EXPECT_EQ(failures.size(), 2);
  document.refresh();
  ASSERT_TRUE(settled(document));
  EXPECT_EQ(failures.size(), 3);
  document.open({});
  EXPECT_EQ(failures.size(), 4);
  document.open({});
  EXPECT_EQ(failures.size(), 5);
}

TEST(Document, SuccessfulTransformsAndPrefetchFailuresDoNotReportOpeningFailures) {
  const auto selected = QUrl::fromLocalFile(fixturePath("selected.png"));
  const auto neighbor = QUrl::fromLocalFile(fixturePath("neighbor.png"));
  std::atomic_bool prefetched{false};
  ImageDocument document(
      [&](const QUrl& url, const std::atomic_bool&) {
        if (url == selected) {
          return solidResult();
        }
        prefetched.store(true);
        return DecodeResult{
            .image = {},
            .error = {},
            .information = {},
            .svg_data = {},
            .outcome = HolonightImages::Outcome::IoFailure,
        };
      },
      [&](const QUrl&, const ScanCancellation&) { return DirectoryResult{.urls = {selected, neighbor}, .error = {}}; });
  QSignalSpy failures(&document, &ImageDocument::openingFailed);
  document.open({selected});
  ASSERT_TRUE(settled(document));
  document.transform(1);
  document.resetTransform();
  ASSERT_TRUE(QTest::qWaitFor([&] { return prefetched.load(); }));
  QSignalSpy finished(&document, &ImageDocument::shutdownFinished);
  document.shutdown();
  ASSERT_TRUE(QTest::qWaitFor([&] { return !finished.isEmpty(); }));
  EXPECT_TRUE(failures.isEmpty());
}

TEST(Canvas, FitsWithoutDistortion) {
  EXPECT_EQ(ImageCanvas::fitRect({4000, 2000}, {1000, 700}), QRectF(0, 100, 1000, 500));
  EXPECT_EQ(ImageCanvas::fitRect({20, 40}, {400, 300}), QRectF(125, 0, 150, 300));
  EXPECT_TRUE(ImageCanvas::fitRect({}, {1000, 700}).isEmpty());
  EXPECT_EQ(ImageCanvas::fitRect({4, 2}, {501.5, 400.25}), QRectF(0, 74.75, 501.5, 250.75));
}

namespace {
QUrl writeGif(const QString& name, const QList<gif::Frame>& frames, int loopField = -1) {
  return writeFixture(name, gif::bytes("GIF89a", frames, loopField));
}
QImage firstFrame(const QUrl& url) {
  QImageReader reader(url.toLocalFile());
  return reader.read().convertToFormat(QImage::Format_ARGB32_Premultiplied);
}
}  // namespace

TEST(Document, AnimatedGifAutoplaysAfterItsFirstFrame) {
  if (!viewer_test::gifPlaybackAvailable()) {
    GTEST_SKIP() << "A protected GIF-capable Images runtime is required";
  }
  ImageDocument document{viewer_test::imageRuntime};
  const auto url = writeGif("two-frames.gif", {{.delayCs = 50, .second = false}, {.delayCs = 30, .second = true}});
  const auto first = firstFrame(url);
  QSignalSpy frames(&document, &ImageDocument::frameChanged);
  QSignalSpy changes(&document, &ImageDocument::changed);
  QElapsedTimer clock;
  QObject::connect(&document, &ImageDocument::imageChanged, &document, [&] {
    if (document.state() == ImageDocument::Ready && !clock.isValid()) {
      clock.start();
    }
  });
  document.open({url});
  ASSERT_TRUE(settled(document));
  ASSERT_EQ(document.state(), ImageDocument::Ready);
  // Frame 0 is the ordinary static result; playback attaches afterwards.
  EXPECT_EQ(document.image(), first);
  ASSERT_TRUE(QTest::qWaitFor([&] { return document.animation()->animated(); }));
  ASSERT_TRUE(QTest::qWaitFor([&] { return frames.count() == 1; }, 3000));
  EXPECT_GE(clock.elapsed(), 450);  // frame 0 stays for (about) its whole 500 ms delay
  EXPECT_NE(document.image(), first);
  EXPECT_EQ(document.state(), ImageDocument::Ready);
  // A frame swap never goes through changed(): only the state changes did.
  const auto changedAfterFrame = changes.count();
  QTest::qWait(50);
  EXPECT_EQ(changes.count(), changedAfterFrame);
}

TEST(Document, SingleFrameGifStaysStatic) {
  if (!viewer_test::gifPlaybackAvailable()) {
    GTEST_SKIP() << "A protected GIF-capable Images runtime is required";
  }
  ImageDocument document{viewer_test::imageRuntime};
  document.open({writeGif("one-frame.gif", {{.delayCs = 10, .second = false}})});
  ASSERT_TRUE(settled(document));
  ASSERT_EQ(document.state(), ImageDocument::Ready);
  QTest::qWait(300);
  EXPECT_FALSE(document.animation()->animated());
  EXPECT_FALSE(document.animation()->canToggle());
  EXPECT_TRUE(document.animation()->failureNotice().isEmpty());
}

TEST(Document, RefreshAndNavigationRestartPlaybackFromFrameZero) {
  if (!viewer_test::gifPlaybackAvailable()) {
    GTEST_SKIP() << "A protected GIF-capable Images runtime is required";
  }
  ImageDocument document{viewer_test::imageRuntime};
  const auto url =
      writeGif("restart.gif",
               {{.delayCs = 5, .second = false}, {.delayCs = 5, .second = true}, {.delayCs = 5, .second = false}}, 0);
  const auto first = firstFrame(url);
  document.open({url});
  ASSERT_TRUE(settled(document));
  ASSERT_TRUE(QTest::qWaitFor([&] { return document.animation()->frameIndex() >= 1; }));
  document.animation()->toggle();
  ASSERT_TRUE(document.animation()->userPaused());
  document.refresh();
  // The old session is gone at once, and the reloaded one starts unpaused from frame 0.
  EXPECT_FALSE(document.animation()->animated());
  EXPECT_FALSE(document.animation()->userPaused());
  ASSERT_TRUE(settled(document));
  EXPECT_EQ(document.image(), first);
  ASSERT_TRUE(QTest::qWaitFor([&] { return document.animation()->animated(); }));
  EXPECT_TRUE(document.animation()->playing());
  EXPECT_TRUE(QTest::qWaitFor([&] { return document.animation()->frameIndex() >= 1; }));
}

TEST(Document, DamagedFirstFrameIsAnErrorNotAnAnimation) {
  ImageDocument document{viewer_test::imageRuntime};
  document.open({writeFixture("broken.gif", QByteArray("GIF89a") + QByteArray(40, '\x7f'))});
  ASSERT_TRUE(settled(document));
  EXPECT_EQ(document.state(), ImageDocument::Error);
  EXPECT_FALSE(document.animation()->animated());
}

TEST(Document, CopyWhilePlayingUsesTheCurrentFrameAndKeepsPlaying) {
  if (!viewer_test::gifPlaybackAvailable()) {
    GTEST_SKIP() << "A protected GIF-capable Images runtime is required";
  }
  ImageDocument document{viewer_test::imageRuntime};
  document.open({writeGif("copy.gif", {{.delayCs = 5, .second = false}, {.delayCs = 5, .second = true}}, 0)});
  ASSERT_TRUE(settled(document));
  ASSERT_TRUE(QTest::qWaitFor([&] { return document.animation()->animated(); }));
  ASSERT_TRUE(QTest::qWaitFor([&] { return document.animation()->frameIndex() == 1; }));
  document.copyImage();
  EXPECT_TRUE(document.animation()->playing());
  EXPECT_TRUE(QTest::qWaitFor([&] { return !document.clipboard()->busy(); }));
  EXPECT_TRUE(document.animation()->playing());
  EXPECT_EQ(document.state(), ImageDocument::Ready);
}

TEST(Document, DefaultRetainedBudgetIs512MiB) {
  EXPECT_EQ(ImageDocument::PlaybackOptions{}.retained_bytes, 512LL * 1024 * 1024);
}

TEST(Document, GifReservationSurvivesStillNeighborPrefetchAndReleasesFrameZero) {
  FakeScript script;
  script.delaysMs = {100, 100, 100};
  script.loopDeclaration = 0;
  auto clock = std::make_unique<ManualPlaybackClock>();
  auto* manual = clock.get();
  const auto gifUrl = writeFixture("budget-a.gif", "fake gif");
  const auto pngUrl = writeFixture("budget-b.png", "fake png");
  ImageDocument document(
      [&](const QUrl& url, const std::atomic_bool&) {
        QImage image = url == gifUrl ? fakeImage(script, 0) : QImage(2, 2, QImage::Format_ARGB32_Premultiplied);
        return DecodeResult{
            .image = std::move(image),
            .error = {},
            .information =
                {
                    .format = url == gifUrl ? QStringLiteral("GIF") : QStringLiteral("PNG"),
                    .encoded_size = -1,
                    .modified = {},
                    .decoded_size = {2, 2},
                    .exif = {},
                },
            .svg_data = {},
        };
      },
      [&](const QUrl&, const ScanCancellation&) { return DirectoryResult{.urls = {gifUrl, pngUrl}, .error = {}}; },
      {
          .clock = std::move(clock),
          .source = [&] { return std::make_unique<FakeFrameSource>(script); },
          .execution = AnimationController::Execution::Inline,
          .retained_bytes = 48,
      });
  document.open({gifUrl});
  ASSERT_TRUE(settled(document));
  ASSERT_TRUE(QTest::qWaitFor([&] { return !document.scanning() && !ImageDocumentTestAccess::busy(document); }));
  const auto [bytes, limit] = ImageDocumentTestAccess::cacheBudget(document);
  EXPECT_EQ(limit, 16);
  EXPECT_LE(bytes, 16);
  manual->advance(100);
  EXPECT_EQ(document.animation()->frameIndex(), 1);
  EXPECT_EQ(script.outstanding, 2);  // Only the displayed frame and look-ahead remain.
  document.animation()->toggle();
  manual->advance(500);
  EXPECT_EQ(document.animation()->frameIndex(), 1);
  document.animation()->toggle();
  manual->advance(100);
  EXPECT_EQ(document.animation()->frameIndex(), 2);
  document.next();
  ASSERT_TRUE(settled(document));
  ASSERT_TRUE(QTest::qWaitFor([&] { return !ImageDocumentTestAccess::busy(document); }));
  EXPECT_EQ(ImageDocumentTestAccess::cacheBudget(document).second, 32);
  EXPECT_EQ(script.outstanding, 0);
  QSignalSpy finished(&document, &ImageDocument::shutdownFinished);
  document.shutdown();
  ASSERT_TRUE(QTest::qWaitFor([&] { return !finished.isEmpty(); }));
}

TEST(Document, GifFrameZeroIsReusedWhenItFitsTheRetainedBudget) {
  FakeScript script;
  script.delaysMs = {100, 100};
  script.loopDeclaration = 0;
  const auto gifUrl = writeFixture("reuse-a.gif", "fake gif");
  const auto pngUrl = writeFixture("reuse-b.png", "fake png");
  std::atomic_int gifDecodes{0};
  ImageDocument document(
      [&](const QUrl& url, const std::atomic_bool&) {
        const bool gif = url == gifUrl;
        if (gif) {
          ++gifDecodes;
        }
        QImage image(2, 2, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::red);
        return DecodeResult{
            .image = std::move(image),
            .error = {},
            .information =
                {
                    .format = gif ? QStringLiteral("GIF") : QStringLiteral("PNG"),
                    .encoded_size = -1,
                    .modified = {},
                    .decoded_size = {2, 2},
                    .exif = {},
                },
            .svg_data = {},
        };
      },
      [&](const QUrl&, const ScanCancellation&) { return DirectoryResult{.urls = {gifUrl, pngUrl}, .error = {}}; },
      {
          .clock = std::make_unique<ManualPlaybackClock>(),
          .source = [&] { return std::make_unique<FakeFrameSource>(script); },
          .execution = AnimationController::Execution::Inline,
          .retained_bytes = 64,
      });
  document.open({gifUrl});
  ASSERT_TRUE(settled(document));
  ASSERT_TRUE(QTest::qWaitFor([&] { return !document.scanning() && !ImageDocumentTestAccess::busy(document); }));
  document.next();
  ASSERT_TRUE(settled(document));
  document.previous();
  ASSERT_TRUE(settled(document));
  EXPECT_EQ(gifDecodes, 1);
  EXPECT_EQ(document.animation()->frameIndex(), 0);
  EXPECT_TRUE(document.animation()->playing());
}

TEST(Document, UnreadableAndSpecialFiles) {
  ImageDocument document{viewer_test::imageRuntime};
  const auto url = writeFixture("unreadable.png", encodedImage("PNG"));
  ASSERT_TRUE(QFile::setPermissions(url.toLocalFile(), {}));
  const auto restore =
      qScopeGuard([&] { QFile::setPermissions(url.toLocalFile(), QFile::ReadOwner | QFile::WriteOwner); });
  document.open({url});
  ASSERT_TRUE(settled(document));
  EXPECT_EQ(document.state(), ImageDocument::Error);
  EXPECT_FALSE(document.error().isEmpty());
  document.open({QUrl::fromLocalFile("/dev/null")});
  ASSERT_TRUE(settled(document));
  EXPECT_EQ(document.state(), ImageDocument::Error);
}

TEST(Document, LargeImageAndShutdown) {
  ImageDocument document{viewer_test::imageRuntime};
  const auto path = fixturePath("large.png");
  {
    QImage large(6000, 4000, QImage::Format_RGB32);
    large.fill(Qt::green);
    ASSERT_TRUE(large.save(path));
  }
  document.open({QUrl::fromLocalFile(path)});
  int event_turns = 0;
  QTimer timer;
  QObject::connect(&timer, &QTimer::timeout, [&] { ++event_turns; });
  timer.start(1);
  ASSERT_TRUE(settled(document));
  EXPECT_EQ(document.state(), ImageDocument::Ready) << document.error().toStdString();
  EXPECT_EQ(document.image().size(), QSize(6000, 4000));
  EXPECT_GT(event_turns, 0);
  document.open({QUrl::fromLocalFile(path)});
  QSignalSpy finished(&document, &ImageDocument::shutdownFinished);
  document.shutdown();
  ASSERT_TRUE(QTest::qWaitFor([&] { return !finished.isEmpty(); }));
}

TEST(Document, NameFiltersListTiffSuffixes) {
  const auto filters = ImageDocument::nameFilters();
  ASSERT_EQ(filters.size(), 2);
  const auto patterns = filters.first().section('(', 1).chopped(1).split(' ');
  EXPECT_TRUE(patterns.contains("*.tif"));
  EXPECT_TRUE(patterns.contains("*.tiff"));
}

TEST(Document, NameFiltersListSvgSuffix) {
  const auto filters = ImageDocument::nameFilters();
  const auto patterns = filters.first().section('(', 1).chopped(1).split(' ');
  EXPECT_TRUE(patterns.contains("*.svg"));
}

namespace {
// Hand-written, independent of QSvgRenderer: a Qt SVG-handler regression cannot hide behind a Qt-written fixture.
QByteArray svgWithViewBox() {
  return "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
         "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 100 200\">"
         "<rect width=\"100\" height=\"200\" fill=\"#ff0000\"/></svg>";
}
QByteArray svgWithoutViewBox() {
  return "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
         "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"60\" height=\"40\">"
         "<rect width=\"60\" height=\"40\" fill=\"#0000ff\"/></svg>";
}
QByteArray malformedSvg() {
  return "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
         "<svg xmlns=\"http://www.w3.org/2000/svg\"><rect width=\"10\" height=\"10\"";
}
}  // namespace

TEST(Document, SvgWithViewBoxDecodesToViewBoxSize) {
  ImageDocument document{viewer_test::imageRuntime};
  document.open({writeFixture("valid-with-viewBox.svg", svgWithViewBox())});
  ASSERT_TRUE(settled(document));
  ASSERT_EQ(document.state(), ImageDocument::Ready) << document.error().toStdString();
  EXPECT_EQ(document.information().format, "SVG");
  EXPECT_EQ(document.information().decoded_size, QSize(100, 200));
  EXPECT_TRUE(document.image().isNull());
  ASSERT_TRUE(document.isolatedSvg());
  EXPECT_EQ(document.isolatedSvg()->bytes, svgWithViewBox());
  EXPECT_EQ(document.transformedDimensions(), QSize(100, 200));
  document.transform(1);
  EXPECT_EQ(document.transformedDimensions(), QSize(200, 100));
}

TEST(Document, SvgResolvesRelativeLocalReferences) {
  ASSERT_TRUE(writeFixture("svg-reference.png", encodedImage("PNG")).isValid());
  ImageDocument document{viewer_test::imageRuntime};
  document.open({
      writeFixture("with-relative-reference.svg",
                   "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"40\" height=\"20\">"
                   "<image href=\"svg-reference.png\" width=\"40\" height=\"20\"/>"
                   "</svg>"),
  });
  ASSERT_TRUE(settled(document));
  ASSERT_EQ(document.state(), ImageDocument::Ready) << document.error().toStdString();
  const auto output = document.previewImage();
  EXPECT_EQ(output.pixelColor(0, 0), QColor(255, 0, 0, 128));
}

TEST(Document, SvgWithoutViewBoxFallsBackToDefaultSize) {
  ImageDocument document{viewer_test::imageRuntime};
  document.open({writeFixture("valid-without-viewBox.svg", svgWithoutViewBox())});
  ASSERT_TRUE(settled(document));
  ASSERT_EQ(document.state(), ImageDocument::Ready) << document.error().toStdString();
  EXPECT_EQ(document.information().decoded_size, QSize(60, 40));
}

TEST(Document, MalformedSvgFailsThroughTheGenericErrorPath) {
  ImageDocument document{viewer_test::imageRuntime};
  QSignalSpy failures(&document, &ImageDocument::openingFailed);
  document.open({writeFixture("malformed.svg", malformedSvg())});
  ASSERT_TRUE(settled(document));
  EXPECT_EQ(document.state(), ImageDocument::Error);
  EXPECT_FALSE(document.error().isEmpty());
  EXPECT_TRUE(document.image().isNull());
  EXPECT_EQ(failures.size(), 1);
}

TEST(Document, OversizedSvgIsRejectedBeforeParsing) {
  ImageDocument document{viewer_test::imageRuntime};
  QFile sparse(fixturePath("oversized.svg"));
  ASSERT_TRUE(sparse.open(QIODevice::WriteOnly));
  ASSERT_TRUE(sparse.resize(kSvgFileLimitBytes + 1));
  sparse.close();
  document.open({QUrl::fromLocalFile(sparse.fileName())});
  ASSERT_TRUE(settled(document));
  EXPECT_EQ(document.state(), ImageDocument::Error);
  EXPECT_TRUE(document.error().contains("10 MiB"));
}

TEST(Document, SvgHasNoCameraOrLocationSectionsAndPreviewIsRasterized) {
  ImageDocument document{viewer_test::imageRuntime};
  document.open({writeFixture("preview.svg", svgWithViewBox())});
  ASSERT_TRUE(settled(document));
  ASSERT_EQ(document.state(), ImageDocument::Ready) << document.error().toStdString();
  const auto sections = document.informationSections();
  for (const auto& section : sections) {
    const auto key = section.key;
    EXPECT_NE(key, "Camera");
    EXPECT_NE(key, "Location");
  }
  const auto preview = document.previewImage();
  ASSERT_FALSE(preview.isNull());
  EXPECT_LE(std::max(preview.width(), preview.height()), 256);
  EXPECT_EQ(preview.width() * 200, preview.height() * 100);  // Same 100:200 aspect ratio as the source viewBox.
}

TEST(Document, SelectingAwayFromSvgClearsRendererAndBytes) {
  ImageDocument document{viewer_test::imageRuntime};
  document.open({writeFixture("cleared.svg", svgWithViewBox())});
  ASSERT_TRUE(settled(document));
  ASSERT_EQ(document.state(), ImageDocument::Ready);
  ASSERT_TRUE(document.isolatedSvg());
  ASSERT_EQ(document.isolatedSvg()->bytes, svgWithViewBox());
  document.open({writeFixture("after-svg.png", encodedImage("PNG"))});
  ASSERT_TRUE(settled(document));
  ASSERT_EQ(document.state(), ImageDocument::Ready);
  EXPECT_FALSE(document.isolatedSvg());
  EXPECT_TRUE(document.previewImage().cacheKey() == document.image().cacheKey());
}

TEST(Document, ConstructionPreservesApplicationAllocationPolicy) {
  const auto original = QImageReader::allocationLimit();
  const auto originalEnvironment = qgetenv("QT_IMAGEIO_MAXALLOC");
  const auto restore = qScopeGuard([&] {
    QImageReader::setAllocationLimit(original);
    if (originalEnvironment.isNull()) {
      qunsetenv("QT_IMAGEIO_MAXALLOC");
    } else {
      qputenv("QT_IMAGEIO_MAXALLOC", originalEnvironment);
    }
  });
  qputenv("QT_IMAGEIO_MAXALLOC", "64");
  QImageReader::setAllocationLimit(64);
  // Qt may cache its environment override; construction must preserve the effective value.
  const auto effectiveLimit = QImageReader::allocationLimit();
  ImageDocument document{viewer_test::imageRuntime};
  const auto frameSource = makeGifFrameSource(viewer_test::imageRuntime.directory);
  EXPECT_EQ(QImageReader::allocationLimit(), effectiveLimit);
  EXPECT_EQ(qgetenv("QT_IMAGEIO_MAXALLOC"), "64");
}

TEST(Document, ProviderOutcomesArePresentedDistinctlyAndCancellationDrainsSilently) {
  using HolonightImages::Outcome;
  QStringList messages;
  const auto url = writeFixture("outcome.png", encodedImage("PNG"));
  for (const auto outcome : {
           Outcome::Success,
           Outcome::Unsupported,
           Outcome::Damaged,
           Outcome::ResourceLimit,
           Outcome::IoFailure,
           Outcome::Cancelled,
       }) {
    ImageDocument document([&](const QUrl&, const std::atomic_bool&) {
      auto result = solidResult();
      if (outcome != Outcome::Success) {
        result.image = {};
      }
      result.outcome = outcome;
      return result;
    });
    QSignalSpy failures(&document, &ImageDocument::openingFailed);
    document.open({url});
    if (outcome == Outcome::Cancelled) {
      ASSERT_TRUE(QTest::qWaitFor([&] { return !ImageDocumentTestAccess::busy(document); }));
      EXPECT_EQ(document.state(), ImageDocument::Loading);
      QSignalSpy finished(&document, &ImageDocument::shutdownFinished);
      document.shutdown();
      ASSERT_TRUE(QTest::qWaitFor([&] { return !finished.isEmpty(); }));
      EXPECT_TRUE(failures.isEmpty());
      EXPECT_TRUE(document.error().isEmpty());
      continue;
    }
    ASSERT_TRUE(settled(document));
    if (outcome == Outcome::Success) {
      EXPECT_EQ(document.state(), ImageDocument::Ready);
      EXPECT_TRUE(document.error().isEmpty());
      EXPECT_TRUE(failures.isEmpty());
    } else {
      EXPECT_EQ(document.state(), ImageDocument::Error);
      EXPECT_EQ(failures.size(), 1);
      EXPECT_FALSE(document.error().isEmpty());
      EXPECT_FALSE(messages.contains(document.error()));
      messages.append(document.error());
    }
  }
}

TEST(Document, RasterAdapterPreservesProviderFailuresBeforePresentation) {
  using HolonightImages::Outcome;
  const std::atomic_bool running{false};
  const auto valid = viewer_test::decode(writeFixture("adapter-valid.png", encodedImage("PNG")), running);
  EXPECT_EQ(valid.outcome, Outcome::Success);
  EXPECT_EQ(valid.information.exif.outcome, Outcome::Success);
  EXPECT_EQ(viewer_test::decode(writeFixture("adapter-unsupported.png", "not an image"), running).outcome,
            Outcome::Unsupported);
  const auto damaged = viewer_test::decode(writeFixture("adapter-damaged.png", encodedImage("PNG").first(45)), running);
  EXPECT_EQ(damaged.outcome, Outcome::Damaged);
  EXPECT_TRUE(damaged.error.isEmpty());
}

TEST(Document, QuietMetadataFailuresSurviveCacheReuseAndResetOnSelection) {
  using HolonightImages::Outcome;
  const auto first = writeFixture("metadata-a.png", encodedImage("PNG"));
  const auto second = writeFixture("metadata-b.png", encodedImage("PNG"));
  std::atomic_int firstReads{0};
  ImageDocument document(
      [&](const QUrl& url, const std::atomic_bool&) {
        auto result = solidResult();
        result.outcome = Outcome::Success;
        result.information.exif.outcome = url == first ? Outcome::IoFailure : Outcome::ResourceLimit;
        result.information.exif.camera = "Available camera fact";
        if (url == first) {
          ++firstReads;
        }
        return result;
      },
      [&](const QUrl&, const ScanCancellation&) { return DirectoryResult{.urls = {first, second}, .error = {}}; });
  QSignalSpy failures(&document, &ImageDocument::openingFailed);
  document.open({first});
  EXPECT_FALSE(document.information().exif.outcome);
  ASSERT_TRUE(settled(document));
  EXPECT_EQ(document.state(), ImageDocument::Ready);
  EXPECT_EQ(document.information().exif.outcome, Outcome::IoFailure);
  ASSERT_TRUE(QTest::qWaitFor([&] { return !document.scanning(); }));
  document.next();
  EXPECT_FALSE(document.information().exif.outcome);
  ASSERT_TRUE(settled(document));
  EXPECT_EQ(document.information().exif.outcome, Outcome::ResourceLimit);
  document.previous();
  EXPECT_FALSE(document.information().exif.outcome);
  ASSERT_TRUE(settled(document));
  EXPECT_EQ(document.information().exif.outcome, Outcome::IoFailure);
  EXPECT_EQ(document.information().exif.camera, "Available camera fact");
  EXPECT_EQ(firstReads.load(), 1);
  EXPECT_TRUE(document.error().isEmpty());
  EXPECT_TRUE(failures.isEmpty());
}

TEST(Document, SvgUsesDefaultSizeForInformationAndPreview) {
  ImageDocument document{viewer_test::imageRuntime};
  document.open({
      writeFixture("different-viewport.svg",
                   "<svg xmlns='http://www.w3.org/2000/svg' width='80' height='40' viewBox='0 0 10 30'>"
                   "<rect width='10' height='30' fill='red'/></svg>"),
  });
  ASSERT_TRUE(settled(document));
  ASSERT_EQ(document.state(), ImageDocument::Ready);
  EXPECT_EQ(document.information().decoded_size, QSize(80, 40));
  EXPECT_EQ(document.svgSize(), QSizeF(80, 40));
  EXPECT_EQ(document.previewImage().size(), QSize(256, 128));
}
TEST(Document, SelfContainedSvgRendererUsesRetainedBytesAfterPathReplacement) {
  ImageDocument document([](const QUrl& url, const std::atomic_bool& cancelled) {
    auto result = viewer_test::decode(url, cancelled);
    QFile replacement(url.toLocalFile());
    if (replacement.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
      replacement.write(
          "<svg xmlns='http://www.w3.org/2000/svg' width='2' height='2'>"
          "<rect width='2' height='2' fill='blue'/></svg>");
    }
    return result;
  });
  document.open({writeFixture("retained-svg.svg", svgWithViewBox())});
  ASSERT_TRUE(settled(document));
  ASSERT_EQ(document.state(), ImageDocument::Ready);
  EXPECT_EQ(document.svgSize(), QSizeF(100, 200));
  ASSERT_TRUE(document.isolatedSvg());
  EXPECT_EQ(document.isolatedSvg()->bytes, svgWithViewBox());
  EXPECT_EQ(document.previewImage().pixelColor(20, 20), QColor(Qt::red));
}
TEST(Document, SvgRejectsExternalResourcesWithoutSelectingLocalFallback) {
  ImageDocument document{viewer_test::imageRuntime};
  document.open({
      writeFixture("external-svg.svg",
                   "<svg xmlns='http://www.w3.org/2000/svg' width='24' height='24'>"
                   "<image href='relative.png'/><image href='https://example.com/image.png'/></svg>"),
  });
  ASSERT_TRUE(settled(document));
  EXPECT_EQ(document.state(), ImageDocument::Error);
  EXPECT_TRUE(document.error().contains("resource"));
}

TEST(Document, DirectOpenAndRefreshAdvanceThumbnailGenerationAndReusePreparedPreview) {
  ImageDocument document{viewer_test::imageRuntime};
  QSignalSpy generations(&document, &ImageDocument::thumbnailGenerationChanged);
  const auto url = writeFixture("prepared-preview.svg", svgWithViewBox());
  document.open({url});
  EXPECT_EQ(document.thumbnailGeneration(), 1);
  ASSERT_TRUE(settled(document));
  const auto preview = document.previewImage();
  ASSERT_FALSE(preview.isNull());
  EXPECT_EQ(document.previewImage().cacheKey(), preview.cacheKey());
  document.transform(1);
  EXPECT_EQ(document.previewImage().cacheKey(), preview.cacheKey());
  document.refresh();
  EXPECT_EQ(document.thumbnailGeneration(), 2);
  EXPECT_TRUE(document.previewImage().isNull());
  ASSERT_TRUE(settled(document));
  document.open({url});
  EXPECT_EQ(document.thumbnailGeneration(), 3);
  EXPECT_TRUE(document.previewImage().isNull());
  ASSERT_TRUE(settled(document));
  EXPECT_EQ(generations.count(), 3);
  document.open({QUrl("https://example.com/image.svg")});
  EXPECT_TRUE(document.previewImage().isNull());
}

TEST(Document, ObsoleteDecodeCannotReplaceTheCurrentSvgPreview) {
  const auto oldUrl = writeFixture("obsolete-preview.svg", svgWithViewBox());
  const auto currentUrl = writeFixture("current-preview.svg",
                                       "<svg xmlns='http://www.w3.org/2000/svg' width='20' height='10'>"
                                       "<rect width='20' height='10' fill='blue'/></svg>");
  std::atomic_bool entered{false};
  std::atomic_bool release{false};
  ImageDocument document([&](const QUrl& url, const std::atomic_bool& cancelled) {
    auto result = viewer_test::decode(url, cancelled);
    if (url == oldUrl) {
      entered.store(true);
      while (!release.load()) {
        QThread::msleep(1);
      }
    }
    return result;
  });
  const auto cleanup = qScopeGuard([&] { release.store(true); });
  document.open({oldUrl});
  ASSERT_TRUE(QTest::qWaitFor([&] { return entered.load(); }));
  document.open({currentUrl});
  EXPECT_TRUE(document.previewImage().isNull());
  release.store(true);
  ASSERT_TRUE(settled(document));
  EXPECT_EQ(document.url(), currentUrl);
  ASSERT_FALSE(document.previewImage().isNull());
  EXPECT_EQ(document.previewImage().pixelColor(128, 64), QColor(Qt::blue));
}

TEST(Document, ReopeningAReplacedSourceUsesFreshPixels) {
  const auto url = writeFixture("replaced-preview.svg", svgWithViewBox());
  ImageDocument document{viewer_test::imageRuntime};
  document.open({url});
  ASSERT_TRUE(settled(document));
  EXPECT_EQ(document.previewImage().pixelColor(20, 20), QColor(Qt::red));
  ASSERT_EQ(writeFixture("replaced-preview.svg",
                         "<svg xmlns='http://www.w3.org/2000/svg' width='10' height='10'>"
                         "<rect width='10' height='10' fill='blue'/></svg>"),
            url);
  document.open({url});
  ASSERT_TRUE(settled(document));
  EXPECT_EQ(document.previewImage().pixelColor(20, 20), QColor(Qt::blue));
}

TEST(PastedPath, StrictTextGrammar) {
  for (const auto& path : {
           QStringLiteral("/tmp/image.png"),
           QStringLiteral("/tmp/雪%#.png"),
           QStringLiteral("/tmp/a\\ b\\\\c.png"),
           QStringLiteral("~/image.png"),
       }) {
    const auto result = parsePastedPath(path);
    ASSERT_TRUE(result.has_value());
    EXPECT_TRUE(result->isLocalFile());
    EXPECT_FALSE(result->hasFragment());
    EXPECT_FALSE(result->hasQuery());
  }
  EXPECT_EQ(parsePastedPath(QStringLiteral("/tmp/a\\ b\\\\c.png"))->toLocalFile(), QStringLiteral("/tmp/a b\\c.png"));
  EXPECT_EQ(parsePastedPath(QStringLiteral("~/image.png"))->toLocalFile(), QDir::homePath() + "/image.png");
  for (const auto* text : {
           "",
           " /tmp/a",
           "/tmp/a ",
           "/tmp/a\n",
           "/tmp/a\t",
           "/tmp/a b",
           "'/tmp/a'",
           "/tmp/a\"",
           "/tmp/a\\q",
           "/tmp/a\\",
           "file:///tmp/a",
           "https://example.org/a",
           "image.png",
           "~other/a",
           "/tmp/a /tmp/b",
       }) {
    EXPECT_FALSE(parsePastedPath(QString::fromUtf8(text))) << text;
  }
  EXPECT_FALSE(parsePastedPath(QStringLiteral("/tmp/a") + QChar(0)));
}

TEST(Document, PastedFilesPreserveViewOnFailure) {
  QTemporaryDir folder;
  ASSERT_TRUE(folder.isValid());
  const auto original = writeFixture("paste-original.png", encodedImage("PNG"));
  ImageDocument document{viewer_test::imageRuntime};
  document.open({original});
  ASSERT_TRUE(settled(document));
  document.transform(ImageDocument::RotateClockwise);
  const auto image = document.image();
  const auto budget = ImageDocumentTestAccess::cacheBudget(document);
  QSignalSpy success(&document, &ImageDocument::pastedPathOpened);
  QSignalSpy failure(&document, &ImageDocument::openingFailed);
  const auto unreadable = writeFixture("paste-unreadable.png", encodedImage("PNG"));
  ASSERT_TRUE(QFile::setPermissions(unreadable.toLocalFile(), {}));
  const auto restore =
      qScopeGuard([&] { QFile::setPermissions(unreadable.toLocalFile(), QFile::ReadOwner | QFile::WriteOwner); });
  QImage oversized(32769, 1, QImage::Format_RGB32);
  oversized.fill(Qt::red);
  const auto limited = QUrl::fromLocalFile(folder.filePath("too-wide.png"));
  ASSERT_TRUE(oversized.save(limited.toLocalFile()));
  const auto corrupt = writeFixture("paste-corrupt.png", "not an image");
  const auto svg = writeFixture("paste-corrupt.svg", "<svg>broken");
  const auto missingResource =
      writeFixture("paste-missing.svg", "<svg width='10' height='5'><image href='missing-paste-resource.png'/></svg>");
  for (const auto& url : {
           QUrl::fromLocalFile(folder.path()),
           QUrl::fromLocalFile(folder.filePath("missing")),
           corrupt,
           svg,
           missingResource,
           unreadable,
           limited,
       }) {
    document.tryOpenPastedPath(url);
    EXPECT_EQ(document.url(), original);
    ASSERT_TRUE(QTest::qWaitFor([&] { return !ImageDocumentTestAccess::busy(document); }));
    EXPECT_EQ(document.url(), original);
    EXPECT_EQ(document.state(), ImageDocument::Ready);
    EXPECT_EQ(document.orientation(), 1);
    EXPECT_EQ(document.image(), image);
    EXPECT_EQ(ImageDocumentTestAccess::cacheBudget(document), budget);
  }
  EXPECT_EQ(success.count(), 0);
  EXPECT_EQ(failure.count(), 0);
  const auto valid =
      writeFixture("paste-valid.svg", R"(<svg xmlns="http://www.w3.org/2000/svg" width="10" height="20"/>)");
  document.tryOpenPastedPath(valid);
  ASSERT_TRUE(QTest::qWaitFor([&] { return success.count() == 1; }));
  EXPECT_EQ(document.url(), valid);
  EXPECT_EQ(document.orientation(), 0);
  EXPECT_TRUE(document.isolatedSvg());
  const auto link = QUrl::fromLocalFile(folder.filePath("link.png"));
  ASSERT_TRUE(QFile::link(original.toLocalFile(), link.toLocalFile()));
  document.tryOpenPastedPath(link);
  ASSERT_TRUE(QTest::qWaitFor([&] { return success.count() == 2; }));
  EXPECT_EQ(document.url(), link);
  EXPECT_EQ(document.image(), image);
}

TEST(Document, PastedValidationIsDecodedOnceAndStaleResultsAreDiscarded) {
  const auto first = writeFixture("paste-first.png", encodedImage("PNG"));
  const auto second = writeFixture("paste-second.png", encodedImage("PNG"));
  QSemaphore entered;
  QSemaphore release;
  std::atomic_int calls = 0;
  ImageDocument document(
      [&](const QUrl&, const std::atomic_bool&) {
        ++calls;
        entered.release();
        release.acquire();
        return solidResult();
      },
      [](const QUrl&, const ScanCancellation&) { return DirectoryResult{}; });
  const auto unblock = qScopeGuard([&] { release.release(10); });
  QSignalSpy success(&document, &ImageDocument::pastedPathOpened);
  document.tryOpenPastedPath(first);
  ASSERT_TRUE(entered.tryAcquire(1, 1000));
  document.tryOpenPastedPath(second);
  release.release();
  ASSERT_TRUE(QTest::qWaitFor([&] { return entered.available() == 1; }));
  EXPECT_EQ(document.state(), ImageDocument::Empty);
  release.release();
  ASSERT_TRUE(QTest::qWaitFor([&] { return success.count() == 1; }));
  EXPECT_EQ(document.url(), second);
  EXPECT_EQ(calls.load(), 2);
}

TEST(PastedPath, ControllerClipboardAndModalGating) {
  const auto url = writeFixture("paste-controller.png", encodedImage("PNG"));
  ImageDocument document{viewer_test::imageRuntime};
  ViewerController controller;
  controller.setDocument(&document);
  QGuiApplication::clipboard()->setText(url.toLocalFile());
  controller.setModalActive(true);
  controller.paste();
  EXPECT_EQ(document.state(), ImageDocument::Empty);
  controller.setModalActive(false);
  QSignalSpy success(&document, &ImageDocument::pastedPathOpened);
  controller.paste();
  ASSERT_TRUE(QTest::qWaitFor([&] { return success.count() == 1; }));
  ASSERT_TRUE(QTest::qWaitFor([&] { return !document.scanning(); }));
  controller.enterGrid();
  ASSERT_TRUE(controller.gridMode());
  QGuiApplication::clipboard()->setText("invalid");
  controller.paste();
  EXPECT_TRUE(controller.gridMode());
  QGuiApplication::clipboard()->setText(url.toLocalFile());
  controller.paste();
  ASSERT_TRUE(QTest::qWaitFor([&] { return success.count() == 2; }));
  EXPECT_FALSE(controller.gridMode());
}

TEST(Document, InterveningCommandsAndShutdownCancelPastes) {
  const auto url = writeFixture("paste-cancel.png", encodedImage("PNG"));
  for (int command = 0; command < 4; ++command) {
    QSemaphore entered;
    QSemaphore release;
    ImageDocument document([&](const QUrl&, const std::atomic_bool&) {
      entered.release();
      release.acquire();
      return solidResult();
    });
    const auto unblock = qScopeGuard([&] { release.release(10); });
    QSignalSpy success(&document, &ImageDocument::pastedPathOpened);
    QSignalSpy shutdown(&document, &ImageDocument::shutdownFinished);
    document.tryOpenPastedPath(url);
    ASSERT_TRUE(entered.tryAcquire(1, 1000));
    switch (command) {
      case 0:
        document.refresh();
        break;
      case 1:
        document.next();
        break;
      case 2:
        document.open({});
        break;
      case 3:
        document.shutdown();
        break;
    }
    release.release();
    ASSERT_TRUE(QTest::qWaitFor([&] { return !ImageDocumentTestAccess::busy(document); }));
    EXPECT_EQ(success.count(), 0);
    EXPECT_TRUE(document.url().isEmpty());
    if (command == 3) {
      ASSERT_TRUE(QTest::qWaitFor([&] { return shutdown.count() == 1; }));
    }
  }
}

TEST(PastedPath, GridNavigationDiscardsPendingValidation) {
  const auto url = writeFixture("paste-grid-cancel.png", encodedImage("PNG"));
  QSemaphore entered;
  QSemaphore release;
  std::atomic_bool block = false;
  ImageDocument document(
      [&](const QUrl&, const std::atomic_bool&) {
        if (block.load()) {
          entered.release();
          release.acquire();
        }
        return solidResult();
      },
      [url](const QUrl&, const ScanCancellation&) { return DirectoryResult{.urls = {url}, .error = {}}; });
  const auto unblock = qScopeGuard([&] { release.release(10); });
  ViewerController controller;
  controller.setDocument(&document);
  document.open({url});
  ASSERT_TRUE(QTest::qWaitFor([&] { return document.state() == ImageDocument::Ready && !document.scanning(); }));
  controller.enterGrid();
  ASSERT_TRUE(controller.gridMode());
  QSignalSpy gridChanges(controller.selection(), &GridSelectionController::changed);
  QSignalSpy metadata(&document, &ImageDocument::informationChanged);
  QSignalSpy state(&document, &ImageDocument::stateChanged);
  QSignalSpy orientation(&document, &ImageDocument::orientationChanged);
  document.transform(ImageDocument::RotateClockwise);
  EXPECT_EQ(orientation.size(), 1);
  EXPECT_TRUE(gridChanges.isEmpty());
  EXPECT_TRUE(metadata.isEmpty());
  EXPECT_TRUE(state.isEmpty());
  block.store(true);
  QSignalSpy success(&document, &ImageDocument::pastedPathOpened);
  document.tryOpenPastedPath(url);
  ASSERT_TRUE(entered.tryAcquire(1, 1000));
  controller.moveSelection(static_cast<int>(GridNavigation::Move::Next));
  release.release();
  ASSERT_TRUE(QTest::qWaitFor([&] { return !ImageDocumentTestAccess::busy(document); }));
  document.tryOpenPastedPath(url);
  ASSERT_TRUE(entered.tryAcquire(1, 1000));
  controller.selectGridIndex(0);
  release.release();
  ASSERT_TRUE(QTest::qWaitFor([&] { return !ImageDocumentTestAccess::busy(document); }));
  EXPECT_EQ(success.count(), 0);
  EXPECT_TRUE(controller.gridMode());
  EXPECT_EQ(document.url(), url);
}

TEST(Document, SvgNeighborsAreDecodedOnlyOnForegroundSelection) {
  for (const auto* suffix : {"svg", "SVG"}) {
    const auto selected = QUrl::fromLocalFile(fixturePath("selected.png"));
    const auto neighbor = QUrl::fromLocalFile(fixturePath(QString("neighbor.%1").arg(suffix)));
    std::atomic_int calls{0};
    ImageDocument document(
        [&](const QUrl& url, const std::atomic_bool&) {
          if (url == neighbor) {
            ++calls;
          }
          return solidResult();
        },
        [&](const QUrl&, const ScanCancellation&) {
          return DirectoryResult{.urls = {selected, neighbor}, .error = {}};
        });
    document.open({selected});
    ASSERT_TRUE(QTest::qWaitFor([&] {
      return document.state() == ImageDocument::Ready && !document.scanning() &&
             !ImageDocumentTestAccess::busy(document);
    }));
    EXPECT_EQ(calls.load(), 0);
    document.next();
    ASSERT_TRUE(settled(document));
    EXPECT_EQ(document.url(), neighbor);
    EXPECT_EQ(calls.load(), 1);
  }
}

TEST(Document, PendingForegroundSurvivesFailedOrCancelledPaste) {
  const auto first = writeFixture("blocked.png", "first");
  const auto next = writeFixture("replacement.png", "second");
  const auto paste = writeFixture("invalid-paste.png", "bad");
  for (bool cancel : {false, true}) {
    QSemaphore entered;
    QSemaphore release;
    ImageDocument document(
        [&](const QUrl& url, const std::atomic_bool&) {
          if (url == first) {
            entered.release();
            release.acquire();
          }
          return url == paste ? DecodeResult{} : solidResult();
        },
        [](const QUrl& url, const ScanCancellation&) { return DirectoryResult{.urls = {url}, .error = {}}; });
    const auto unblock = qScopeGuard([&] { release.release(); });
    document.open({first});
    ASSERT_TRUE(entered.tryAcquire(1, 5000));
    document.open({next});
    document.tryOpenPastedPath(paste);
    if (cancel) {
      document.cancelPastedPath();
    }
    release.release();
    ASSERT_TRUE(QTest::qWaitFor([&] { return !ImageDocumentTestAccess::busy(document); }));
    EXPECT_EQ(document.state(), ImageDocument::Ready);
    EXPECT_EQ(document.url(), next);
  }
}
