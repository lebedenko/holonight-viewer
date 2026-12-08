// SPDX-License-Identifier: GPL-3.0-or-later

#include "image_canvas.h"
#include "image_orientation.h"
#include "scheduler.h"
#include "viewport.h"

#include <QBuffer>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QPainter>
#include <QProcess>
#include <QQuickWindow>
#include <QScopedValueRollback>
#include <QTimer>

#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>

using namespace HolonightImages;
namespace {
constexpr auto format = QImage::Format_ARGB32_Premultiplied;
enum class Path { Control, Whole, Clipped };
enum class Step { Open, Zoom, Pan };
struct Fixture {
  QByteArray name;
  QByteArray bytes;
};
struct Request {
  QByteArray bytes;
  QSize viewport;
  QSize wholeBound;
  QTransform mapping;
  QSizeF documentSize;
  quint64 document;
  quint64 view;
};
struct Frame {
  QImage image;
  RuntimeStatus runtime = RuntimeStatus::Success;
  Outcome outcome = Outcome::Success;
  QString diagnostic;
  qint64 startup = 0;
  qint64 operation = 0;
  qint64 elapsed = 0;
  int launches = 0;
};

void check(bool condition, const char* message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

QImage buffer(QSize size) {
  QImage image(size, format);
  image.fill(Qt::transparent);
  return image;
}

auto fixtures() {
  const QByteArray start =
      R"(<svg xmlns="http://www.w3.org/2000/svg" xmlns:xlink="http://www.w3.org/1999/xlink" width="631" height="397" viewBox="1.25 -2.5 631.5 397.25">)";
  const QByteArray end = "</svg>";
  const QByteArray shapes =
      R"(<rect x="12.6" y="12" width="603" height="373" rx="45" fill="#4eac83"/><path d="M 4,190 Q 270,2 626,212 T 12,322" stroke="#e4c0f9" stroke-width="3" fill="none"/>)";
  auto embedded = buffer({12, 12});
  {
    QPainter painter(&embedded);
    painter.fillRect(0, 0, 12, 6, Qt::cyan);
    painter.fillRect(0, 6, 7, 6, QColor(230, 20, 120, 140));
  }
  QByteArray png;
  QBuffer output(&png);
  output.open(QIODevice::WriteOnly);
  check(embedded.save(&output, "PNG"), "cannot generate embedded fixture");
  QByteArray complex = shapes;
  for (int index = 0; index < 2400; ++index) {
    complex += "<path fill='#a15ea8' fill-opacity='.16' d='M " + QByteArray::number((index * 37) % 620) + "," +
               QByteArray::number((index * 53) % 380) + " q 12,-16 24,0 t 16,13 z'/>";
  }
  return std::array{
      Fixture{"fractional", start + shapes + end},
      Fixture{"embedded", start + shapes +
                              "<image x='50' y='34' width='495' height='320' xlink:href='data:image/png;base64," +
                              png.toBase64() + "'/>" + end},
      Fixture{"complex", start + complex + end},
  };
}

class Surface : public QQuickPaintedItem {
 public:
  explicit Surface(QQuickItem* parent) : QQuickPaintedItem(parent) {}
  void setPixels(QImage image) {
    image_ = std::move(image);
    update();
  }
  void paint(QPainter* painter) override {
    if (!image_.isNull()) {
      painter->drawImage(boundingRect(), image_);
    }
  }

 private:
  QImage image_;
};

class Lab {
 public:
  Lab(QString baseline, QString clipped)
      : baseline_(std::move(baseline)),
        clipped_(std::move(clipped)),
        scheduler_(
            [this](const Request& request, const std::atomic_bool& cancelled) { return render(request, cancelled); },
            [this](const Request& request, Frame frame, bool superseded) {
              if (frame.runtime == RuntimeStatus::CleanupFailure) {
                scheduler_.cancel();
                present(std::move(frame));
                return;
              }
              if (!superseded && frame.runtime != RuntimeStatus::Cancelled && request.document == document_ &&
                  request.view == view_) {
                present(std::move(frame));
              }
            }) {
    QObject::connect(&canvas_, &ImageCanvas::viewChanged, &canvas_, [this] { ++view_; });
  }

  void enablePresentation() {
    use_window_ = true;
    window_.resize(640, 400);
    surface_.setSize({640, 400});
    window_.show();
    QObject::connect(&window_, &QQuickWindow::frameSwapped, &window_, [this] {
      if (awaiting_swap_) {
        awaiting_swap_ = false;
        finishPresentation();
      }
    });
  }

  void open(const Fixture& fixture, qreal dpr, int orientation, bool directRenderer = true) {
    scheduler_.cancel();
    ++document_;
    frame_ = {};
    canvas_.setSvgRenderer(nullptr);
    canvas_.setImage({});
    surface_.setPixels({});
    bytes_ = fixture.bytes;
    // The fixture generator declares the intrinsic size. Isolated paths never
    // load a Qt SVG renderer in the Viewer process to obtain geometry.
    document_size_ = {631, 397};
    canvas_.setSize({640, 400});
    canvas_.setDisplayPixelRatio(dpr);
    if (use_window_) {
      const auto physicalSize = (canvas_.size() * dpr).toSize();
      window_.resize(physicalSize);
      surface_.setSize(physicalSize);
    }
    if (directRenderer) {
      renderer_.setOptions(QtSvg::DisableAnimations);
      check(renderer_.load(bytes_), "failed to load local fixture");
      canvas_.setSvgSize(document_size_);
      canvas_.setSvgRenderer(&renderer_);
    } else {
      canvas_.setImage(buffer(document_size_.toSize()));
    }
    canvas_.setOrientation(orientation);
    canvas_.fit();
  }

  void zoom() {
    canvas_.actualSize();
    canvas_.zoom(32, {320, 200});
  }

  void pan() { canvas_.pan({-124, 73}); }

  void resize() { canvas_.setSize({672, 416}); }
  quint64 document() const { return document_; }
  quint64 presentedDocument() const { return presented_document_; }
  int presentations() const { return presentations_; }
  bool hasPixels() const { return !frame_.image.isNull(); }
  Frame direct() {
    Frame result{.image = buffer(request().viewport), .diagnostic = {}};
    result.image.setDevicePixelRatio(canvas_.displayPixelRatio());
    QPainter painter(&result.image);
    canvas_.paint(&painter);
    painter.end();
    result.image.setDevicePixelRatio(1);
    return result;
  }

  Request request() const {
    const auto rect = canvas_.imageRect();
    const auto orientation = ImageOrientation::matrix(canvas_.orientation());
    const auto bounds = orientation.mapRect(QRectF(QPointF{}, document_size_));
    const auto dpr = canvas_.displayPixelRatio();
    const auto scale = rect.width() / bounds.width();
    const auto mapping = orientation * QTransform::fromTranslate(-bounds.x(), -bounds.y()) *
                         QTransform::fromScale(scale, scale) * QTransform::fromTranslate(rect.x(), rect.y()) *
                         QTransform::fromScale(dpr, dpr);
    return {bytes_,
            (canvas_.size() * dpr).toSize(),
            (document_size_ * (scale * dpr)).toSize(),
            mapping,
            document_size_,
            document_,
            view_};
  }

  Frame renderClipped(const Request& request, const std::atomic_bool& cancelled) const {
    QBuffer source;
    source.setData(request.bytes);
    source.open(QIODevice::ReadOnly);
    return convert(Experiment::renderViewport(clipped_, source, request.viewport, request.mapping, cancelled));
  }

  void submit() { scheduler_.submit(request()); }
  bool idle() const { return scheduler_.idle(); }

  Frame await() {
    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    timeout.start(45000);
    if (!idle() || awaiting_swap_) {
      waiting_ = &loop;
      loop.exec();
      waiting_ = nullptr;
    }
    check(idle() && !awaiting_swap_, "frame failed to settle");
    return frame_;
  }

  void start(Path path) {
    if (path == Path::Control) {
      present(direct());
    } else if (path == Path::Whole) {
      present(renderWhole(request()));
    } else {
      submit();
    }
  }

  qint64 presentedAt() const { return presented_at_; }
  QElapsedTimer clock;

 private:
  static Frame convert(IsolatedResult<SvgRenderResult> result) {
    Frame frame{.image = {},
                .runtime = result.runtime,
                .diagnostic = std::move(result.diagnostic),
                .startup = result.startupMilliseconds,
                .operation = result.operationMilliseconds,
                .elapsed = result.elapsedMilliseconds,
                .launches = Experiment::workerLaunches};
    if (result.result) {
      frame.outcome = result.result->inspection.outcome;
      frame.image = std::move(result.result->image);
    }
    return frame;
  }

  Frame renderWhole(const Request& request) const {
    Experiment::workerLaunches = 0;
    QBuffer source;
    source.setData(request.bytes);
    source.open(QIODevice::ReadOnly);
    const std::atomic_bool cancelled{false};
    auto frame = convert(baseline_.rasterizeSvg(source, {.bound = request.wholeBound}, cancelled));
    if (!frame.image.isNull()) {
      auto pixels = buffer(request.viewport);
      QPainter painter(&pixels);
      painter.setWorldTransform(request.mapping);
      painter.drawImage(QRectF(QPointF{}, request.documentSize), frame.image);
      painter.end();
      frame.image = std::move(pixels);
    }
    return frame;
  }

  Frame render(const Request& request, const std::atomic_bool& cancelled) const {
    Experiment::workerLaunches = 0;
    return renderClipped(request, cancelled);
  }

  void present(Frame frame) {
    frame_ = std::move(frame);
    if (use_window_ && !frame_.image.isNull()) {
      awaiting_swap_ = true;
      surface_.setPixels(frame_.image);
      return;
    }
    finishPresentation();
  }

  void finishPresentation() {
    ++presentations_;
    presented_document_ = document_;
    presented_at_ = clock.isValid() ? clock.nsecsElapsed() : 0;
    if (waiting_) {
      waiting_->quit();
    }
  }

  IsolatedClient baseline_;
  QString clipped_;
  QSvgRenderer renderer_;
  ImageCanvas canvas_;
  QByteArray bytes_;
  QSizeF document_size_;
  quint64 document_ = 0;
  quint64 view_ = 0;
  quint64 presented_document_ = 0;
  int presentations_ = 0;
  qint64 presented_at_ = 0;
  Frame frame_;
  QQuickWindow window_;
  Surface surface_{window_.contentItem()};
  bool use_window_ = false;
  bool awaiting_swap_ = false;
  QEventLoop* waiting_ = nullptr;
  Scheduler<Request, Frame> scheduler_;
};

bool good(const Frame& frame) {
  return frame.runtime == RuntimeStatus::Success && frame.outcome == Outcome::Success && !frame.image.isNull();
}

bool compare(const QImage& expected, const QImage& pixels) {
  const auto actual = pixels.convertToFormat(format);
  if (expected.size() != actual.size() || actual.isNull()) {
    return false;
  }
  int maximum = 0;
  qsizetype changed = 0;
  for (int y = 0; y < expected.height(); ++y) {
    const auto* left = reinterpret_cast<const QRgb*>(expected.constScanLine(y));
    const auto* right = reinterpret_cast<const QRgb*>(actual.constScanLine(y));
    for (int x = 0; x < expected.width(); ++x) {
      const auto difference =
          std::max({std::abs(qRed(left[x]) - qRed(right[x])), std::abs(qGreen(left[x]) - qGreen(right[x])),
                    std::abs(qBlue(left[x]) - qBlue(right[x])), std::abs(qAlpha(left[x]) - qAlpha(right[x]))});
      maximum = std::max(maximum, difference);
      changed += difference != 0;
    }
  }
  std::cerr << "pixel comparison changed=" << changed << " maxChannelDelta=" << maximum << '\n';
  return maximum <= 1;
}

struct LifecycleProbe {
  QString group;
  std::atomic_bool cancelled{false};
  QProcess killer;
  bool killWorker = false;
  bool actionSucceeded = false;

  void ready(const QString& unit, const QString& workerGroup) {
    group = workerGroup;
    if (killWorker) {
      killer.start("/usr/bin/systemctl", {"--user", "kill", "--signal=SIGKILL", unit});
      actionSucceeded =
          killer.waitForFinished(3000) && killer.exitStatus() == QProcess::NormalExit && killer.exitCode() == 0;
    } else {
      cancelled.store(true);
      actionSucceeded = true;
    }
  }

  bool empty() const {
    if (group.isEmpty()) {
      return false;
    }
    QFile events(group + "/cgroup.events");
    if (events.open(QIODevice::ReadOnly)) {
      return events.readAll().split('\n').contains("populated 0");
    }
    return !QFileInfo::exists(group);
  }
};
thread_local LifecycleProbe* probe = nullptr;

void verifyLifecycle(const Lab& lab, bool killWorker) {
  LifecycleProbe test;
  test.killWorker = killWorker;
  QScopedValueRollback current(probe, &test);
  QScopedValueRollback observer(
      Experiment::workerReady, +[](const QString& unit, const QString& group) { probe->ready(unit, group); });
  Experiment::workerLaunches = 0;
  const auto frame = lab.renderClipped(lab.request(), test.cancelled);
  const auto expected = killWorker ? RuntimeStatus::ProtocolFailure : RuntimeStatus::Cancelled;
  if (frame.runtime != expected) {
    std::cerr << frame.diagnostic.toStdString() << '\n';
  }
  check(
      test.actionSucceeded && frame.launches == 1 && frame.runtime == expected && frame.image.isNull() && test.empty(),
      "worker fault or cancellation left an unverified scope");
  std::cerr << (killWorker ? "fault" : "cancellation") << " returned with an empty or removed scope\n";
}

void verify(Lab& lab, const std::array<Fixture, 3>& input) {
  const std::atomic_bool running{false};
  lab.open(input.front(), 1, 0);
  const auto valid = lab.request();
  auto invalid = valid;
  invalid.viewport = {16384, 16384};
  const auto oversized = lab.renderClipped(invalid, running);
  check(oversized.runtime == RuntimeStatus::Success && oversized.outcome == Outcome::ResourceLimit &&
            oversized.launches == 0,
        "oversized viewport must be rejected before launch");
  invalid = valid;
  invalid.mapping = QTransform::fromScale(0, 1);
  check(lab.renderClipped(invalid, running).outcome == Outcome::ResourceLimit, "singular transform accepted");
  invalid = valid;
  invalid.bytes = QByteArray(10 * 1024 * 1024 + 1, ' ');
  check(lab.renderClipped(invalid, running).outcome == Outcome::ResourceLimit, "oversized input accepted");

  verifyLifecycle(lab, false);
  verifyLifecycle(lab, true);
  auto linked = valid;
  linked.bytes =
      R"(<svg xmlns="http://www.w3.org/2000/svg" width="50" height="50"><image width="20" height="20" href="local.png"/></svg>)";
  auto rejected = lab.renderClipped(linked, running);
  if (rejected.runtime != RuntimeStatus::Success) {
    std::cerr << "runtime status=" << int(rejected.runtime) << " " << rejected.diagnostic.toStdString() << '\n';
  }
  check(
      rejected.runtime == RuntimeStatus::Success && rejected.outcome == Outcome::Unsupported && rejected.image.isNull(),
      "linked SVG rejection failed");

  for (const auto& fixture : input) {
    for (const auto dpr : {1.0, 1.6}) {
      lab.open(fixture, dpr, 0);
      for (const auto step : {Step::Open, Step::Pan}) {
        if (step == Step::Pan) {
          lab.zoom();
          lab.pan();
        }
        const auto actual = lab.renderClipped(lab.request(), running);
        check(good(actual) && compare(lab.direct().image, actual.image), "clipped canvas differs from direct Qt");
      }
    }
  }

  lab.open(input.back(), 1.6, 1);
  lab.resize();
  lab.zoom();
  lab.pan();
  const auto rotated = lab.renderClipped(lab.request(), running);
  check(good(rotated) && compare(lab.direct().image, rotated.image), "rotated canvas differs from direct Qt");

  const auto presentations = lab.presentations();
  lab.start(Path::Clipped);
  lab.pan();
  lab.submit();
  lab.open(input.front(), 1, 0);
  check(!lab.hasPixels(), "navigation retained the previous frame");
  lab.submit();
  const auto latest = lab.await();
  check(lab.presentations() == presentations + 1 && lab.presentedDocument() == lab.document() && good(latest) &&
            compare(lab.direct().image, latest.image),
        "navigation presented a stale frame");
}

void benchmark(Lab& lab, const std::array<Fixture, 3>& input, int trials) {
  lab.enablePresentation();
  std::cout << "fixture,dpr,path,trial,step,ms,runtime,svg,frame,launches,startup_ms,operation_ms,client_ms\n";
  constexpr std::array paths{Path::Control, Path::Whole, Path::Clipped};
  for (int trial = 0; trial < trials; ++trial) {
    for (const auto& fixture : input) {
      for (const auto dpr : {1.0, 1.6}) {
        for (std::size_t order = 0; order < paths.size(); ++order) {
          const auto path = paths[(order + trial) % paths.size()];
          for (const auto step : {Step::Open, Step::Zoom, Step::Pan}) {
            lab.clock.start();
            switch (step) {
              case Step::Open:
                lab.open(fixture, dpr, 0, path == Path::Control);
                break;
              case Step::Zoom:
                lab.zoom();
                break;
              case Step::Pan:
                lab.pan();
                break;
            }
            lab.start(path);
            const auto frame = lab.await();
            std::cout << fixture.name.constData() << ',' << dpr << ',' << int(path) << ',' << trial << ',' << int(step)
                      << ',' << lab.presentedAt() / 1e6 << ',' << int(frame.runtime) << ',' << int(frame.outcome) << ','
                      << good(frame) << ',' << frame.launches << ',' << frame.startup << ',' << frame.operation << ','
                      << frame.elapsed << std::endl;
          }
        }
      }
    }
  }
}
}  // namespace

int main(int argc, char** argv) {
  QGuiApplication app(argc, argv);
  try {
    check(argc == 4, "usage: viewer-svg-viewport BASELINE_RUNTIME CLIPPED_RUNTIME verify|TRIALS");
    Lab lab(QString::fromLocal8Bit(argv[1]), QString::fromLocal8Bit(argv[2]));
    const auto input = fixtures();
    if (QByteArray(argv[3]) == "verify") {
      verify(lab, input);
    } else {
      const int trials = QByteArray(argv[3]).toInt();
      check(trials > 0, "expected a positive trial count");
      benchmark(lab, input, trials);
    }
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
