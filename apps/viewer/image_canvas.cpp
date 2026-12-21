#include "image_canvas.h"

#include "image_orientation.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QEvent>
#include <QPainter>
#include <QQuickWindow>
#include <QtMath>

#include <HolonightFileBrowser/preview/svg_helper.h>
#include <algorithm>
#include <cmath>

namespace {
std::atomic_bool& viewportCleanupFailed() {
  static std::atomic_bool failed{false};
  return failed;
}
}  // namespace

ImageCanvas::ImageCanvas(QQuickItem* parent) : QQuickPaintedItem(parent) {
  QCoreApplication::instance()->installEventFilter(this);
  viewport_timer_.setSingleShot(true);
  viewport_timer_.setTimerType(Qt::PreciseTimer);
  connect(&viewport_timer_, &QTimer::timeout, this, &ImageCanvas::launchViewport);
  connect(this, &QQuickItem::visibleChanged, this, [this] { requestViewport(0); });
}

ImageCanvas::~ImageCanvas() {
  viewport_cancelled_.store(true);
  if (viewport_thread_ != nullptr) {
    viewport_thread_->wait();
  }
}

void ImageCanvas::setViewportDocument(ImageDocument* document) {
  if (viewport_document_ == document) {
    return;
  }
  if (viewport_document_ != nullptr) {
    disconnect(viewport_document_, nullptr, this, nullptr);
  }
  viewport_document_ = document;
  if (document != nullptr) {
    connect(document, &ImageDocument::changed, this, &ImageCanvas::syncViewportDocument);
    connect(document, &ImageDocument::shutdownStarted, this, &ImageCanvas::syncViewportDocument);
    connect(document, &QObject::destroyed, this, [this] { setViewportDocument(nullptr); });
  }
  syncViewportDocument();
  emit viewportDocumentChanged();
}

void ImageCanvas::syncViewportDocument() {
  auto source = viewport_document_ != nullptr ? viewport_document_->isolatedSvg() : QByteArray{};
  if (source == viewport_source_) {
    return;
  }
  ++generation_;
  viewport_source_ = std::move(source);
  viewport_frame_ = {};
  if (viewport_source_.isEmpty()) {
    content_size_ =
        svg_renderer_ != nullptr && svg_renderer_->isValid() ? svgIntrinsicSize(*svg_renderer_) : QSizeF(image_.size());
  } else {
    content_size_ = viewport_document_->svgSize();
  }
  view_.setImage((orientation_ & 1) != 0 ? content_size_.transposed() : content_size_);
  requestViewport(0);
  update();
  emit viewChanged();
  emit contentReset();
}

void ImageCanvas::requestViewport(int delay) {
  ++viewport_revision_;
  viewport_cancelled_.store(true);
  viewport_timer_.stop();
  viewport_pending_ = !viewport_source_.isEmpty() && view_.valid() && isVisible();
  if (viewport_pending_) {
    viewport_timer_.start(delay);
  }
}

