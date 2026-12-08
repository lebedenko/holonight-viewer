#include "animation_controller.h"

#include "fake_frame_source.h"
#include "frame_streamer.h"
#include "gif_fixture.h"
#include "image_runtime.h"
#include "manual_playback_clock.h"

#include <QDeadlineTimer>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <HolonightFileBrowser/preview/image_limits.h>
#include <algorithm>
#include <array>
#include <gtest/gtest.h>

namespace {
struct Shown {
  qint64 timeMs;
  int id;
};

// Drives an AnimationController inline on a fake clock and a scripted source: no threads, no sleeping.
class Harness {
 public:
  explicit Harness(std::vector<int> delays, std::optional<quint16> loopDeclaration = {}) {
    script.delaysMs = std::move(delays);
    script.loopDeclaration = loopDeclaration;
    auto manual = std::make_unique<ManualPlaybackClock>();
    clock = manual.get();
    controller = std::make_unique<AnimationController>(
        std::move(manual), [this] { return std::make_unique<FakeFrameSource>(script); },
        AnimationController::Execution::Inline);
    QObject::connect(controller.get(), &AnimationController::frameReady, controller.get(), [this](const QImage& frame) {
      shown.push_back({.timeMs = clock->nowMs(), .id = frameId(frame)});
    });
  }
  void start(int firstPixel = 0) { controller->start(QStringLiteral("fake.gif"), fakeImage(script, firstPixel)); }
  [[nodiscard]] std::vector<int> ids() const {
    std::vector<int> result;
    result.reserve(shown.size());
    for (const auto& entry : shown) {
      result.push_back(entry.id);
    }
    return result;
  }
  FakeScript script;
  ManualPlaybackClock* clock = nullptr;
  std::unique_ptr<AnimationController> controller;
  std::vector<Shown> shown;
};
}  // namespace

TEST(AnimationController, AutoplaysFrameZeroForItsFullDelayThenAdvances) {
  Harness harness({500, 300});
  harness.start();
  const auto& controller = *harness.controller;
  EXPECT_TRUE(controller.animated());
  EXPECT_TRUE(controller.playing());
  EXPECT_EQ(controller.frameIndex(), 0);
  EXPECT_EQ(controller.frameCount(), 0);
  harness.clock->advance(499);
  EXPECT_EQ(controller.frameIndex(), 0);
  EXPECT_TRUE(harness.shown.empty());
  harness.clock->advance(1);
  ASSERT_EQ(harness.shown.size(), 1U);
  EXPECT_EQ(harness.shown[0].timeMs, 500);
  EXPECT_EQ(controller.frameIndex(), 1);
  EXPECT_EQ(controller.frameCount(), 2);
  harness.clock->advance(299);
  EXPECT_TRUE(controller.playing());
  harness.clock->advance(1);
  // Play-once: the sequence stops on its last frame at that frame's deadline.
  EXPECT_FALSE(controller.playing());
  EXPECT_EQ(controller.frameIndex(), 1);
  EXPECT_EQ(harness.shown.size(), 1U);
  EXPECT_FALSE(harness.clock->armed());
}

TEST(AnimationController, FrameZeroHandoffUsesTheCorrectTimingOrigin) {
  for (const bool samePixels : {true, false}) {
    Harness harness({500, 300});
    harness.script.onRead = [&](const std::atomic_bool&) {
      if (harness.script.reads == 1) {
        harness.clock->advance(200);
      }
    };
    harness.start(samePixels ? 0 : 41);
    EXPECT_EQ(harness.ids(), samePixels ? std::vector<int>{} : std::vector<int>{0});
    if (!samePixels) {
      EXPECT_EQ(harness.shown.front().timeMs, 200);
    }
    const auto deadline = samePixels ? 500 : 700;
    harness.clock->advance(deadline - 201);
    EXPECT_EQ(harness.controller->frameIndex(), 0);
    harness.clock->advance(1);
    ASSERT_FALSE(harness.shown.empty());
    EXPECT_EQ(harness.shown.back().timeMs, deadline);
    EXPECT_EQ(harness.shown.back().id, 1);
  }
}

