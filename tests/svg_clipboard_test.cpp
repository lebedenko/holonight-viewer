#include "image_document.h"
#include "image_orientation.h"
#include "image_runtime.h"

#include <QClipboard>
#include <QFile>
#include <QGuiApplication>
#include <QMimeData>
#include <QPainter>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <gtest/gtest.h>
#include <limits>

namespace {
QUrl writeSvg(const QTemporaryDir& directory, const QString& name, const QByteArray& bytes) {
  QFile file(directory.filePath(name));
  if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size()) {
    return {};
  }
  return QUrl::fromLocalFile(file.fileName());
}
}  // namespace

TEST(SvgClipboard, CopiesIntrinsicPixelsAlphaAndCapturedOrientation) {
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const auto url = writeSvg(directory, "copy.svg",
                            "<svg xmlns='http://www.w3.org/2000/svg' width='40' height='20'>"
                            "<rect width='20' height='20' fill='#ff0000' fill-opacity='0.5'/></svg>");
  ImageDocument document{viewer_test::imageRuntime};
  document.open({url});
  ASSERT_TRUE(QTest::qWaitFor([&] { return document.state() == ImageDocument::Ready; }));
  document.transform(1);
  QGuiApplication::clipboard()->setText("previous clipboard");
  document.copyImage();
  ASSERT_TRUE(document.clipboard()->busy());
  document.open({QUrl::fromLocalFile(directory.filePath("missing.png"))});
  ASSERT_TRUE(QTest::qWaitFor([&] { return !document.clipboard()->busy(); }));
  const auto image = QImage::fromData(QGuiApplication::clipboard()->mimeData()->data("image/png"), "PNG");
  ASSERT_FALSE(image.isNull());
  EXPECT_EQ(image.size(), QSize(20, 40));
  EXPECT_NEAR(image.pixelColor(10, 10).alpha(), 128, 1);
  EXPECT_EQ(image.pixelColor(10, 30).alpha(), 0);
}

TEST(SvgClipboard, AnimatedMarkupRemainsStaticAndStopsAfterNavigation) {
  QTemporaryDir directory;
  const auto url = writeSvg(directory, "animated.svg",
                            "<svg xmlns='http://www.w3.org/2000/svg' width='40' height='20'>"
                            "<rect width='40' height='20' fill='red'>"
                            "<animate attributeName='fill' values='red;blue;red' dur='0.1s' repeatCount='indefinite'/>"
                            "</rect></svg>");
  ImageDocument document{viewer_test::imageRuntime};
  document.open({url});
  ASSERT_TRUE(QTest::qWaitFor([&] { return document.state() == ImageDocument::Ready; }));
  EXPECT_EQ(document.previewImage().pixelColor(10, 10), QColor(Qt::red));
  QSignalSpy changes(&document, &ImageDocument::previewImageChanged);
  QTest::qWait(150);
  EXPECT_TRUE(changes.isEmpty());
  document.copyImage();
  ASSERT_TRUE(QTest::qWaitFor([&] { return !document.clipboard()->busy(); }));
  const auto image = QImage::fromData(QGuiApplication::clipboard()->mimeData()->data("image/png"), "PNG");
  ASSERT_EQ(image.size(), QSize(40, 20));
  EXPECT_EQ(image.pixelColor(10, 10), QColor(Qt::red));
  document.open({QUrl::fromLocalFile(directory.filePath("missing.png"))});
  EXPECT_FALSE(document.isolatedSvg());
}

TEST(SvgClipboard, IntrinsicSizeIsRoundedAndOversizedDimensionsAreBounded) {
  EXPECT_EQ(svgClipboardSize({40, 20}), QSize(40, 20));
  EXPECT_EQ(svgClipboardSize({0.25, 0.5}), QSize(1, 1));
  EXPECT_EQ(svgClipboardSize({2.4, 3.6}), QSize(2, 4));
  EXPECT_EQ(svgClipboardSize({40000, 1}), QSize(32768, 1));
  EXPECT_EQ(svgClipboardSize({8000, 8000}), QSize(8000, 8000));
  const auto large = svgClipboardSize({40000, 80000});
  EXPECT_LE(static_cast<qint64>(large.width()) * large.height(), 64000000);
  EXPECT_NEAR(static_cast<double>(large.height()) / large.width(), 2, 0.001);
  EXPECT_TRUE(svgClipboardSize({0, 10}).isEmpty());
  EXPECT_TRUE(svgClipboardSize({std::numeric_limits<double>::infinity(), 10}).isEmpty());
}

TEST(SvgClipboard, OversizedThinDocumentCopiesWithoutAllocatingItsIntrinsicExtent) {
  QTemporaryDir directory;
  ImageDocument document{viewer_test::imageRuntime};
  document.open({
      writeSvg(directory, "wide.svg",
               "<svg xmlns='http://www.w3.org/2000/svg' width='40000' height='1'>"
               "<rect width='40000' height='1' fill='red'/></svg>"),
  });
  ASSERT_TRUE(QTest::qWaitFor([&] { return document.state() == ImageDocument::Ready; }));
  document.copyImage();
  ASSERT_TRUE(QTest::qWaitFor([&] { return !document.clipboard()->busy(); }));
  const auto image = QImage::fromData(QGuiApplication::clipboard()->mimeData()->data("image/png"), "PNG");
  EXPECT_EQ(image.size(), QSize(32768, 1));
  EXPECT_EQ(image.pixelColor(100, 0), QColor(Qt::red));
}

