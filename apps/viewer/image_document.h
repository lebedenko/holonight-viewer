#pragma once

#include "animation_controller.h"
#include "clipboard_controller.h"
#include "directory_model.h"
#include "folder_grid_model.h"
#include "image_decoder.h"
#include "image_loader.h"
#include "image_orientation.h"
#include "information_section.h"

#include <QImage>
#include <QObject>
#include <QSet>
#include <QSvgRenderer>
#include <QUrl>
#include <QtQml/qqmlregistration.h>

#include <cstdint>
#include <memory>
#include <optional>

QUrl commandLineUrl(const QString& argument);

// Exposes QSvgRenderer as a property type to QML/qmllint without making it constructible there.
struct QSvgRendererForeign {
  Q_GADGET
  QML_FOREIGN(QSvgRenderer)
  QML_ANONYMOUS
};

// QObject owns identity and disables copying/moving.
// NOLINTNEXTLINE(cppcoreguidelines-special-member-functions)
class ImageDocument : public QObject {
  Q_OBJECT
  QML_ELEMENT
  QML_UNCREATABLE("Created by the application")
  Q_PROPERTY(int thumbnailGeneration READ thumbnailGeneration NOTIFY thumbnailGenerationChanged)
  Q_PROPERTY(int orientation READ orientation NOTIFY orientationChanged)
  Q_PROPERTY(QSize transformedDimensions READ transformedDimensions NOTIFY changed)
  Q_PROPERTY(QString localPath READ localPath NOTIFY changed)
  Q_PROPERTY(QUrl url READ url NOTIFY changed)
  Q_PROPERTY(QString folderName READ folderName NOTIFY changed)
  Q_PROPERTY(FolderGridModel* folder READ folder CONSTANT)
  Q_PROPERTY(QString formattedFileSize READ formattedFileSize NOTIFY changed)
  Q_PROPERTY(QString summaryLine READ summaryLine NOTIFY changed)
  Q_PROPERTY(QString transformedLine READ transformedLine NOTIFY changed)
  Q_PROPERTY(QString modifiedText READ modifiedText NOTIFY changed)
  Q_PROPERTY(QString displayPath READ displayPath NOTIFY changed)
  Q_PROPERTY(QList<InformationSection> informationSections READ informationSections NOTIFY changed)
  Q_PROPERTY(ClipboardController* clipboard READ clipboard CONSTANT)
  Q_PROPERTY(AnimationController* animation READ animation CONSTANT)
  Q_PROPERTY(State state READ state NOTIFY changed)
  Q_PROPERTY(QString fileName READ fileName NOTIFY changed)
  Q_PROPERTY(QString error READ error NOTIFY changed)
  Q_PROPERTY(QImage image READ image NOTIFY imageChanged)
  Q_PROPERTY(QSvgRenderer* svgRenderer READ svgRenderer NOTIFY changed)
  Q_PROPERTY(QSizeF svgSize READ svgSize NOTIFY changed)
  Q_PROPERTY(QImage previewImage READ previewImage NOTIFY previewImageChanged)
  Q_PROPERTY(int position READ position NOTIFY changed)
  Q_PROPERTY(int count READ count NOTIFY changed)
  Q_PROPERTY(bool scanning READ scanning NOTIFY changed)
  Q_PROPERTY(bool canPrevious READ canPrevious NOTIFY changed)
  Q_PROPERTY(bool canNext READ canNext NOTIFY changed)
  Q_PROPERTY(QString folderError READ folderError NOTIFY changed)
  Q_PROPERTY(QStringList nameFilters READ nameFilters CONSTANT)