void ImageCanvas::launchViewport() {
  if (!viewport_pending_ || viewport_thread_ != nullptr) {
    return;
  }
  viewport_pending_ = false;
  if (!viewport_document_->svg_runtime_) {
    viewport_document_->failIsolatedSvg(
        HolonightFileBrowser::imageRuntimeError(HolonightImages::RuntimeStatus::Unavailable));
    return;
  }
  if (viewportCleanupFailed().load()) {
    viewport_document_->failIsolatedSvg(
        HolonightFileBrowser::imageRuntimeError(HolonightImages::RuntimeStatus::CleanupFailure));
    return;
  }
  const auto physicalSize = size() * pixel_ratio_;
  // Check the range before converting to integer pixels.
  if (physicalSize.width() > 16384 || physicalSize.height() > 16384) {
    viewport_document_->failIsolatedSvg(rasterError(HolonightImages::Outcome::ResourceLimit));
    return;
  }
  const QSize viewport(qCeil(physicalSize.width()), qCeil(physicalSize.height()));
  const auto transform = documentToCanvas() * QTransform::fromScale(pixel_ratio_, pixel_ratio_);
  const auto revision = viewport_revision_;
  const auto generation = generation_;
  auto reply = std::make_shared<HolonightImages::IsolatedResult<HolonightImages::SvgRenderResult>>();
  viewport_cancelled_.store(false);
  viewport_thread_ = QThread::create([source = viewport_source_, runtime = viewport_document_->svg_runtime_, viewport,
                                      transform, reply, cancel = &viewport_cancelled_] {
    QBuffer bytes;
    bytes.setData(source);
    bytes.open(QIODevice::ReadOnly);
    QString diagnostic;
    const auto client = runtime->client(diagnostic);
    if (!client) {
      reply->runtime = HolonightImages::RuntimeStatus::Unavailable;
      reply->diagnostic = std::move(diagnostic);
      return;
    }
    *reply = client->rasterizeSvgViewport(bytes, {.bound = viewport}, transform, *cancel);
    if (reply->runtime == HolonightImages::RuntimeStatus::CleanupFailure) {
      viewportCleanupFailed().store(true);
    }
  });
  viewport_thread_->setParent(this);
  connect(viewport_thread_, &QThread::finished, this, [this, revision, generation, transform, reply] {
    viewport_thread_->deleteLater();
    viewport_thread_ = nullptr;
    using HolonightImages::RuntimeStatus;
    if (reply->runtime == RuntimeStatus::CleanupFailure && !viewport_source_.isEmpty()) {
      viewport_document_->failIsolatedSvg(HolonightFileBrowser::imageRuntimeError(reply->runtime));
    } else if (generation == generation_ && revision == viewport_revision_) {
      if (reply->runtime != RuntimeStatus::Success) {
        viewport_document_->failIsolatedSvg(HolonightFileBrowser::imageRuntimeError(reply->runtime));
      } else if (reply->result->inspection.outcome != HolonightImages::Outcome::Success) {
        viewport_document_->failIsolatedSvg(rasterError(reply->result->inspection.outcome));
      } else {
        frame_revision_ = revision;
        frame_to_document_ = transform.inverted();
        viewport_frame_ = std::move(reply->result->image);
        update();
      }
    }
    if (!viewport_timer_.isActive()) {
      launchViewport();
    }
  });
  viewport_thread_->start();
}
bool ImageCanvas::eventFilter(QObject* watched, QEvent* event) {
  if (watched == window()) {
    if (event->type() == QEvent::MouseMove) {
      emit mouseMoved();
    }
    if (event->type() == QEvent::KeyPress || event->type() == QEvent::ShortcutOverride) {
      emit keyboardInput();
    }
  }
  return false;
}
void ImageCanvas::refresh() {
  if (!viewport_source_.isEmpty()) {
    requestViewport();
  }
  update();
  emit viewChanged();
}
void ImageCanvas::setImage(const QImage& image) {
  if (svg_renderer_ == nullptr && image_.cacheKey() == image.cacheKey()) {
    return;
  }
  // Documents clear before setting new content; same-sized raster updates are playback frames.
  if (svg_renderer_ == nullptr && !image_.isNull() && !image.isNull() && image_.size() == image.size()) {
    image_ = image;
    update();
    emit imageChanged();
    return;
  }
  ++generation_;
  image_ = image;
  svg_renderer_ = nullptr;
  content_size_ = viewport_source_.isEmpty() ? QSizeF(image.size()) : viewport_document_->svgSize();
  view_.setImage((orientation_ & 1) != 0 ? content_size_.transposed() : content_size_);
  refresh();
  emit contentReset();
  emit imageChanged();
}
void ImageCanvas::setSvgRenderer(QSvgRenderer* renderer) {
  if (svg_renderer_ == renderer) {
    return;
  }
  ++generation_;
  svg_renderer_ = renderer;
  image_ = {};
  content_size_ = viewport_source_.isEmpty() ? QSizeF{} : viewport_document_->svgSize();
  if (renderer != nullptr && renderer->isValid()) {
    content_size_ = svg_size_.isEmpty() ? svgIntrinsicSize(*renderer) : svg_size_;
  }
  view_.setImage((orientation_ & 1) != 0 ? content_size_.transposed() : content_size_);
  refresh();
  emit contentReset();
  emit imageChanged();
}
void ImageCanvas::setSvgSize(QSizeF size) {
  if (svg_size_ == size) {
    return;
  }
  svg_size_ = size;
  if (svg_renderer_ != nullptr && svg_renderer_->isValid()) {
    ++generation_;
    content_size_ = size.isEmpty() ? svgIntrinsicSize(*svg_renderer_) : size;
    view_.setImage((orientation_ & 1) != 0 ? content_size_.transposed() : content_size_);
    refresh();
    emit contentReset();
  }
  emit imageChanged();
}
void ImageCanvas::replaceFrame(const QImage& frame) { setImage(frame); }
void ImageCanvas::setOrientation(int orientation) {
  if (orientation < 0 || orientation > 7) {
    return;
  }
  if (orientation_ == orientation && !viewport_source_.isEmpty()) {
    return;
  }
  orientation_ = orientation;
  view_.setImage((orientation_ & 1) != 0 ? content_size_.transposed() : content_size_);
  view_.fit();
  refresh();
  emit orientationChanged();
}
void ImageCanvas::setDisplayPixelRatio(qreal ratio) {
  if (!std::isfinite(ratio) || ratio <= 0 || ratio == pixel_ratio_) {
    return;
  }
  pixel_ratio_ = ratio;
  view_.setViewport(size(), ratio);
  refresh();
  emit viewportChanged();
}
void ImageCanvas::geometryChange(const QRectF& newGeometry, const QRectF& oldGeometry) {
  QQuickPaintedItem::geometryChange(newGeometry, oldGeometry);
  if (newGeometry.size() != oldGeometry.size()) {
    view_.setViewport(newGeometry.size(), pixel_ratio_);
    refresh();
    emit viewportChanged();
  }
}
void ImageCanvas::fit() {
  view_.fit();
  refresh();
}
void ImageCanvas::actualSize() {
  view_.actualSize();
  refresh();
}
void ImageCanvas::zoom(qreal factor, QPointF anchor) {
  view_.zoom(factor, anchor);
  refresh();
}
void ImageCanvas::zoomSteps(qreal steps, QPointF anchor) {
  if (std::isfinite(steps)) {
    zoom(std::pow(1.25, std::clamp(steps, -8.0, 8.0)), anchor);
  }
}
void ImageCanvas::pan(QPointF delta) {
  view_.pan(delta);
  refresh();
}
QRectF ImageCanvas::fitRect(QSize image, QSizeF canvas) {
  ViewGeometry view;
  view.setViewport(canvas, 1);
  view.setImage(image);
  return view.rect();
}
QTransform ImageCanvas::documentToCanvas() const {
  const auto orientation = ImageOrientation::matrix(orientation_);
  const auto bounds = orientation.mapRect(QRectF(QPointF{}, content_size_));
  const auto destination = view_.rect();
  return orientation * QTransform::fromTranslate(-bounds.x(), -bounds.y()) *
         QTransform::fromScale(view_.scale(), view_.scale()) *
         QTransform::fromTranslate(destination.x(), destination.y());
}