TEST(AnimationController, ClampsShortDelaysAndKeepsLongOnes) {
  static_assert(clampFrameDelay(0) == 100);
  static_assert(clampFrameDelay(5) == 100);
  static_assert(clampFrameDelay(10) == 100);
  static_assert(clampFrameDelay(11) == 11);
  static_assert(clampFrameDelay(200) == 200);
  Harness harness({0, 5, 10, 11, 100, 200});
  harness.start();
  harness.clock->advance(2000);
  ASSERT_EQ(harness.shown.size(), 5U);
  const std::array<qint64, 5> expected{100, 200, 300, 311, 411};
  for (size_t i = 0; i < expected.size(); ++i) {
    EXPECT_EQ(harness.shown.at(i).timeMs, expected.at(i)) << "frame " << i + 1;
    EXPECT_EQ(harness.shown.at(i).id, static_cast<int>(i) + 1);
  }
  EXPECT_FALSE(harness.controller->playing());
}

TEST(AnimationController, PlaysOnceWhenNoLoopIsDeclared) {
  Harness harness({100, 100, 100, 100, 100});
  harness.start();
  harness.clock->advance(10000);
  EXPECT_EQ(harness.ids(), (std::vector<int>{1, 2, 3, 4}));
  EXPECT_EQ(harness.controller->frameIndex(), 4);
  EXPECT_FALSE(harness.controller->playing());
  EXPECT_EQ(harness.script.rewinds, 0);
}

TEST(AnimationController, InfiniteLoopRewindsAndKeepsPlaying) {
  Harness harness({100, 100, 100}, 0);
  harness.start();
  harness.clock->advance(100 * 3 * 5);
  EXPECT_TRUE(harness.controller->playing());
  EXPECT_GE(harness.script.rewinds, 4);
  ASSERT_GT(harness.shown.size(), 6U);  // beyond twice the frame count
  const auto ids = harness.ids();
  for (size_t i = 0; i < ids.size(); ++i) {
    EXPECT_EQ(ids[i], static_cast<int>((i + 1) % 3));
  }
  // The loop is seamless: one frame every 100 ms, no burst and no gap.
  for (size_t i = 0; i < harness.shown.size(); ++i) {
    EXPECT_EQ(harness.shown[i].timeMs, static_cast<qint64>(100 * (i + 1)));
  }
}

TEST(AnimationController, PositiveDeclarationRepeatsAfterTheFirstPlay) {
  // GIF declares N repeats after the first play, so a loop count of 2 shows three plays in total.
  Harness harness({100, 100}, 2);
  harness.start();
  harness.clock->advance(10000);
  EXPECT_EQ(harness.ids(), (std::vector<int>{1, 0, 1, 0, 1}));
  EXPECT_EQ(harness.script.rewinds, 2);
  EXPECT_FALSE(harness.controller->playing());
  EXPECT_EQ(harness.controller->frameIndex(), 1);
}

TEST(AnimationController, ToggleAfterFinishReplaysFromFrameZero) {
  Harness harness({100, 100});
  harness.start();
  harness.clock->advance(1000);
  ASSERT_FALSE(harness.controller->playing());
  ASSERT_TRUE(harness.controller->canToggle());
  harness.controller->toggle();
  EXPECT_TRUE(harness.controller->playing());
  EXPECT_EQ(harness.controller->frameIndex(), 0);
  harness.clock->advance(100);
  EXPECT_EQ(harness.controller->frameIndex(), 1);
}

TEST(AnimationController, PauseKeepsTheRemainingDelayAndNeverRereads) {
  Harness harness({200, 200, 200});
  harness.start();
  harness.clock->advance(200);
  ASSERT_EQ(harness.controller->frameIndex(), 1);
  harness.clock->advance(50);
  const int reads = harness.script.reads;
  harness.controller->toggle();
  EXPECT_TRUE(harness.controller->userPaused());
  EXPECT_FALSE(harness.controller->playing());
  EXPECT_FALSE(harness.clock->armed());
  harness.clock->advance(10000);
  EXPECT_EQ(harness.controller->frameIndex(), 1);
  harness.controller->toggle();
  EXPECT_TRUE(harness.controller->playing());
  EXPECT_EQ(harness.script.reads, reads);
  harness.clock->advance(149);
  EXPECT_EQ(harness.controller->frameIndex(), 1);
  harness.clock->advance(1);
  EXPECT_EQ(harness.controller->frameIndex(), 2);
}

TEST(AnimationController, DamagedFrameStopsPlaybackOnTheLastGoodFrame) {
  Harness harness({100, 100, 100, 100});
  harness.script.damagedAt = 2;
  harness.start();
  harness.clock->advance(5000);
  const auto& controller = *harness.controller;
  EXPECT_EQ(controller.failureNotice(), QStringLiteral("Playback stopped: damaged frame"));
  EXPECT_FALSE(controller.playing());
  EXPECT_FALSE(controller.canToggle());
  EXPECT_EQ(controller.frameIndex(), 1);
  const auto before = harness.shown.size();
  harness.controller->toggle();
  EXPECT_FALSE(controller.playing());
  EXPECT_EQ(harness.shown.size(), before);
}

