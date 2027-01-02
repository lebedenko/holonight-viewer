#include "image_document.h"

#include "image_formats.h"
#include "image_information_formatter.h"
#include "local_url.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStringList>

#include <utility>

QUrl commandLineUrl(const QString& argument) {
  const QFileInfo local(argument);
  if (local.exists()) {
    return QUrl::fromLocalFile(local.absoluteFilePath());
  }
  QUrl parsed(argument, QUrl::StrictMode);
  if (!parsed.scheme().isEmpty()) {
    return parsed;
  }
  return QUrl::fromLocalFile(QDir::current().absoluteFilePath(argument));
}

ImageDocument::ImageDocument(QObject* parent) : ImageDocument(viewerImageRuntimeOptions(), parent) {}
ImageDocument::ImageDocument(const HolonightFileBrowser::ImageRuntimeOptions& runtime, QObject* parent)
    : ImageDocument(runtime, std::make_shared<SvgRuntimeSelection>(runtime.directory), parent) {}

ImageDocument::ImageDocument(const HolonightFileBrowser::ImageRuntimeOptions& runtime,
                             std::shared_ptr<SvgRuntimeSelection> svgRuntime, QObject* parent)
    : ImageDocument(
          [runtime, svgRuntime](const QUrl& url, const std::atomic_bool& cancelled) {
            return decodeImageWithRuntime(url, cancelled, runtime, svgRuntime.get());
          },
          scanDirectory, PlaybackOptions{.source = [runtime] { return makeGifFrameSource(runtime.directory); }},
          parent) {
  svg_runtime_ = std::move(svgRuntime);
}

ImageDocument::ImageDocument(Decoder decoder, QObject* parent)
    : ImageDocument(std::move(decoder), scanDirectory, parent) {}

ImageDocument::ImageDocument(Decoder decoder, DirectoryModel::Scanner scanner, QObject* parent)
    : ImageDocument(std::move(decoder), std::move(scanner), PlaybackOptions{}, parent) {}

ImageDocument::ImageDocument(Decoder decoder, DirectoryModel::Scanner scanner, PlaybackOptions playback,
                             QObject* parent)
    : QObject(parent),
      animation_(std::move(playback.clock), std::move(playback.source), playback.execution),
      directory_(std::move(scanner)),
      loader_(std::move(decoder), playback.retained_bytes) {
  connect(&loader_, &ImageLoader::completed, this, &ImageDocument::complete);
  connect(&loader_, &ImageLoader::shutdownFinished, this, [this] { participantFinished(ShutdownParticipant::Loader); });
  connect(&directory_, &DirectoryModel::shutdownFinished, this,
          [this] { participantFinished(ShutdownParticipant::Directory); });
  connect(&directory_, &DirectoryModel::changed, this, [this] {
    selected_index_ = directory_.indexOf(selected_url_);
    emit directoryChanged();
    emit browsingChanged();
    emit changed();
    maybePrefetch();
  });
  connect(&clipboard_, &ClipboardController::shutdownFinished, this,
          [this] { participantFinished(ShutdownParticipant::Clipboard); });
  connect(&animation_, &AnimationController::shutdownFinished, this,
          [this] { participantFinished(ShutdownParticipant::Animation); });
  // The displayed frame replaces image_ without a changed(): only the canvas needs to repaint.
  connect(&animation_, &AnimationController::frameReady, this, [this](const QImage& frame) {
    if (state_ == Ready) {
      image_ = frame;
      emit imageChanged();
      emit previewImageChanged();
      emit frameChanged();
    }
  });
}

ImageDocument::~ImageDocument() = default;

bool ImageDocument::isLocalUrl(const QUrl& url) {
  return url.isValid() && url.isLocalFile() && url.host().isEmpty() && !url.toLocalFile().isEmpty() &&
         !url.hasQuery() && !url.hasFragment();
}

QStringList ImageDocument::nameFilters() {
  QStringList patterns;
  for (const auto& format : viewerImageSuffixes()) {
    patterns.append("*." + format);
  }
  // SVG support is independent of the QImageReader plugins.
  patterns.append(QStringLiteral("*.svg"));
  patterns.sort();
  patterns.removeDuplicates();
  return {tr("Images (%1)").arg(patterns.join(' ')), tr("All files (*)")};
}

void ImageDocument::open(const QList<QUrl>& urls) {
  cancelPastedPath();
  if (stopping_) {
    return;
  }
  ++cache_epoch_;
  ++thumbnail_generation_;
  emit thumbnailGenerationChanged();
  direction_ = 1;
  if (urls.size() != 1 || !isLocalUrl(urls.first())) {
    ++request_id_;
    loader_.cancel();
    clearContent();
    selected_url_ = QUrl{};
    selected_index_ = -1;
    file_name_.clear();
    state_ = Error;
    error_ = tr("Open exactly one local image file. Remote URLs are not supported.");
    emit openingFailed(file_name_, error_);
    directory_.clear();
    emit selectionChanged();
    emit stateChanged();
    emit informationChanged();
    emit orientationChanged();
    emit imageChanged();
    emit previewImageChanged();
    emit changed();
    return;
  }
  const auto url = normalizedLocalUrl(urls.first());
  select(url, directory_.indexOf(url));
  directory_.scan(selected_url_);
}

