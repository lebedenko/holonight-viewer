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
#include <QUrl>
#include <QtQml/qqmlregistration.h>

#include <cstdint>
#include <memory>
#include <optional>

QUrl commandLineUrl(const QString& argument);

// QObject owns identity and disables copying/moving.
// NOLINTNEXTLINE(cppcoreguidelines-special-member-functions)
class ImageDocument : public QObject {
  Q_OBJECT
  QML_ELEMENT
  QML_UNCREATABLE("Created by the application")
  Q_PROPERTY(int thumbnailGeneration READ thumbnailGeneration NOTIFY thumbnailGenerationChanged)
  Q_PROPERTY(int orientation READ orientation NOTIFY orientationChanged)
  Q_PROPERTY(QSize transformedDimensions READ transformedDimensions NOTIFY orientationChanged)
  Q_PROPERTY(QString localPath READ localPath NOTIFY selectionChanged)
  Q_PROPERTY(QUrl url READ url NOTIFY selectionChanged)
  Q_PROPERTY(QString folderName READ folderName NOTIFY selectionChanged)
  Q_PROPERTY(FolderGridModel* folder READ folder CONSTANT)
  Q_PROPERTY(QString formattedFileSize READ formattedFileSize NOTIFY informationChanged)
  Q_PROPERTY(QString summaryLine READ summaryLine NOTIFY informationChanged)
  Q_PROPERTY(QString transformedLine READ transformedLine NOTIFY orientationChanged)
  Q_PROPERTY(QString modifiedText READ modifiedText NOTIFY informationChanged)
  Q_PROPERTY(QString displayPath READ displayPath NOTIFY selectionChanged)
  Q_PROPERTY(QList<InformationSection> informationSections READ informationSections NOTIFY informationChanged)
  Q_PROPERTY(InformationSection fileSection READ fileSection NOTIFY informationChanged)
  Q_PROPERTY(QList<InformationSection> textSections READ textSections NOTIFY informationChanged)
  Q_PROPERTY(ClipboardController* clipboard READ clipboard CONSTANT)
  Q_PROPERTY(AnimationController* animation READ animation CONSTANT)
  Q_PROPERTY(State state READ state NOTIFY stateChanged)
  Q_PROPERTY(QString fileName READ fileName NOTIFY selectionChanged)
  Q_PROPERTY(QString error READ error NOTIFY stateChanged)
  Q_PROPERTY(QImage image READ image NOTIFY imageChanged)
  Q_PROPERTY(QImage previewImage READ previewImage NOTIFY previewImageChanged)
  Q_PROPERTY(int position READ position NOTIFY browsingChanged)
  Q_PROPERTY(int count READ count NOTIFY browsingChanged)
  Q_PROPERTY(bool scanning READ scanning NOTIFY browsingChanged)
  Q_PROPERTY(bool canPrevious READ canPrevious NOTIFY browsingChanged)
  Q_PROPERTY(bool canNext READ canNext NOTIFY browsingChanged)
  Q_PROPERTY(QString folderError READ folderError NOTIFY browsingChanged)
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
  [[nodiscard]] InformationSection fileSection() const;
  [[nodiscard]] QList<InformationSection> textSections() const;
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
  // Always a raster QImage: the decoded image for raster formats, or the worker-prepared bounded preview for SVG.
  [[nodiscard]] QImage previewImage() const { return image_.isNull() ? svg_preview_ : image_; }
  [[nodiscard]] HolonightFileBrowser::SvgSourcePtr isolatedSvg() const {
    return state_ == Ready && !stopping_ ? svg_data_ : nullptr;
  }
  [[nodiscard]] std::shared_ptr<SvgRuntimeSelection> viewportRuntime() const { return svg_runtime_; }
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
  void selectionChanged();
  void stateChanged();
  void informationChanged();
  void browsingChanged();
  void directoryChanged();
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
  ImageDocument(const HolonightFileBrowser::ImageRuntimeOptions& runtime,
                std::shared_ptr<SvgRuntimeSelection> svgRuntime, QObject* parent);
  using Request = ImageLoader::Request;
  bool commitPastedPath(const Request& request, const DecodeResult& result);
  void complete(const Request& request, DecodeResult result);
  void applyDecoded(DecodeResult result);
  void applyTransform(TransformOperation operation);
  void clearContent();
  void beginSelection(const QUrl& url, int index);
  void select(const QUrl& url, int index);
  void navigate(int direction);
  void maybePrefetch();
  enum class ShutdownParticipant : std::uint8_t { Loader, Directory, Clipboard, Animation };
  void participantFinished(ShutdownParticipant participant);
  ClipboardController clipboard_;
  AnimationController animation_;
  int thumbnail_generation_ = 0;
  int orientation_ = 0;
  ImageInformation information_;
  mutable std::optional<QList<InformationSection>> sections_;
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
  quint64 tentative_id_ = 0;
  bool stopping_ = false;
  State state_ = Empty;
  QString file_name_;
  QString error_;
  QImage image_;
  QImage svg_preview_;
  HolonightFileBrowser::SvgSourcePtr svg_data_;
  QSizeF svg_size_;
  std::shared_ptr<SvgRuntimeSelection> svg_runtime_;
};