TEST(AnimationController, FrameLimitsMatchTheStaticPath) {
  EXPECT_TRUE(acceptableSize({8000, 8000}));  // exactly 64 million pixels
  EXPECT_FALSE(acceptableSize({8001, 8000}));
  EXPECT_FALSE(acceptableSize({32769, 1}));
  EXPECT_FALSE(acceptableSize({0, 10}));
  EXPECT_FALSE(acceptableImage(QImage()));
  EXPECT_TRUE(acceptableImage(QImage(4, 4, QImage::Format_ARGB32_Premultiplied)));
}

TEST(AnimationController, HighBitDepthFramesRespectTheDecodedByteLimit) {
  for (const int height : {4096, 4097}) {
    const QImage image(8192, height, QImage::Format_RGBA64);
    ASSERT_FALSE(image.isNull());
    ASSERT_TRUE(acceptableSize(image.size()));
    EXPECT_EQ(image.sizeInBytes(), 8192LL * height * 8);
    EXPECT_EQ(acceptableImage(image), height == 4096);
  }
}

TEST(AnimationController, SingleFrameSourceNeverBecomesAnimated) {
  Harness harness({100});
  harness.start();
  EXPECT_FALSE(harness.controller->animated());
  EXPECT_FALSE(harness.controller->canToggle());
  EXPECT_FALSE(harness.controller->playing());
  EXPECT_TRUE(harness.controller->failureNotice().isEmpty());
  harness.controller->toggle();
  EXPECT_FALSE(harness.controller->userPaused());
  EXPECT_EQ(harness.controller->frameCount(), 1);
  EXPECT_EQ(harness.script.closes, 1);
}

TEST(AnimationController, StopDiscardsThePlaybackSession) {
  Harness harness({100, 100, 100}, 0);
  harness.start();
  harness.clock->advance(100);
  harness.controller->stop();
  EXPECT_FALSE(harness.controller->animated());
  EXPECT_FALSE(harness.controller->playing());
  EXPECT_EQ(harness.controller->frameCount(), 0);
  const auto shown = harness.shown.size();
  harness.clock->advance(10000);
  EXPECT_EQ(harness.shown.size(), shown);
}

TEST(AnimationController, PauseReasonsAreIndependentAndOrderInsensitive) {
  // Every order of applying and removing the three reasons must end in the same effective state.
  std::array<int, 3> order{0, 1, 2};
  bool more = true;
  while (more) {
    for (int mask = 0; mask < 8; ++mask) {
      Harness harness({100, 100, 100}, 0);
      harness.start();
      auto apply = [&](int reason, bool enabled) {
        if (reason == 0 && enabled != harness.controller->userPaused()) {
          harness.controller->toggle();
        } else if (reason == 1) {
          harness.controller->setSuspendedByModal(enabled);
        } else if (reason == 2) {
          harness.controller->setSuspendedByWindow(enabled);
        }
      };
      for (int reason : order) {
        apply(reason, ((mask >> reason) & 1) != 0);
      }
      const bool expected = mask == 0;
      EXPECT_EQ(harness.controller->playing(), expected) << "mask " << mask;
      EXPECT_EQ(harness.controller->userPaused(), (mask & 1) != 0);
      EXPECT_EQ(harness.clock->armed(), expected);
      // Removing the reasons in the reverse order returns to playing, unless the user paused.
      for (int i = 2; i >= 0; --i) {
        apply(order.at(static_cast<size_t>(i)), false);
      }
      EXPECT_TRUE(harness.controller->playing());
    }
    more = std::ranges::next_permutation(order).found;
  }
}

TEST(AnimationController, ModalCloseDoesNotResumeAUserPause) {
  Harness harness({100, 100, 100}, 0);
  harness.start();
  harness.controller->toggle();
  harness.controller->setSuspendedByModal(true);
  harness.controller->setSuspendedByModal(false);
  EXPECT_FALSE(harness.controller->playing());
  harness.controller->setSuspendedByWindow(true);
  harness.controller->setSuspendedByWindow(false);
  EXPECT_FALSE(harness.controller->playing());
  harness.controller->toggle();
  EXPECT_TRUE(harness.controller->playing());
}

