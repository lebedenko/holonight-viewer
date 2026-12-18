#pragma once
#include "image_document.h"
#include "view_geometry.h"

#include <QImage>
#include <QQuickPaintedItem>
#include <QSvgRenderer>
#include <QTimer>
#include <QTransform>
#include <QtQml/qqmlregistration.h>

class ImageCanvas : public QQuickPaintedItem {
  Q_OBJECT
  QML_ELEMENT
  Q_PROPERTY(
      ImageDocument* viewportDocument READ viewportDocument WRITE setViewportDocument NOTIFY viewportDocumentChanged)
  Q_PROPERTY(int orientation READ orientation WRITE setOrientation NOTIFY orientationChanged)
  Q_PROPERTY(QImage image READ image WRITE setImage NOTIFY imageChanged)
  Q_PROPERTY(QSizeF svgSize READ svgSize WRITE setSvgSize NOTIFY imageChanged)
  Q_PROPERTY(QSvgRenderer* svgRenderer READ svgRenderer WRITE setSvgRenderer NOTIFY imageChanged)
  Q_PROPERTY(qreal displayPixelRatio READ displayPixelRatio WRITE setDisplayPixelRatio NOTIFY viewportChanged)
  Q_PROPERTY(bool fitting READ fitting NOTIFY viewChanged)
  Q_PROPERTY(qreal magnification READ magnification NOTIFY viewChanged)
  Q_PROPERTY(bool canPan READ canPan NOTIFY viewChanged)
  Q_PROPERTY(QRectF imageRect READ imageRect NOTIFY viewChanged)
 public:
  explicit ImageCanvas(QQuickItem* parent = nullptr);
  ~ImageCanvas() override;
  ImageCanvas(const ImageCanvas&) = delete;
  ImageCanvas& operator=(const ImageCanvas&) = delete;
  ImageCanvas(ImageCanvas&&) = delete;
  ImageCanvas& operator=(ImageCanvas&&) = delete;
  [[nodiscard]] ImageDocument* viewportDocument() const { return viewport_document_; }
  void setViewportDocument(ImageDocument* document);
  [[nodiscard]] int orientation() const { return orientation_; }
  void setOrientation(int orientation);
  [[nodiscard]] QImage image() const { return image_; }
  void setImage(const QImage& image);
  [[nodiscard]] QSvgRenderer* svgRenderer() const { return svg_renderer_; }
  void setSvgRenderer(QSvgRenderer* renderer);
  [[nodiscard]] QSizeF svgSize() const { return svg_size_; }
  void setSvgSize(QSizeF size);
  [[nodiscard]] qreal displayPixelRatio() const { return pixel_ratio_; }
  void setDisplayPixelRatio(qreal ratio);
  [[nodiscard]] bool fitting() const { return view_.fitting(); }
  [[nodiscard]] qreal magnification() const { return view_.magnification(); }
  [[nodiscard]] bool canPan() const { return view_.canPan(); }
  [[nodiscard]] QRectF imageRect() const { return view_.rect(); }
  // Swaps in the next animation frame without touching zoom, pan or fit; a different size falls back to setImage().
  Q_INVOKABLE void replaceFrame(const QImage& frame);
  Q_INVOKABLE void fit();
  Q_INVOKABLE void actualSize();
  Q_INVOKABLE void zoom(qreal factor, QPointF anchor);
  Q_INVOKABLE void zoomSteps(qreal steps, QPointF anchor);
  Q_INVOKABLE void pan(QPointF delta);
  void paint(QPainter* painter) override;
  static QRectF fitRect(QSize image, QSizeF canvas);
 signals:
  void firstRendered();
  void viewportDocumentChanged();
  void mouseMoved();
  void keyboardInput();
  void imageChanged();
  void contentReset();
  void orientationChanged();
  void viewChanged();
  void viewportChanged();

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override;
  void geometryChange(const QRectF& newGeometry, const QRectF& oldGeometry) override;

 private:
  friend struct ViewportTestAccess;
  void refresh();
  void syncViewportDocument();
  void requestViewport(int delay = 16);
  void launchViewport();
  void markPainted();
  [[nodiscard]] QTransform documentToCanvas() const;

  ImageDocument* viewport_document_ = nullptr;
  QByteArray viewport_source_;
  QTimer viewport_timer_;
  QThread* viewport_thread_ = nullptr;
  std::atomic_bool viewport_cancelled_{false};
  quint64 viewport_revision_ = 0;
  bool viewport_pending_ = false;
  quint64 frame_revision_ = 0;
  quint64 painted_viewport_revision_ = 0;
  QImage viewport_frame_;
  QTransform frame_to_document_;
  quint64 generation_ = 0;
  quint64 painted_generation_ = 0;
  int orientation_ = 0;
  QImage image_;
  QSvgRenderer* svg_renderer_ = nullptr;  // Non-owning; ImageDocument owns the lifetime.
  QSizeF svg_size_;
  QSizeF content_size_;  // Intrinsic size in content units, raster or vector.
  ViewGeometry view_;
  qreal pixel_ratio_ = 1;
};