 public:
  // Preserve the existing Qt-facing enum type and values.
  // NOLINTNEXTLINE(cppcoreguidelines-use-enum-class,performance-enum-size)
  enum State { Empty, Loading, Ready, Error };
  Q_ENUM(State)
  // NOLINTNEXTLINE(cppcoreguidelines-use-enum-class,performance-enum-size)
  enum TransformOperation { RotateClockwise = 1, RotateCounterclockwise = 3, FlipHorizontal = 4, FlipVertical = 6 };
  Q_ENUM(TransformOperation)
  using Decoder = ImageLoader::Decoder;
  struct PlaybackOptions {
    std::unique_ptr<PlaybackClock> clock = std::make_unique<QtPlaybackClock>();
    FrameSourceFactory source = [] { return makeGifFrameSource(viewerImageRuntimeOptions().directory); };
    AnimationController::Execution execution = AnimationController::Execution::Threaded;
    qint64 retained_bytes = 512 * 1024 * 1024;
  };
  explicit ImageDocument(QObject* parent = nullptr);
  explicit ImageDocument(const HolonightFileBrowser::ImageRuntimeOptions& runtime, QObject* parent = nullptr);
  ImageDocument(const HolonightFileBrowser::ImageRuntimeOptions& runtime, bool isolatedSvg, QObject* parent = nullptr);
  explicit ImageDocument(Decoder decoder, QObject* parent = nullptr);
  ImageDocument(Decoder decoder, DirectoryModel::Scanner scanner, QObject* parent = nullptr);
  ImageDocument(Decoder decoder, DirectoryModel::Scanner scanner, PlaybackOptions playback, QObject* parent = nullptr);
  ~ImageDocument() override;
  [[nodiscard]] int thumbnailGeneration() const { return thumbnail_generation_; }
  [[nodiscard]] int orientation() const { return orientation_; }
  [[nodiscard]] QSize transformedDimensions() const {
    return ImageOrientation::dimensions(orientation_, information_.decoded_size);
  }
  [[nodiscard]] QString localPath() const { return selected_url_.toLocalFile(); }
  [[nodiscard]] QUrl url() const { return selected_url_; }
  // The containing folder's name, or "/" for the root; empty without a document.
  [[nodiscard]] QString folderName() const;
  FolderGridModel* folder() { return &grid_model_; }
  [[nodiscard]] QString summaryLine() const;
  [[nodiscard]] QString transformedLine() const;
  [[nodiscard]] QString modifiedText() const;
  [[nodiscard]] QString displayPath() const;
  // Ordered values for Camera, Location and File; sections without lines are omitted.
  [[nodiscard]] QList<InformationSection> informationSections() const;
  [[nodiscard]] QString formattedFileSize() const;
  [[nodiscard]] const ImageInformation& information() const { return information_; }
  ClipboardController* clipboard() { return &clipboard_; }
  AnimationController* animation() { return &animation_; }
  Q_INVOKABLE void transform(int operation);
  Q_INVOKABLE void resetTransform();
  Q_INVOKABLE void copyImage();
  Q_INVOKABLE void copyPath();
  [[nodiscard]] State state() const { return state_; }
  [[nodiscard]] QString fileName() const { return file_name_; }
  [[nodiscard]] QString error() const { return error_; }
  [[nodiscard]] QImage image() const { return image_; }
  // Non-null only once a document has finished loading as SVG; the discriminator ImageCanvas paints against.
  [[nodiscard]] QSvgRenderer* svgRenderer() {
    return state_ == Ready && !svg_isolated_ && information_.format == QLatin1String("SVG") ? &svg_renderer_ : nullptr;
  }
  // Always a raster QImage: the decoded image for raster formats, or the worker-prepared bounded preview for SVG.
  [[nodiscard]] QImage previewImage() const { return image_.isNull() ? svg_preview_ : image_; }
  [[nodiscard]] QByteArray isolatedSvg() const {
    return state_ == Ready && svg_isolated_ && !stopping_ ? svg_data_ : QByteArray{};
  }
  void failIsolatedSvg(const QString& error);
  [[nodiscard]] QSizeF svgSize() const { return svg_size_; }
  [[nodiscard]] int position() const { return selected_index_ + 1; }
  [[nodiscard]] int count() const { return directory_.rowCount(); }
  [[nodiscard]] bool scanning() const { return directory_.scanning(); }
  [[nodiscard]] bool canPrevious() const { return !stopping_ && !scanning() && selected_index_ > 0; }
  [[nodiscard]] bool canNext() const {
    return !stopping_ && !scanning() && selected_index_ >= 0 && selected_index_ + 1 < count();
  }
  [[nodiscard]] QString folderError() const { return directory_.error(); }
  Q_INVOKABLE void previous();
  Q_INVOKABLE void next();
  Q_INVOKABLE void refresh();
  // Selects a file of the current listing without rescanning; ignored when it is unlisted or already selected.
  Q_INVOKABLE void openFromFolder(const QUrl& url);
  static QStringList nameFilters();
  static bool isLocalUrl(const QUrl& url);
  Q_INVOKABLE void open(const QList<QUrl>& urls);
  Q_INVOKABLE void shutdown();
  void tryOpenPastedPath(const QUrl& url);
  void cancelPastedPath();

 signals:
  void pastedPathOpened();
  void openingFailed(QString fileName, QString error);
  void changed();
  void imageChanged();
  void previewImageChanged();
  void thumbnailGenerationChanged();
  // A new animation frame is now image(); changed() is not emitted.
  void frameChanged();
  void orientationChanged();
  void shutdownStarted();
  void shutdownFinished();

 private:
  friend struct ImageDocumentTestAccess;
  friend class ImageCanvas;
  ImageDocument(const HolonightFileBrowser::ImageRuntimeOptions& runtime,
                std::shared_ptr<SvgRuntimeSelection> svgRuntime, QObject* parent);
  using Request = ImageLoader::Request;
  bool commitPastedPath(const Request& request, const DecodeResult& result);
  void complete(const Request& request, DecodeResult result);
  void applyDecoded(const Request& request, DecodeResult result);
  void select(const QUrl& url);
  void navigate(int direction);
  void maybePrefetch();
  enum class ShutdownParticipant : std::uint8_t { Loader, Directory, Clipboard, Animation };
  void participantFinished(ShutdownParticipant participant);
  ClipboardController clipboard_;
  AnimationController animation_;
  int thumbnail_generation_ = 0;
  int orientation_ = 0;
  ImageInformation information_;
  DirectoryModel directory_;
  FolderGridModel grid_model_{&directory_};
  QUrl selected_url_;
  int selected_index_ = -1;
  int direction_ = 1;
  quint64 prefetched_selection_ = 0;
  quint64 cache_epoch_ = 0;
  QSet<ShutdownParticipant> pending_shutdown_;
  ImageLoader loader_;
  quint64 request_id_ = 0;
  bool stopping_ = false;
  State state_ = Empty;
  QString file_name_;
  QString error_;
  QImage image_;
  QImage svg_preview_;
  QByteArray svg_data_;
  QSizeF svg_size_;
  bool svg_local_images_ = false;
  bool svg_isolated_ = false;
  std::shared_ptr<SvgRuntimeSelection> svg_runtime_;
  QSvgRenderer svg_renderer_;
};