TEST(AnimationController, MemoryDoesNotGrowWithFrameCount) {
  Harness harness(std::vector<int>(100, 100), 0);
  int firstPeak = 0;
  for (int run = 0; run < 10; ++run) {
    harness.shown.clear();
    harness.script.peak = 0;
    harness.start();
    harness.clock->advance(100 * 250);
    ASSERT_GT(harness.shown.size(), 100U);
    // Displayed frame, one look-ahead and the frame in flight: never a list of frames.
    EXPECT_LE(harness.script.peak, 4) << "run " << run;
    if (run == 0) {
      firstPeak = harness.script.peak;
    }
    EXPECT_EQ(harness.script.peak, firstPeak) << "run " << run;
    harness.controller->stop();
    EXPECT_EQ(harness.script.outstanding, 0) << "run " << run;
  }
}

TEST(FrameStreamer, DropsResultsOfAStaleGeneration) {
  FakeScript script;
  script.delaysMs = {100, 100, 100};
  auto current = std::make_shared<std::atomic<quint64>>(1);
  std::vector<StreamEvent::Kind> delivered;
  FrameStreamer streamer([&] { return std::make_unique<FakeFrameSource>(script); }, current,
                         [&](const StreamEvent& event) { delivered.push_back(event.kind); });
  // The session is replaced while frame 1 is being read: its result must never be delivered.
  int reads = 0;
  auto cancelled = std::make_shared<std::atomic_bool>(false);
  script.onRead = [&](const std::atomic_bool&) {
    if (++reads == 2) {
      current->store(2);
    }
  };
  streamer.open(1, QStringLiteral("fake.gif"), fakeImage(script, 0), cancelled);
  EXPECT_EQ(delivered, (std::vector<StreamEvent::Kind>{StreamEvent::Kind::Opened}));
  streamer.readNext(1);  // stale command: no work at all
  EXPECT_EQ(script.reads, 2);
  delivered.clear();
  streamer.open(1, QStringLiteral("fake.gif"), fakeImage(script, 0), cancelled);  // stale open is skipped
  EXPECT_TRUE(delivered.empty());
}

TEST(FrameStreamer, OpenedPublishesLoopDeclarationBeforeLookAhead) {
  FakeScript script;
  script.delaysMs = {100, 100};
  script.loopDeclaration = 2;
  const auto current = std::make_shared<std::atomic<quint64>>(1);
  std::vector<StreamEvent> events;
  FrameStreamer streamer([&] { return std::make_unique<FakeFrameSource>(script); }, current,
                         [&](StreamEvent event) { events.push_back(std::move(event)); });
  script.onRead = [&](const std::atomic_bool&) {
    if (script.reads == 2) {
      ASSERT_EQ(events.size(), 1U);
      EXPECT_EQ(events.front().kind, StreamEvent::Kind::Opened);
      EXPECT_EQ(events.front().loop_declaration, 2);
    }
  };
  streamer.open(1, QStringLiteral("fake.gif"), fakeImage(script, 0), std::make_shared<std::atomic_bool>(false));
  ASSERT_EQ(events.size(), 2U);
  EXPECT_EQ(events.back().kind, StreamEvent::Kind::Frame);
  streamer.retire();
}

TEST(AnimationController, ShutdownCancelsAnActiveReadBeforeRetirement) {
  FakeScript script;
  script.delaysMs = {100, 100};
  std::atomic_bool reading{false};
  std::atomic_bool cancellationObserved{false};
  script.onRead = [&](const std::atomic_bool& cancelled) {
    if (script.reads == 2) {
      reading = true;
      const QDeadlineTimer deadline(5000);
      while (!cancelled.load() && !deadline.hasExpired()) {
        QThread::msleep(1);
      }
      cancellationObserved = cancelled.load();
    }
  };
  AnimationController controller(
      std::make_unique<ManualPlaybackClock>(), [&] { return std::make_unique<FakeFrameSource>(script); },
      AnimationController::Execution::Threaded);
  QSignalSpy frames(&controller, &AnimationController::frameReady);
  QSignalSpy finished(&controller, &AnimationController::shutdownFinished);
  controller.start("fake.gif", fakeImage(script, 0));
  ASSERT_TRUE(QTest::qWaitFor([&] { return reading.load(); }));
  controller.shutdown();
  ASSERT_TRUE(finished.wait(3000));
  EXPECT_TRUE(cancellationObserved);
  EXPECT_EQ(script.closes, 1);
  EXPECT_TRUE(frames.isEmpty());
  EXPECT_EQ(script.outstanding, 0);
}