void ImageDocument::cancelPastedPath() {
  ++tentative_id_;
  loader_.cancelTentative();
}

void ImageDocument::tryOpenPastedPath(const QUrl& url) {
  cancelPastedPath();
  if (stopping_ || !isLocalUrl(url)) {
    return;
  }
  loader_.submit({
      .request_id = tentative_id_,
      .url = normalizedLocalUrl(url),
      .cache_epoch = cache_epoch_,
      .kind = ImageLoader::Kind::Tentative,
  });
}

void ImageDocument::clearContent() {
  animation_.stop();
  orientation_ = 0;
  information_ = {};
  sections_.reset();
  image_ = {};
  svg_preview_ = {};
  svg_data_.reset();
  svg_size_ = {};
  error_.clear();
}

void ImageDocument::beginSelection(const QUrl& url, int index) {
  const bool changedUrl = url != selected_url_;
  const bool changedIndex = index != selected_index_;
  const bool changedState = state_ != Loading;
  clearContent();
  selected_url_ = url;
  selected_index_ = index;
  file_name_ = url.fileName();
  state_ = Loading;
  if (changedUrl) {
    emit selectionChanged();
  }
  if (changedIndex) {
    emit browsingChanged();
  }
  if (changedState) {
    emit stateChanged();
  }
  emit informationChanged();
  emit orientationChanged();
  emit imageChanged();
  emit previewImageChanged();
  emit changed();
}

void ImageDocument::select(const QUrl& url, int index) {
  ++request_id_;
  loader_.submit({.request_id = request_id_, .url = url, .cache_epoch = cache_epoch_});
  beginSelection(url, index);
}

void ImageDocument::navigate(int direction) {
  cancelPastedPath();
  if ((direction < 0 && !canPrevious()) || (direction > 0 && !canNext())) {
    return;
  }
  direction_ = direction;
  const int index = selected_index_ + direction;
  select(directory_.urlAt(index), index);
}
void ImageDocument::previous() { navigate(-1); }
void ImageDocument::next() { navigate(1); }
QString ImageDocument::folderName() const {
  if (selected_url_.isEmpty()) {
    return {};
  }
  const auto name = QFileInfo(localPath()).absoluteDir().dirName();
  return name.isEmpty() ? QStringLiteral("/") : name;
}

void ImageDocument::openFromFolder(const QUrl& url) {
  cancelPastedPath();
  const int index = directory_.indexOf(url);
  if (stopping_ || url == selected_url_ || index < 0) {
    return;
  }
  select(url, index);
}

void ImageDocument::refresh() {
  cancelPastedPath();
  if (stopping_ || selected_url_.isEmpty()) {
    return;
  }
  ++cache_epoch_;
  ++thumbnail_generation_;
  emit thumbnailGenerationChanged();
  select(selected_url_, selected_index_);
  directory_.scan(selected_url_);
}

bool ImageDocument::commitPastedPath(const Request& request, const DecodeResult& result) {
  if (request.request_id != tentative_id_ || !result.successful()) {
    return false;
  }
  ++request_id_;
  direction_ = 1;
  // Reset the canvas even when the validated replacement has the same dimensions.
  beginSelection(request.url, -1);
  ++cache_epoch_;
  ++thumbnail_generation_;
  emit thumbnailGenerationChanged();
  loader_.retainTentative(request, result, cache_epoch_);
  return true;
}

void ImageDocument::applyDecoded(DecodeResult result) {
  const bool success = result.successful();
  information_ = std::move(result.information);
  sections_.reset();
  image_ = std::move(result.image);
  svg_preview_ = std::move(result.svg_preview);
  svg_data_ = std::move(result.svg_data);
  svg_size_ = result.svg_size;

  if (result.runtime != HolonightImages::RuntimeStatus::Success) {
    error_ = HolonightFileBrowser::imageRuntimeError(result.runtime);
  } else {
    error_ = result.outcome && result.outcome != HolonightImages::Outcome::Success ? rasterError(*result.outcome)
                                                                                   : std::move(result.error);
  }

  state_ = success ? Ready : Error;
  if (state_ == Error && error_.isEmpty()) {
    error_ = tr("The image could not be decoded.");
  }
  if (state_ == Error) {
    image_ = {};
    svg_data_.reset();
    svg_size_ = {};
    svg_preview_ = {};
    emit openingFailed(file_name_, error_);
  }
  emit stateChanged();
  emit informationChanged();
  emit orientationChanged();
  emit imageChanged();
  emit previewImageChanged();
  emit changed();
  if (state_ == Ready && information_.format == QLatin1String("GIF")) {
    animation_.start(localPath(), image_);
  }
}