void ImageCanvas::paint(QPainter* painter) {
  if (!view_.valid()) {
    return;
  }
  if (!viewport_source_.isEmpty()) {
    if (!viewport_frame_.isNull()) {
      painter->setClipRect(boundingRect());
      if (frame_revision_ == viewport_revision_) {
        painter->scale(1 / pixel_ratio_, 1 / pixel_ratio_);
        painted_viewport_revision_ = frame_revision_;
      } else {
        painter->setRenderHint(QPainter::SmoothPixmapTransform);
        painter->setTransform(frame_to_document_ * documentToCanvas(), true);
      }
      painter->drawImage(QPointF{}, viewport_frame_);
      markPainted();
    }
    return;
  }
  const auto destination = view_.rect();
  const auto visible = destination.intersected(boundingRect());
  const QRectF source((visible.topLeft() - destination.topLeft()) / view_.scale(), visible.size() / view_.scale());
  painter->setClipRect(boundingRect());
  painter->setRenderHint(QPainter::SmoothPixmapTransform, view_.magnification() < 1);
  const auto transform = ImageOrientation::matrix(orientation_);
  const auto bounds = transform.mapRect(QRectF(QPointF{}, content_size_));
  const auto mapping = transform * QTransform::fromTranslate(-bounds.x(), -bounds.y());
  painter->translate(destination.topLeft());
  painter->scale(view_.scale(), view_.scale());
  painter->setTransform(mapping, true);
  // Dual-mode paint (REQ-NF-003): raster formats rasterize once at decode time and are blitted every frame; SVG
  // has no raster form to blit and is painted as vector geometry directly under the current transform, so it
  // stays crisp at any zoom instead of resampling a fixed-resolution QImage.
  if (svg_renderer_ != nullptr && svg_renderer_->isValid()) {
    svg_renderer_->render(painter, QRectF(QPointF(0, 0), content_size_));
  } else {
    const auto decodedSource = mapping.inverted().mapRect(source);
    painter->drawImage(decodedSource, image_, decodedSource);
  }
  markPainted();
}

void ImageCanvas::markPainted() {
  if (painted_generation_ != generation_) {
    painted_generation_ = generation_;
    QMetaObject::invokeMethod(
        this,
        [this, generation = generation_] {
          if (generation == generation_ && (!viewport_frame_.isNull() || !image_.isNull() ||
                                            (svg_renderer_ != nullptr && svg_renderer_->isValid()))) {
            emit firstRendered();
          }
        },
        Qt::QueuedConnection);
  }
}
