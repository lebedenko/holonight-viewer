#include "image_canvas.h"
#include "image_document.h"

#include <QClipboard>
#include <QDeadlineTimer>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImageReader>
#include <QMimeData>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QSet>
#include <QTemporaryDir>
#include <QTextStream>
#include <QThread>
#include <QTimer>

#include <HolonightFileBrowser/preview/image_limits.h>
#include <HolonightFileBrowser/preview_quick/thumbnail_provider.h>
#include <algorithm>
#include <array>
#include <cstring>

namespace {
bool requiredDecodersAvailable() {
  const std::array required{"png", "jpeg", "bmp", "webp", "gif", "tif", "tiff"};
  return std::ranges::all_of(required, [](const char* format) {
    if (!QImageReader::supportedImageFormats().contains(format)) {
      QTextStream(stderr) << "Missing required decoder: " << format << '\n';
      return false;
    }
    return true;
  });
}
// The GIF fixtures must be readable as sequences with the delays and loop counts they were generated with.
bool gifFixturesReadable(const QString& directory) {
  struct Expected {
    const char* name;
    std::array<int, 2> delays;
    int loopCount;
  };
  for (const auto& [name, delays, loopCount] : {
           Expected{.name = "sample.gif", .delays = {100, 200}, .loopCount = -1},
           Expected{.name = "gif87a.gif", .delays = {100, 100}, .loopCount = 0},
           Expected{.name = "transparent.gif", .delays = {100, 200}, .loopCount = 2},
       }) {
    QImageReader reader(directory + "/" + name);
    if (!reader.canRead() || reader.imageCount() != 2 || reader.loopCount() != loopCount) {
      QTextStream(stderr) << "Unreadable GIF sequence: " << name << '\n';
      return false;
    }
    for (const int delay : delays) {
      if (reader.read().isNull() || reader.nextImageDelay() != delay) {
        QTextStream(stderr) << "Unexpected GIF frame or delay: " << name << '\n';
        return false;
      }
    }
  }
  return true;
}
bool matchesFixture(const QImage& image, const QString& extension) {
  if (extension == "jpg") {
    return image.size() == QSize(20, 40);
  }
  const bool opaque = extension == "bmp" || extension == "gif";
  return image.size() == QSize(1, 1) && image.pixelColor(0, 0) == QColor(255, 0, 0, opaque ? 255 : 128);
}
bool renderedFixture(QQmlApplicationEngine& engine, bool first) {
  auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
  auto* canvas = window != nullptr ? window->findChild<ImageCanvas*>(QStringLiteral("imageCanvas")) : nullptr;
  const auto rendered = window != nullptr ? window->grabWindow() : QImage{};
  if (canvas == nullptr || rendered.isNull() || canvas->image().isNull()) {
    QTextStream(stderr) << "Missing rendered Viewer output\n";
    return false;
  }
  if (first) {
    const auto center = canvas->mapToScene(canvas->imageRect().center()) * window->devicePixelRatio();
    const auto pixel = rendered.pixelColor(center.toPoint());
    if (pixel.red() < pixel.green() + 50) {
      QTextStream(stderr) << "PNG was not painted on the Viewer canvas\n";
      return false;
    }
  }

  return true;
}
// Drive the installed document and canvas while waiting for asynchronous host work.
bool waitUntil(const auto& predicate) {
  const QDeadlineTimer deadline(20000);
  while (!predicate() && !deadline.hasExpired()) {
    QCoreApplication::processEvents();
    QThread::msleep(2);
  }
  return predicate();
}

QByteArray readBytes(const QString& path) {
  QFile file(path);
  return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}

QSet<QString> workerScopes() {
  QSet<QString> scopes;
  QDirIterator entries("/sys/fs/cgroup", {"holonight-images-*.scope"}, QDir::Dirs, QDirIterator::Subdirectories);
  while (entries.hasNext()) {
    scopes.insert(entries.next());
  }
  return scopes;
}

bool scopeHasStoppedWorker(const QString& scope) {
  for (const auto& pid : readBytes(scope + "/cgroup.procs").simplified().split(' ')) {
    for (const auto& line : readBytes("/proc/" + QString::fromLatin1(pid) + "/status").split('\n')) {
      if (line.startsWith("State:") && line.contains("T (stopped)")) {
        return true;
      }
    }
  }
  return false;
}

bool openReady(ImageDocument& document, const QString& path) {
  document.open({QUrl::fromLocalFile(path)});
  if (waitUntil([&] { return document.state() == ImageDocument::Ready || document.state() == ImageDocument::Error; }) &&
      document.state() == ImageDocument::Ready) {
    return true;
  }
  QTextStream(stderr) << "Still frame failed: " << document.error() << '\n';
  return false;
}

bool verifySvg(ImageDocument& document, QQmlApplicationEngine& engine, bool linked) {
  QTemporaryDir directory;
  if (!directory.isValid()) {
    return false;
  }
  QFile file(directory.filePath("sample.svg"));
  QByteArray bytes = R"(<svg xmlns="http://www.w3.org/2000/svg" width="40" height="20">
    <rect width="40" height="20" fill="#00ff00"/></svg>)";
  if (linked) {
    QImage tile(40, 20, QImage::Format_RGB32);
    tile.fill(Qt::green);
    if (!tile.save(directory.filePath("tile.png"))) {
      return false;
    }
    bytes.replace("<rect", "<image href='tile.png'");
  }
  if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size()) {
    return false;
  }
  file.close();
  auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
  auto* canvas = window != nullptr ? window->findChild<ImageCanvas*>("imageCanvas") : nullptr;
  if (canvas == nullptr || !openReady(document, file.fileName()) || !document.isolatedSvg() ||
      document.isolatedSvg()->bytes != bytes || document.previewImage().size() != QSize(256, 128) ||
      document.previewImage().pixelColor(128, 64) != QColor(Qt::green)) {
    return false;
  }
  if (!waitUntil([&] {
        const auto frame = window->grabWindow();
        const auto center = canvas->mapToScene(canvas->imageRect().center()) * window->devicePixelRatio();
        return frame.valid(center.toPoint()) && frame.pixelColor(center.toPoint()) == QColor(Qt::green);
      })) {
    return false;
  }
  auto* clipboard = QGuiApplication::clipboard();
  clipboard->clear();
  document.copyImage();
  if (!waitUntil([&] { return !document.clipboard()->busy(); }) || clipboard->mimeData() == nullptr) {
    return false;
  }
  const auto image = QImage::fromData(clipboard->mimeData()->data("image/png"), "PNG");
  return image.size() == QSize(40, 20) && image.pixelColor(20, 10) == QColor(Qt::green);
}