void ImageDocument::complete(const Request& request, DecodeResult result) {
  if (stopping_) {
    return;
  }
  if (request.kind == ImageLoader::Kind::Tentative && !commitPastedPath(request, result)) {
    maybePrefetch();
    return;
  }
  if ((request.kind == ImageLoader::Kind::Tentative ||
       (request.kind == ImageLoader::Kind::Foreground && request.request_id == request_id_)) &&
      !result.cancelled()) {
    applyDecoded(std::move(result));
  }
  if (request.kind == ImageLoader::Kind::Tentative) {
    directory_.scan(selected_url_);
    emit pastedPathOpened();
  }
  maybePrefetch();
}

void ImageDocument::maybePrefetch() {
  if (stopping_ || loader_.busy() || loader_.hasPending() || scanning() || state_ == Loading || selected_index_ < 0 ||
      prefetched_selection_ == request_id_) {
    return;
  }
  prefetched_selection_ = request_id_;
  const auto neighbor = directory_.urlAt(selected_index_ + direction_);
  if (neighbor.isEmpty() ||
      QFileInfo(neighbor.toLocalFile()).suffix().compare(QLatin1String("svg"), Qt::CaseInsensitive) == 0) {
    return;
  }
  loader_.submit(
      {.request_id = request_id_, .url = neighbor, .cache_epoch = cache_epoch_, .kind = ImageLoader::Kind::Prefetch});
}

void ImageDocument::participantFinished(ShutdownParticipant participant) {
  if (stopping_ && pending_shutdown_.remove(participant) && pending_shutdown_.isEmpty()) {
    emit shutdownFinished();
  }
}

void ImageDocument::failIsolatedSvg(const QString& error) {
  if (!isolatedSvg()) {
    return;
  }
  error_ = error;
  state_ = Error;
  svg_data_.reset();
  svg_preview_ = {};
  svg_size_ = {};
  emit openingFailed(file_name_, error_);
  emit stateChanged();
  emit previewImageChanged();
  emit changed();
}

void ImageDocument::shutdown() {
  if (stopping_) {
    return;
  }
  stopping_ = true;
  svg_data_.reset();
  ++request_id_;
  emit shutdownStarted();
  pending_shutdown_ = {
      ShutdownParticipant::Loader,
      ShutdownParticipant::Directory,
      ShutdownParticipant::Clipboard,
      ShutdownParticipant::Animation,
  };
  loader_.shutdown();
  clipboard_.shutdown();
  animation_.shutdown();
  directory_.shutdown();
}

void ImageDocument::transform(int operation) {
  if (state_ != Ready || stopping_ || operation < 0 || operation > 7) {
    return;
  }
  applyTransform(static_cast<TransformOperation>(operation));
}
void ImageDocument::applyTransform(TransformOperation operation) {
  const auto next = ImageOrientation::compose(orientation_, static_cast<int>(operation));
  if (next == orientation_) {
    return;
  }
  orientation_ = next;
  emit orientationChanged();
  emit changed();
}
void ImageDocument::resetTransform() {
  if (state_ != Ready || stopping_ || orientation_ == 0) {
    return;
  }
  orientation_ = 0;
  emit orientationChanged();
  emit changed();
}
void ImageDocument::copyImage() {
  if (state_ == Ready && !stopping_) {
    if (information_.format == QLatin1String("SVG")) {
      clipboard_.copySvg(
          {
              .source = svg_data_,
              .intrinsic_size = svg_size_,
              .runtime = svg_runtime_,
          },
          orientation_, file_name_);
    } else {
      clipboard_.copyImage(image_, orientation_, file_name_);
    }
  }
}
void ImageDocument::copyPath() {
  if (!stopping_) {
    clipboard_.copyPath(localPath());
  }
}
QList<InformationSection> ImageDocument::informationSections() const {
  if (!sections_) {
    sections_ = formatInformationSections(information_, localPath());
  }
  return *sections_;
}

// The formatter always places File last when present.
InformationSection ImageDocument::fileSection() const {
  const auto sections = informationSections();
  return !sections.isEmpty() && sections.last().key == QLatin1String("File") ? sections.last() : InformationSection{};
}

QList<InformationSection> ImageDocument::textSections() const {
  auto sections = informationSections();
  if (!sections.isEmpty() && sections.constLast().key == QLatin1String("File")) {
    sections.removeLast();
  }
  return sections;
}

QString ImageDocument::formattedFileSize() const { return formatFileSize(information_.encoded_size); }

QString ImageDocument::summaryLine() const {
  return formatSummaryLine(information_.format, information_.decoded_size, information_.encoded_size);
}
QString ImageDocument::transformedLine() const {
  return formatTransformedLine(information_.decoded_size, transformedDimensions());
}
QString ImageDocument::modifiedText() const { return formatModifiedText(information_.modified); }
QString ImageDocument::displayPath() const { return abbreviateHomePath(localPath()); }