TEST(SvgClipboard, ResolvesLocalImagesAndKeepsClipboardOnPreparationFailure) {
  QTemporaryDir directory;
  QImage linked(4, 2, QImage::Format_ARGB32_Premultiplied);
  linked.fill(QColor(255, 0, 0, 128));
  ASSERT_TRUE(linked.save(directory.filePath("linked.png")));
  ImageDocument document{viewer_test::imageRuntime};
  document.open({
      writeSvg(directory, "linked.svg",
               "<svg xmlns='http://www.w3.org/2000/svg' width='4' height='2'>"
               "<image href='linked.png' width='4' height='2'/></svg>"),
  });
  ASSERT_TRUE(QTest::qWaitFor([&] { return document.state() == ImageDocument::Ready; }));
  ASSERT_TRUE(QFile::remove(directory.filePath("linked.svg")));
  ASSERT_TRUE(QFile::remove(directory.filePath("linked.png")));
  document.transform(1);
  document.copyImage();
  document.open({writeSvg(directory, "next.svg", "<svg width='1' height='1'/>")});
  ASSERT_TRUE(document.clipboard()->busy());
  ASSERT_TRUE(QTest::qWaitFor([&] { return !document.clipboard()->busy(); }));
  const auto image = QImage::fromData(QGuiApplication::clipboard()->mimeData()->data("image/png"), "PNG");
  ASSERT_EQ(image.size(), QSize(2, 4));
  EXPECT_EQ(image.pixelColor(0, 0), linked.pixelColor(0, 0));
  QGuiApplication::clipboard()->setText("preserve me");
  document.clipboard()->copySvg({.source = std::make_shared<const HolonightFileBrowser::CapturedSvg>(
                                     "invalid SVG", HolonightImages::SvgResources{}),
                                 .intrinsic_size = {4, 2}},
                                0, "invalid.svg");
  ASSERT_TRUE(QTest::qWaitFor([&] { return !document.clipboard()->busy(); }));
  EXPECT_EQ(QGuiApplication::clipboard()->text(), "preserve me");
  EXPECT_TRUE(document.clipboard()->feedback().startsWith("Could not prepare"));
}

TEST(SvgClipboard, MissingRuntimePreservesClipboardWithoutFallback) {
  ClipboardController clipboard;
  QGuiApplication::clipboard()->setText("keep");
  clipboard.copySvg(
      {.source = std::make_shared<const HolonightFileBrowser::CapturedSvg>(
           "<svg xmlns='http://www.w3.org/2000/svg' width='4' height='2'/>", HolonightImages::SvgResources{}),
       .intrinsic_size = {4, 2},
       .runtime = std::make_shared<SvgRuntimeSelection>("/missing-runtime")},
      0, "valid.svg");
  ASSERT_TRUE(QTest::qWaitFor([&] { return !clipboard.busy(); }));
  EXPECT_EQ(QGuiApplication::clipboard()->text(), "keep");
  EXPECT_TRUE(clipboard.feedback().startsWith("Could not prepare"));
}

TEST(IsolatedHost, SvgClipboardMatchesCapturedReferenceAndStopsOnShutdown) {
  ASSERT_TRUE(viewer_test::explicitRuntime);
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  for (const auto& bytes : {QByteArray("<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 40.6 20.2'>"
                                       "<rect width='20' height='20' fill='red' fill-opacity='0.5'/></svg>"),
                            QByteArray("<svg xmlns='http://www.w3.org/2000/svg' width='40000' height='1'>"
                                       "<rect width='40000' height='1' fill='red'/></svg>")}) {
    ImageDocument document(viewer_test::imageRuntime);
    const auto url = writeSvg(directory, "copy.svg", bytes);
    document.open({url});
    ASSERT_TRUE(QTest::qWaitFor([&] { return document.state() == ImageDocument::Ready; }));
    const auto bound = svgClipboardSize(document.svgSize());
    document.transform(1);
    ASSERT_TRUE(writeSvg(directory, "copy.svg", "replaced").isLocalFile());
    QGuiApplication::clipboard()->setText("previous");
    document.copyImage();
    ASSERT_TRUE(document.clipboard()->busy());
    document.open({QUrl::fromLocalFile(directory.filePath("missing.png"))});
    ASSERT_TRUE(QTest::qWaitFor([&] { return !document.clipboard()->busy(); }));
    const auto image = QImage::fromData(QGuiApplication::clipboard()->mimeData()->data("image/png"), "PNG");
    ASSERT_FALSE(image.isNull()) << qPrintable(document.clipboard()->feedback());
    const auto reference = HolonightImages::rasterizeSvg(bytes, {.bound = bound, .outputBytes = 256 * 1024 * 1024},
                                                         std::atomic_bool{false});
    ASSERT_FALSE(reference.image.isNull());
    EXPECT_EQ(image, ImageOrientation::apply(reference.image, 1).convertToFormat(image.format()));
  }

  ImageDocument document(viewer_test::imageRuntime);
  document.open(
      {writeSvg(directory, "stop.svg", "<svg xmlns='http://www.w3.org/2000/svg' width='512' height='512'/>")});
  ASSERT_TRUE(QTest::qWaitFor([&] { return document.state() == ImageDocument::Ready; }));
  QSignalSpy finished(&document, &ImageDocument::shutdownFinished);
  QGuiApplication::clipboard()->setText("keep");
  document.copyImage();
  ASSERT_TRUE(document.clipboard()->busy());
  document.shutdown();
  ASSERT_TRUE(QTest::qWaitFor([&] { return !finished.isEmpty(); }));
  EXPECT_EQ(QGuiApplication::clipboard()->text(), "keep");
}