bool verifyGifPixels(ImageDocument& document, ImageCanvas& canvas, const QString& fixture) {
  QSet<int> seen;
  bool exact = true;
  const auto matches = [&](int index) {
    const auto image = canvas.image().convertToFormat(QImage::Format_RGBA8888_Premultiplied);
    const auto expected = readBytes(fixture + "/0-" + QString::number(index) + "-expected.rgba");
    return image.size() == QSize(3, 2) && image.sizeInBytes() == expected.size() &&
           std::memcmp(image.constBits(), expected.constData(), static_cast<size_t>(expected.size())) == 0;
  };
  QObject observations;
  QObject::connect(&document, &ImageDocument::frameChanged, &observations, [&] {
    const int index = document.animation()->frameIndex();
    const bool match = matches(index);
    QTextStream(stdout) << "Canvas frame " << index << ": " << (match ? "exact RGBA match" : "pixel mismatch") << '\n';
    exact &= match;
    seen.insert(index);
  });
  if (!openReady(document, fixture + "/fixture.gif")) {
    return false;
  }
  const bool initial = matches(0);
  QTextStream(stdout) << "Still canvas frame: " << (initial ? "exact RGBA match" : "pixel mismatch") << '\n';
  return waitUntil([&] {
           return document.animation()->frameCount() == 3 || !document.animation()->failureNotice().isEmpty();
         }) &&
         exact && (initial || seen.contains(0)) && seen.contains(1) && seen.contains(2);
}

bool verifyGifCancellation(ImageDocument& document, const QString& fixture, bool navigate, const bool& closed) {
  const auto before = workerScopes();
  int frameChanges = 0;
  QObject observations;
  QObject::connect(&document, &ImageDocument::frameChanged, &observations, [&] { ++frameChanges; });
  if (!openReady(document, fixture)) {
    return false;
  }
  QString activeScope;
  if (!waitUntil([&] {
        for (const auto& scope : workerScopes() - before) {
          if (scopeHasStoppedWorker(scope)) {
            activeScope = scope;
            return true;
          }
        }
        return !document.animation()->failureNotice().isEmpty();
      }) ||
      activeScope.isEmpty()) {
    QTextStream(stderr) << "No GIF worker stopped during a scanline read\n";
    return false;
  }
  QTextStream(stdout) << "Scanline pause observed in " << activeScope << '\n';
  if (navigate) {
    document.open({QUrl::fromLocalFile(QFileInfo(fixture).absolutePath() + "/sample.png")});
  } else {
    document.shutdown();
  }
  const bool passed =
      waitUntil([&] {
        return (!QFileInfo::exists(activeScope) ||
                readBytes(activeScope + "/cgroup.events").split('\n').contains("populated 0")) &&
               (navigate ? document.fileName() == "sample.png" && document.state() == ImageDocument::Ready : closed);
      }) &&
      frameChanges == 0;
  QTextStream(stdout) << (passed ? "Worker scope retired and pending frame discarded" : "Cancellation check failed")
                      << '\n';
  return passed;
}

