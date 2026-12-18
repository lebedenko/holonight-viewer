#include "image_document.h"
#include "viewer_preferences.h"

#include <QCommandLineParser>
#include <QGuiApplication>
#include <QIcon>
#include <QQmlApplicationEngine>
#include <QTextStream>
#include <QTimer>

#include <HolonightFileBrowser/preview/image_limits.h>
#include <HolonightFileBrowser/preview_quick/thumbnail_provider.h>
#include <cstdlib>

int main(int argc, char* argv[]) {
  configureDecodeLimits();
  QGuiApplication app(argc, argv);
  QGuiApplication::setApplicationName(QStringLiteral("holonight-viewer"));
  QGuiApplication::setApplicationDisplayName(QStringLiteral("HoloNight Viewer"));
  QGuiApplication::setApplicationVersion(QStringLiteral(VIEWER_VERSION));
  QGuiApplication::setOrganizationDomain(QStringLiteral("holonight.org"));
  QGuiApplication::setDesktopFileName(QStringLiteral("org.holonight.Viewer"));
  QGuiApplication::setWindowIcon(QIcon::fromTheme(QStringLiteral("org.holonight.Viewer")));
  QCommandLineParser parser;
  parser.setApplicationDescription(
      QCoreApplication::translate("main", "HoloNight Viewer — open one local static image."));
  parser.addHelpOption();
  parser.addVersionOption();
  parser.addPositionalArgument(QStringLiteral("file"), QCoreApplication::translate("main", "Local image to open"),
                               QStringLiteral("[file]"));
  parser.addOption({QStringLiteral("image-runtime"), QStringLiteral("Explicit isolated image runtime directory"),
                    QStringLiteral("directory")});
  parser.addOption({QStringLiteral("experimental-isolated-svg"),
                    QStringLiteral("Render self-contained SVG viewports in the isolated image runtime")});
  parser.process(app);
  const auto arguments = parser.positionalArguments();
  const auto url = arguments.isEmpty() ? QUrl{} : commandLineUrl(arguments.first());
  if (arguments.size() > 1 || (!arguments.isEmpty() && !ImageDocument::isLocalUrl(url))) {
    QTextStream(stderr) << QCoreApplication::translate(
                               "main", "Open exactly one local image file. Remote URLs are not supported.")
                        << '\n';
    return EXIT_FAILURE;
  }
  QGuiApplication::setQuitOnLastWindowClosed(false);
  const auto runtime = parser.isSet("image-runtime")
                           ? HolonightFileBrowser::ImageRuntimeOptions{.directory = parser.value("image-runtime")}
                           : viewerImageRuntimeOptions();
  ImageDocument document(runtime, parser.isSet("experimental-isolated-svg"));
  QObject::connect(&app, &QGuiApplication::lastWindowClosed, &document, &ImageDocument::shutdown);
  QObject::connect(&document, &ImageDocument::shutdownFinished, &app, &QCoreApplication::quit);
  QObject::connect(&document, &ImageDocument::openingFailed, &app, [](const QString& fileName, const QString& error) {
    QTextStream(stderr) << QCoreApplication::translate("main", "Error opening %1: %2").arg(fileName, error) << '\n';
  });
  ViewerPreferences preferences;
  QQmlApplicationEngine engine;
  QObject::connect(
      &engine, &QQmlApplicationEngine::objectCreationFailed, &app, [] { QCoreApplication::exit(EXIT_FAILURE); },
      Qt::QueuedConnection);
  engine.addImageProvider(QStringLiteral("thumbnail"), new ThumbnailProvider(runtime));
  engine.setInitialProperties({
      {QStringLiteral("document"), QVariant::fromValue(&document)},
      {QStringLiteral("preferences"), QVariant::fromValue(&preferences)},
  });
  engine.loadFromModule("HolonightViewer", "Main");
  if (engine.rootObjects().isEmpty()) {
    return EXIT_FAILURE;
  }
  if (!arguments.isEmpty()) {
    QTimer::singleShot(0, &document, [&document, url] { document.open({url}); });
  }
  return QGuiApplication::exec();
}