TEST(AnimationController, ThreadedPlaybackOfARealGifThenStopAndShutdown) {
  if (!viewer_test::gifPlaybackAvailable()) {
    GTEST_SKIP() << "A protected GIF-capable Images runtime is required";
  }
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  QFile file(dir.filePath("loop.gif"));
  ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  file.write(gif::bytes("GIF89a",
                        {
                            {.delayCs = 3, .second = false},
                            {.delayCs = 3, .second = true},
                            {.delayCs = 3, .second = false},
                            {.delayCs = 3, .second = true},
                        },
                        0));
  file.close();
  AnimationController controller(
      std::make_unique<QtPlaybackClock>(), [] { return makeGifFrameSource(viewer_test::imageRuntime.directory); },
      AnimationController::Execution::Threaded);
  QImage displayed(1, 1, QImage::Format_ARGB32_Premultiplied);
  displayed.fill(Qt::red);
  QSignalSpy frames(&controller, &AnimationController::frameReady);
  controller.start(file.fileName(), displayed);
  ASSERT_TRUE(QTest::qWaitFor([&] { return controller.animated(); }, 3000));
  EXPECT_TRUE(QTest::qWaitFor([&] { return frames.count() >= 6; }, 3000));  // looped past four frames
  EXPECT_EQ(controller.frameCount(), 4);
  // Restarting mid-decode and stopping must neither crash nor publish stale frames.
  controller.start(file.fileName(), displayed);
  controller.stop();
  const auto count = frames.count();
  QTest::qWait(150);
  EXPECT_EQ(frames.count(), count);
  EXPECT_FALSE(controller.animated());
  controller.start(file.fileName(), displayed);
  ASSERT_TRUE(QTest::qWaitFor([&] { return controller.animated(); }, 3000));
  QSignalSpy finished(&controller, &AnimationController::shutdownFinished);
  controller.shutdown();
  EXPECT_TRUE(finished.wait(3000));
}

TEST(AnimationController, TruncatedRealGifKeepsTheDisplayedFrame) {
  if (!viewer_test::gifPlaybackAvailable()) {
    GTEST_SKIP() << "A protected GIF-capable Images runtime is required";
  }
  QTemporaryDir dir;
  ASSERT_TRUE(dir.isValid());
  auto bytes = gif::bytes(
      "GIF89a", {{.delayCs = 3, .second = false}, {.delayCs = 3, .second = true}, {.delayCs = 3, .second = false}}, 0);
  // The sandbox validates GIF framing before handing off frame zero.
  bytes.chop(6);
  QFile file(dir.filePath("truncated.gif"));
  ASSERT_TRUE(file.open(QIODevice::WriteOnly));
  file.write(bytes);
  file.close();
  AnimationController controller(
      std::make_unique<QtPlaybackClock>(), [] { return makeGifFrameSource(viewer_test::imageRuntime.directory); },
      AnimationController::Execution::Threaded);
  QImage displayed(1, 1, QImage::Format_ARGB32_Premultiplied);
  displayed.fill(Qt::red);
  QSignalSpy frames(&controller, &AnimationController::frameReady);
  controller.start(file.fileName(), displayed);
  ASSERT_TRUE(QTest::qWaitFor([&] { return !controller.failureNotice().isEmpty(); }, 3000))
      << "animated=" << controller.animated() << " count=" << controller.frameCount();
  EXPECT_EQ(controller.failureNotice(), QStringLiteral("Playback stopped: damaged frame"));
  EXPECT_FALSE(controller.canToggle());
  EXPECT_FALSE(controller.playing());
  EXPECT_TRUE(frames.isEmpty());
  controller.stop();
  EXPECT_TRUE(controller.failureNotice().isEmpty());
}

TEST(AnimationController, FrameNotificationsDoNotPublishUnchangedMetadata) {
  Harness harness({100, 100, 100}, 0);
  QSignalSpy state(harness.controller.get(), &AnimationController::stateChanged);
  QSignalSpy index(harness.controller.get(), &AnimationController::frameIndexChanged);
  harness.start();
  state.clear();
  harness.clock->advance(700);
  EXPECT_EQ(state.count(), 1);  // The first clean exhaustion establishes the count.
  EXPECT_EQ(harness.controller->frameCount(), 3);
  state.clear();
  EXPECT_EQ(index.count(), 7);
  harness.controller->toggle();
  EXPECT_EQ(state.count(), 1);
  harness.controller->toggle();
  EXPECT_EQ(state.count(), 2);
  harness.controller->stop();
  EXPECT_EQ(state.count(), 3);
  EXPECT_EQ(index.count(), 8);
  harness.controller->stop();
  EXPECT_EQ(state.count(), 3);
  EXPECT_EQ(index.count(), 8);
}