bool verifyGif(ImageDocument& document, QQmlApplicationEngine& engine, const QString& mode, const QString& fixture) {
  auto* canvas = engine.rootObjects().first()->findChild<ImageCanvas*>("imageCanvas");
  if (canvas == nullptr) {
    return false;
  }
  bool closed = false;
  QObject observations;
  QObject::connect(&document, &ImageDocument::shutdownFinished, &observations, [&] { closed = true; });
  bool passed = false;
  if (mode == "--gif-pixels") {
    passed = verifyGifPixels(document, *canvas, fixture);
  } else {
    passed = verifyGifCancellation(document, fixture, mode == "--gif-navigate", closed);
  }
  if (!closed) {
    document.shutdown();
    passed &= waitUntil([&] { return closed; });
  }
  if (!passed) {
    QTextStream(stderr) << "GIF acceptance failed: " << mode << ' ' << fixture << ' '
                        << document.animation()->failureNotice() << '\n';
  }
  return passed;
}

int verifyFormats(ImageDocument& document, QQmlApplicationEngine& engine, const QString& fixtures,
                  QGuiApplication& app) {
  const QStringList extensions{"png", "jpg", "bmp", "webp", "gif", "tif"};
  int index = 0;
  QObject::connect(&document, &ImageDocument::changed, &app, [&] {
    // Directory and clipboard updates share this signal; consume each file once.
    if (index >= extensions.size() || document.fileName() != "sample." + extensions.at(index)) {
      return;
    }
    if (document.state() == ImageDocument::Error) {
      QTextStream(stderr) << document.error() << '\n';
      QCoreApplication::exit(1);
    } else if (document.state() == ImageDocument::Ready) {
      const auto& extension = extensions.at(index);
      const auto image = document.image();
      if (!matchesFixture(image, extension)) {
        QCoreApplication::exit(1);
        return;
      }
      QTextStream(stdout) << "Decoded " << extension << ": " << image.width() << 'x' << image.height() << '\n';
      ++index;
      QTimer::singleShot(100, &app, [&] {
        if (!renderedFixture(engine, index == 1)) {
          QCoreApplication::exit(1);
          return;
        }
        if (index == extensions.size()) {
          QCoreApplication::quit();
        } else {
          document.open({QUrl::fromLocalFile(fixtures + "/sample." + extensions.at(index))});
        }
      });
    }
  });
  QTimer::singleShot(100, &app, [&] { document.open({QUrl::fromLocalFile(fixtures + "/sample.png")}); });
  QTimer::singleShot(120000, &app, [&] { QCoreApplication::exit(1); });
  return QGuiApplication::exec();
}
}  // namespace

int main(int argc, char* argv[]) {
  configureDecodeLimits();
  QGuiApplication app(argc, argv);
  const auto args = QCoreApplication::arguments();
  const bool portable = args.size() == 2 && args.at(1) == "--portable";
  const auto mode = args.value(1);
  const bool gif = args.size() == 4 && (mode == "--gif-pixels" || mode == "--gif-navigate" || mode == "--gif-shutdown");
  if (!portable && !gif && args.size() != 3) {
    return 2;
  }
  if (!requiredDecodersAvailable()) {
    return 1;
  }
  if (!portable && !gif && !gifFixturesReadable(args.at(1))) {
    return 1;
  }
  const HolonightFileBrowser::ImageRuntimeOptions runtime{.directory = portable ? QString{} : args.last()};
  ImageDocument document(runtime);
  QQmlApplicationEngine engine;
  engine.addImageProvider(QStringLiteral("thumbnail"), new ThumbnailProvider(runtime));
  engine.setInitialProperties({{QStringLiteral("document"), QVariant::fromValue(&document)}});
  engine.loadFromModule("HolonightViewer", "Main");
  if (engine.rootObjects().isEmpty() || document.state() != ImageDocument::Empty) {
    return 1;
  }
  if (portable) {
    return 0;
  }
  if (gif) {
    return verifyGif(document, engine, mode, args.at(2)) ? 0 : 1;
  }
  if (!verifySvg(document, engine, false) || !verifySvg(document, engine, true)) {
    QTextStream(stderr) << "SVG acceptance failed: " << document.error() << '\n';
    return 1;
  }
  QTextStream(stdout) << "Isolated SVG preview, canvas and clipboard passed\n";
  return verifyFormats(document, engine, args.at(1), app);
}
