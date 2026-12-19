#include <QtTest>

#include "streaming/bitratepolicy.h"
#include "streaming/framedelay.h"

#include <functional>

// Windows are half a second; a 120 FPS stream delivers about 60 frames per window.
class BitratePolicyTest : public QObject
{
    Q_OBJECT

    using Window = BitratePolicy::Window;

    static BitratePolicy::State fresh(int ceiling = 84000, int fps = 120, bool inPlace = false)
    {
        auto s = BitratePolicy::initial(ceiling, fps);
        s.inPlaceChanges = inPlace;
        return s;
    }

    static Window win(uint32_t received, uint32_t events = 0, uint32_t lost = 0, int delayMs = 0, bool outage = false)
    {
        Window w;
        w.received = received;
        w.lossEvents = events;
        w.lostFrames = lost;
        w.longestLossEvent = events ? lost / events : 0;
        w.queueDelayMs = delayMs;
        w.outage = outage;
        return w;
    }

    // Apply one window and take the decision, as the adapter does on success
    static int step(BitratePolicy::State& s, const Window& w)
    {
        s.currentKbps = BitratePolicy::decide(s, w);
        return s.currentKbps;
    }

    static int clean(BitratePolicy::State& s, int ticks, uint32_t received = 65, int delayMs = 0)
    {
        for (int i = 0; i < ticks; i++) {
            step(s, win(received, 0, 0, delayMs));
        }
        return s.currentKbps;
    }

    // Loss in 3 windows in a row: sustained loss, which cuts
    static int sustainedLoss(BitratePolicy::State& s)
    {
        step(s, win(55, 1, 5));
        step(s, win(55, 1, 5));
        return step(s, win(55, 1, 5));
    }

    struct Frame { double netMs = 5; double heldMs = 2; double stampedLateMs = 0; };

    // A 90 fps stream on a perfect or given network, through the same meter and
    // baseline the app uses. Returns the bitrate after each half second.
    static QVector<int> stream(BitratePolicy::State& s, double seconds, std::function<Frame(int)> frame)
    {
        FrameDelayMeter meter;
        DelayBaseline baseline;
        QVector<int> rates;
        int n = 0;
        for (int tick = 0; tick < seconds * 2; tick++) {
            for (int i = 0; i < 45; i++, n++) {
                const Frame f = frame(n);
                const double startUs = 5000000.0 + n * 1000000.0 / 90;
                meter.frame(uint64_t(startUs + (f.heldMs + f.netMs) * 1000),
                            uint32_t((startUs + f.stampedLateMs * 1000) * 90 / 1000), uint32_t(f.heldMs * 1000));
            }
            const auto sample = meter.take();
            Window w = win(45);
            w.queueDelayMs = baseline.add(sample);
            w.delayUnmeasured = !sample.known && sample.leftOut > 0;
            rates.append(step(s, w));
        }
        return rates;
    }

    static BitratePolicy::State deck(int minimumKbps = 0)
    {
        auto s = BitratePolicy::initial(27500, 90, 0, 0, minimumKbps);
        s.inPlaceChanges = true;
        return s;
    }

private slots:
    // Steam Deck, 2026-12-18 22:39: two frames the host had held through a freeze
    // were stamped 422 and 166 ms after their held time began. 27.5 fell to
    // 9.5 Mbps and stayed there, on a network that was fine.
    void framesTheHostHeldThroughAFreezeDoNotCut()
    {
        for (const auto& late : {QVector<int>{1}, QVector<int>{0, 1}, QVector<int>{1, 0}, QVector<int>{1, 1}}) {
            auto s = deck();
            const auto rates = stream(s, 150, [&](int n) {
                Frame f;
                if (n == 14 * 90 && late[0]) { f.heldMs = 417; f.stampedLateMs = 422; }
                if (n == 93 * 90 && late.size() > 1 && late[1]) { f.heldMs = 160; f.stampedLateMs = 166; }
                return f;
            });
            QCOMPARE(*std::min_element(rates.begin(), rates.end()), 27500);
        }
    }

    // Every size of mistake, alone or in a burst of 13 (the host moved 13 stamps in 10 s)
    void noSizeOfStampMistakeCuts()
    {
        for (double held = 3; held <= 700; held += 7) {
            auto s = deck();
            const auto rates = stream(s, 90, [&](int n) {
                Frame f;
                if (n >= 1260 && n < 2160 && n % 70 == 0) { f.heldMs = held; f.stampedLateMs = held; }
                return f;
            });
            QVERIFY2(*std::min_element(rates.begin(), rates.end()) == 27500, qPrintable(QString::number(held)));
        }
    }

    void aHostThatIsAlwaysSlowIsStillMeasured()
    {
        // A busy GPU: every frame held 30-60 ms. A 60 ms network queue still cuts
        auto s = deck();
        const auto rates = stream(s, 40, [](int n) {
            Frame f;
            f.heldMs = 30 + n % 31;
            f.netMs = n >= 20 * 90 ? 65 : 5;
            return f;
        });
        QCOMPARE(rates[39], 27500);
        QVERIFY(rates.last() < 27500);
        // And turning slow is not a queue
        auto t = deck();
        const auto turned = stream(t, 60, [](int n) {
            Frame f;
            f.heldMs = n >= 20 * 90 ? 45 : 2;
            return f;
        });
        QCOMPARE(*std::min_element(turned.begin(), turned.end()), 27500);
    }

    void aWindowWithNothingMeasuredIsNeutral()
    {
        auto s = deck();
        sustainedLoss(s);
        clean(s, 4, 45);
        const int before = s.cleanTicks;
        Window w = win(45);
        w.delayUnmeasured = true;
        step(s, w);
        QCOMPARE(s.cleanTicks, before);
    }

    void theBaselineSaysWhereItCameFrom()
    {
        DelayBaseline b;
        FrameDelayMeter::Sample low, high;
        low.known = high.known = true;
        low.minDelayUs = 1000;
        low.minHeldUs = 700;
        high.minDelayUs = 41000;
        QCOMPARE(b.add(low), 0);
        for (int i = 1; i < DelayBaseline::kWindows; i++) {
            QCOMPARE(b.add(high), 40);
            QCOMPARE(b.ageWindows(), i);
            QCOMPARE(b.heldUs(), 700u);
        }
        QCOMPARE(b.add(high), 0);           // the low one has aged out
        QCOMPARE(b.add(FrameDelayMeter::Sample()), 0);
    }

    void theMeterFollowsTheTimestampWrap()
    {
        FrameDelayMeter m;
        m.frame(1000000, 0xFFFFFF00U, 2000);
        const auto before = m.take();
        m.frame(1000000 + 512 * 1000 / 90, 0x100U, 2000);
        QVERIFY(qAbs(m.take().minDelayUs - before.minDelayUs) <= 12);
    }

    void aQueueACutDoesNotMoveIsCutForOnce()
    {
        auto s = deck();
        for (int i = 0; i < 100; i++) step(s, win(45, 0, 0, 120 + i % 5));
        QCOMPARE(s.currentKbps, 23500);
        // Gone: straight back
        QCOMPARE(clean(s, 10, 45), 27500);
    }

    void aQueueThatGrowsOrLosesOrSlowsTheControlLinkCutsAgain()
    {
        auto grows = deck();
        for (int i = 0; i < 40; i++) step(grows, win(45, 0, 0, 120 + i * 5));
        QCOMPARE(grows.currentKbps, grows.floorKbps);
        auto loses = deck();
        for (int i = 0; i < 60; i++) step(loses, win(45, i % 2, i % 2, 120));
        QCOMPARE(loses.currentKbps, loses.floorKbps);
        auto slows = deck();
        for (int i = 0; i < 60; i++) {
            Window w = win(45, 0, 0, 120);
            w.linkDelayMs = 30;
            step(slows, w);
        }
        QCOMPARE(slows.currentKbps, slows.floorKbps);
    }

    void aDeviceMinimumIsNeverCrossed()
    {
        auto s = deck(20000);
        QCOMPARE(s.floorKbps, 20000);
        for (int i = 0; i < 60; i++) step(s, win(30, 2, 10));
        QCOMPARE(s.currentKbps, 20000);
        Window collapse = win(0);
        collapse.unrecoverableFrames = 45;
        auto c = deck(20000);
        QCOMPARE(step(c, collapse), 20000);
        // A bitrate set below the minimum by hand wins; the Mac's 45 stays
        QCOMPARE(BitratePolicy::initial(12000, 90, 0, 0, 20000).floorKbps, 12000);
        QCOMPARE(BitratePolicy::initial(60000, 120, 0, 0, 0).floorKbps, 45000);
        QCOMPARE(BitratePolicy::initial(60000, 90, 0, 0, 20000).floorKbps, 45000);
    }

    void initialState()
    {
        auto s = fresh();
        QCOMPARE(s.currentKbps, 84000);
        QCOMPARE(s.capKbps, 84000);
        QCOMPARE(s.floorKbps, 45000);   // never below 45 Mbps at the user's 84 Mbps
        // A bitrate set below 45 Mbps by hand keeps 35% of it as the floor
        QCOMPARE(BitratePolicy::initial(30000, 120).floorKbps, 10500);
        QCOMPARE(BitratePolicy::initial(45000, 120).floorKbps, 45000);
        QCOMPARE(s.expectedFramesPerWindow, 60);
    }

    void anIsolatedLossEventDoesNotCut()
    {
        auto s = fresh();
        clean(s, 10);
        // One event, even one that discarded 24 frames waiting for its recovery frame
        QCOMPARE(step(s, win(36, 1, 24)), 84000);
        QCOMPARE(s.cleanTicks, 0);
        QCOMPARE(clean(s, 20), 84000);
        // Another one long after the first is isolated too
        QCOMPARE(step(s, win(50, 1, 10)), 84000);
    }

    void sustainedLossCutsFifteenPercentAndRemembersTheKnee()
    {
        auto s = fresh();
        QCOMPARE(sustainedLoss(s), 71500);
        QCOMPARE(s.capKbps, 75500);   // 90% of the 84000 that failed
        // Four events within 2 s are sustained too, even in one window
        auto t = fresh();
        QCOMPARE(step(t, win(50, 4, 8)), 71500);
    }

    // A busy scene's big frames are the likeliest to lose a packet; cutting for
    // a few such losses lowered the bitrate exactly when demand rose
    void lossEventsCloseTogetherDoNotCut()
    {
        auto s = fresh();
        QCOMPARE(step(s, win(55, 1, 5)), 84000);
        QCOMPARE(step(s, win(60)), 84000);
        QCOMPARE(step(s, win(55, 1, 5)), 84000);
        auto t = fresh();
        QCOMPARE(step(t, win(50, 2, 8)), 84000);
        QCOMPARE(step(t, win(60)), 84000);
        // Loss in 3 of the last 4 windows is sustained
        QCOMPARE(step(t, win(55, 1, 5)), 84000);
        QCOMPARE(step(t, win(55, 1, 5)), 71500);
    }

    void lossEventsFarApartAreNotRepeated()
    {
        auto s = fresh();
        step(s, win(55, 1, 5));
        clean(s, 10);                 // 5 s later
        QCOMPARE(step(s, win(55, 1, 5)), 84000);
    }

    void outagesNeverCut()
    {
        auto s = fresh();
        // No packets at all for 250 ms or more, repeatedly
        QCOMPARE(step(s, win(10, 1, 30, 300, true)), 84000);
        QCOMPARE(step(s, win(20, 1, 30, 300, true)), 84000);
        // One event that lost 40+ frames is an outage too, even without the flag
        QCOMPARE(step(s, win(20, 1, 120)), 84000);
        QCOMPARE(s.cleanTicks, 0);
        QVERIFY(s.holdTicks > 0);
    }

    // Packets arrive but every frame is lost, so the decoder waits for a recovery
    // frame and reports nothing: half of each frame lost for 60 s at 55 Mbps over
    // Wi-Fi never cut, because the windows looked like a still screen.
    void framesLostWhileWaitingForRecoveryCut()
    {
        auto s = fresh();
        Window starved = win(0);
        starved.unrecoverableFrames = 20;
        QCOMPARE(step(s, starved), 71500);
        // Every frame lost is a collapse: straight to the floor
        auto c = fresh();
        starved.unrecoverableFrames = 60;
        QCOMPARE(step(c, starved), c.floorKbps);
        // A real outage (no packets) still never cuts
        auto t = fresh();
        Window outage = win(0, 0, 0, 0, true);
        outage.unrecoverableFrames = 60;
        QCOMPARE(step(t, outage), 84000);
        // A few lost frames in a still window are not enough to judge
        auto u = fresh();
        Window few = win(0);
        few.unrecoverableFrames = 3;
        QCOMPARE(step(u, few), 84000);
    }

    void ignoredLossesDoNotCountTowardALaterCut()
    {
        // After an outage, one stray loss is isolated
        auto s = fresh();
        step(s, win(10, 1, 120, 0, true));
        clean(s, 5);
        QCOMPARE(step(s, win(55, 1, 2)), 84000);
        // After a cut, a loss during the hold and one just after it are isolated too
        auto t = fresh();
        sustainedLoss(t);                      // 71500
        QCOMPARE(step(t, win(55, 1, 2)), 71500);   // inside the hold: ignored
        clean(t, 3);
        QCOMPARE(step(t, win(55, 1, 2)), 71500);   // first loss after the cut: isolated
    }

    void aStillScreenIsNotAnOutage()
    {
        auto s = fresh(84000, 120, true);
        sustainedLoss(s);
        // No packets for seconds at a time but no loss: neutral, and the climb continues
        for (int i = 0; i < 10; i++) {
            step(s, win(0, 0, 0, 0, true));
        }
        QCOMPARE(clean(s, 6), 84000);
    }

    void longRecoveriesInAStandingQueueAreCongestion()
    {
        auto s = fresh();
        // 50-frame events while every frame is 150 ms late: congestion, not an outage
        step(s, win(40, 1, 50, 150));
        QCOMPARE(step(s, win(40, 1, 50, 150)), 71500);
    }

    void cutsAtTheFloorChangeNothing()
    {
        auto s = fresh();
        s.currentKbps = s.floorKbps;
        const int wait = s.capLiftWaitTicks;
        for (int i = 0; i < 20; i++) {
            step(s, win(30, 2, 10));
        }
        QCOMPARE(s.currentKbps, 45000);
        QCOMPARE(s.capLiftWaitTicks, wait);
        QCOMPARE(s.cutsSinceReset, 0);
    }

    void lossDuringTheHoldIsIgnored()
    {
        auto s = fresh();
        sustainedLoss(s);              // 71500, hold 2 s (4 windows)
        QCOMPARE(step(s, win(40, 2, 10)), 71500);
        QCOMPARE(step(s, win(40, 2, 10)), 71500);
        QCOMPARE(step(s, win(40, 2, 10)), 71500);
        QCOMPARE(step(s, win(40, 2, 10)), 71500);
        // Hold over: loss that continues cuts again once it is sustained
        QCOMPARE(step(s, win(40, 2, 10)), 71500);
        QCOMPARE(step(s, win(40, 2, 10)), 61000);
    }

    void aStandingQueueCutsWithoutLoss()
    {
        auto s = fresh();
        // 30 ms over the baseline for 1 s: not yet
        QCOMPARE(step(s, win(60, 0, 0, 30)), 84000);
        QCOMPARE(step(s, win(60, 0, 0, 30)), 84000);
        // 1.5 s: a standing queue
        QCOMPARE(step(s, win(60, 0, 0, 30)), 71500);
        // 100 ms or more cuts after 1 s
        auto t = fresh();
        QCOMPARE(step(t, win(60, 0, 0, 150)), 84000);
        QCOMPARE(step(t, win(60, 0, 0, 150)), 71500);
        // Jitter under 25 ms never cuts
        auto u = fresh();
        QCOMPARE(clean(u, 50, 60, 22), 84000);
    }

    // One clean, full window whose frames used this share of the current bitrate
    static int content(BitratePolicy::State& s, double usedShare, int ticks)
    {
        for (int i = 0; i < ticks; i++) {
            Window w = win(60);
            w.usedKbps = int(s.currentKbps * usedShare);
            step(s, w);
        }
        return s.currentKbps;
    }

    static BitratePolicy::State boostable(int boostKbps = 90000, bool inPlace = true)
    {
        auto s = BitratePolicy::initial(60000, 120, 0, boostKbps);
        s.inPlaceChanges = inPlace;
        return s;
    }

    void busyScenesGoAboveTheUsersBitrate()
    {
        auto s = boostable();
        QCOMPARE(s.currentKbps, 60000);
        // 80% of the bitrate used: busy. The first step comes after 3 s
        QCOMPARE(content(s, 0.8, 5), 60000);
        QCOMPARE(content(s, 0.8, 1), 66000);
        QVERIFY(s.cutReason[0] == '\0');
        // It keeps climbing to the boost ceiling, never past it
        QCOMPARE(content(s, 0.8, 60), 90000);
        QCOMPARE(content(s, 0.8, 20), 90000);
    }

    void lightContentStaysAtTheUsersBitrate()
    {
        auto s = boostable();
        QCOMPARE(content(s, 0.3, 60), 60000);
        // Neither busy nor light holds where it is
        QCOMPARE(content(s, 0.5, 60), 60000);
        // 60% used is busy
        QCOMPARE(content(s, 0.6, 6), 66000);
    }

    void lighterContentHandsTheBoostBack()
    {
        auto s = boostable();
        content(s, 0.8, 60);
        QCOMPARE(s.currentKbps, 90000);
        // 10 s of light content before the first step back, then 10% every 3 s
        QCOMPARE(content(s, 0.3, 19), 90000);
        QCOMPARE(content(s, 0.3, 1), 81000);
        QCOMPARE(QString(s.cutReason), QString("lighter content (percent of the bitrate used)"));
        QCOMPARE(content(s, 0.3, 30), 60000);
        // Never below the user's bitrate that way
        QCOMPARE(content(s, 0.3, 60), 60000);
        // A still screen counts as light
        content(s, 0.8, 60);
        QCOMPARE(s.currentKbps, 90000);
        for (int i = 0; i < 20; i++) step(s, win(2));
        QCOMPARE(s.currentKbps, 81000);
    }

    void aCutWhileBoostedRestsAtTheKnee()
    {
        auto s = boostable();
        content(s, 0.8, 60);
        QCOMPARE(s.currentKbps, 90000);
        QCOMPARE(sustainedLoss(s), 76500);
        QCOMPARE(s.capKbps, 81000);
        // Busy again: back up to the knee only, for a minute
        QCOMPARE(content(s, 0.8, 100), 81000);
        QCOMPARE(content(s, 0.8, 100), 90000);
    }

    static Window delayed(BitratePolicy::State& s, int linkDelayMs, double usedShare = 0.8)
    {
        Window w = win(60);
        w.usedKbps = int(s.currentKbps * usedShare);
        w.linkDelayMs = linkDelayMs;
        return w;
    }

    // Seen at 90 Mbps over Wi-Fi: the round trip went from 30 to 150 ms, then
    // nearly every frame was lost and the bitrate took 20 s to reach the floor
    void aNetworkDelaySpikeCutsBelowTheUsersBitrateAtOnce()
    {
        auto s = boostable();
        content(s, 0.8, 60);
        QCOMPARE(s.currentKbps, 90000);
        Window w = delayed(s, 120);
        w.queueDelayMs = 20;                  // the video shows it too
        QCOMPARE(step(s, w), 51000);
        QCOMPARE(QString(s.cutReason), QString("network delay spike (ms above the baseline)"));
        QVERIFY(s.holdTicks > 0);
        // Below the boost: 15% at once
        auto t = boostable();
        Window lossy = delayed(t, 60, 0.3);
        lossy.lossEvents = 1;
        lossy.lostFrames = 2;
        lossy.longestLossEvent = 2;
        QCOMPARE(step(t, lossy), 51000);
    }

    // Five spikes in one stream cut with no frame lost; the host saw nothing
    void aSpikeAloneOnlyBlocksRaises()
    {
        auto s = fresh(60000, 120, true);
        sustainedLoss(s);                     // 51000
        clean(s, 4);
        for (int i = 0; i < 10; i++) {
            QCOMPARE(step(s, delayed(s, 80, 0.3)), 51000);   // no cut, no raise
        }
        QCOMPARE(clean(s, 6), 60000);
        // At the user's bitrate a lone spike changes nothing
        QCOMPARE(step(s, delayed(s, 80, 0.3)), 60000);
    }

    void aBoostBacksOffAtTheFirstRiseInDelay()
    {
        auto s = boostable();
        content(s, 0.8, 60);
        QCOMPARE(step(s, delayed(s, 30)), 60000);
        QCOMPARE(QString(s.cutReason), QString("network delay rising while boosted (ms above the baseline)"));
        QCOMPARE(s.holdTicks, 0);
        // And it does not boost again while the delay is up
        for (int i = 0; i < 20; i++) step(s, delayed(s, 20));
        QCOMPARE(s.currentKbps, 60000);
        // Flat again: the boost resumes
        QCOMPARE(content(s, 0.8, 12), 72500);
    }

    void aCollapseDropsStraightToTheFloor()
    {
        auto s = boostable();
        content(s, 0.8, 60);
        Window w = win(0);
        w.unrecoverableFrames = 40;
        QCOMPARE(step(s, w), s.floorKbps);
        QCOMPARE(QString(s.cutReason), QString("nearly every frame lost beyond repair (frames)"));
        // Even during a hold
        auto t = boostable();
        sustainedLoss(t);
        QVERIFY(t.holdTicks > 0);
        QCOMPARE(step(t, w), t.floorKbps);
        // A few frames lost beyond repair is not a collapse
        auto u = boostable();
        Window few = win(55);
        few.unrecoverableFrames = 5;
        QCOMPARE(step(u, few), 60000);
    }

    void wifiBoostsInSmallStepsToAQuarterMore()
    {
        auto s = boostable();
        s.cautiousBoost = true;
        QCOMPARE(content(s, 0.8, 6), 63000);
        QCOMPARE(content(s, 0.8, 200), 75000);
    }

    void aBoostThatChokedStaysUnderThatRateForTwoMinutes()
    {
        auto s = boostable();
        content(s, 0.8, 60);
        QCOMPARE(s.currentKbps, 90000);
        QCOMPARE(step(s, delayed(s, 30)), 60000);
        // Busy again: the boost stops at 81000 (90% of the 90000 that choked)
        QCOMPARE(content(s, 0.8, 100), 81000);
        // Two minutes later it may try higher
        QCOMPARE(content(s, 0.8, 160), 90000);
    }

    void encoderPressureFromTheHostReplacesTheShareUsed()
    {
        // 90% used, but the encoder is not losing detail: no boost
        auto s = boostable();
        for (int i = 0; i < 20; i++) {
            Window w = win(60);
            w.usedKbps = int(s.currentKbps * 0.9);
            w.encoderPressure = 0;
            step(s, w);
        }
        QCOMPARE(s.currentKbps, 60000);
        // 40% used, but the encoder is at its max QP: boost
        auto t = boostable();
        for (int i = 0; i < 6; i++) {
            Window w = win(60);
            w.usedKbps = int(t.currentKbps * 0.4);
            w.encoderPressure = 1;
            step(t, w);
        }
        QCOMPARE(t.currentKbps, 66000);
    }

    void aLowerBoostLimitBringsTheBitrateDownAtOnce()
    {
        auto s = boostable();
        content(s, 0.8, 60);
        QCOMPARE(s.currentKbps, 90000);
        s.boostCeilingKbps = 70000;
        QCOMPARE(content(s, 0.8, 1), 70000);
        QCOMPARE(QString(s.cutReason), QString("boost limit lowered (kbps)"));
        QCOMPARE(s.holdTicks, 0);
    }

    void boostOffOrKeyframeHostsNeverGoAbove()
    {
        auto off = boostable(0);
        QCOMPARE(content(off, 0.9, 100), 60000);
        auto keyframe = boostable(90000, false);
        QCOMPARE(content(keyframe, 0.9, 200), 60000);
    }

    void eachCutNamesItsTrigger()
    {
        auto s = fresh();
        sustainedLoss(s);
        QCOMPARE(QString(s.cutReason), QString("windows with loss out of the last 4"));
        QCOMPARE(s.cutReasonValue, 3);
        auto t = fresh();
        step(t, win(50, 4, 8));
        QCOMPARE(QString(t.cutReason), QString("loss events in 2 s"));
        QCOMPARE(t.cutReasonValue, 4);
        auto u = fresh();
        step(u, win(60, 0, 0, 30));
        step(u, win(60, 0, 0, 30));
        step(u, win(60, 0, 0, 31));
        QCOMPARE(QString(u.cutReason), QString("standing queue (ms above the baseline)"));
        QCOMPARE(u.cutReasonValue, 31);
        auto v = fresh();
        step(v, win(60, 0, 0, 150));
        step(v, win(60, 0, 0, 160));
        QCOMPARE(QString(v.cutReason), QString("severe standing queue (ms above the baseline)"));
        QCOMPARE(v.cutReasonValue, 160);
        // A window that does not cut names nothing
        step(v, win(60));
        QCOMPARE(QString(v.cutReason), QString(""));
    }

    void delayAboveTwentyMsBlocksEveryStepUp()
    {
        auto s = fresh(84000, 120, true);
        sustainedLoss(s);
        QCOMPARE(clean(s, 100, 60, 21), 71500);
        QCOMPARE(clean(s, 6), 84000);
    }

    void stillScreenWindowsAreNeutral()
    {
        auto s = fresh(84000, 120, true);
        sustainedLoss(s);
        // A still screen sends a few frames per window: nothing happens either way
        QCOMPARE(clean(s, 100, 3), 71500);
        QCOMPARE(clean(s, 30, 15), 71500);   // under half the expected frames: not clean
    }

    // In-place hosts (no keyframe per change)

    void inPlaceHostsGoStraightBackToTheUsersBitrate()
    {
        auto s = fresh(84000, 120, true);
        sustainedLoss(s);             // 71500, knee 75500
        QCOMPARE(clean(s, 5), 71500); // 3 clean seconds first
        QCOMPARE(clean(s, 1), 84000); // then all the way back in one step
        QCOMPARE(clean(s, 100), 84000);   // never above the user's bitrate
    }

    void theReturnWaitsForTheDelayToSettle()
    {
        auto s = fresh(84000, 120, true);
        sustainedLoss(s);
        for (int i = 0; i < 20; i++) {
            Window w = win(65);
            w.linkDelayMs = 30;
            step(s, w);
        }
        QCOMPARE(s.currentKbps, 71500);
        QCOMPARE(clean(s, 1), 84000);
    }

    // 2026-12-11: the link held 58.5 Mbps but not 60. A failure 47 s after
    // reaching the user's bitrate also counts, so it rests at the knee
    // instead of climbing straight back into the same loss
    void aReturnThatFailsWithinTwoMinutesRestsAtTheKnee()
    {
        auto s = fresh(60000, 120, true);
        sustainedLoss(s);
        clean(s, 6);
        QCOMPARE(s.currentKbps, 60000);
        clean(s, 94);                         // 47 s at 60 Mbps
        sustainedLoss(s);
        QCOMPARE(s.failedReturns, 1);
        QVERIFY(s.kneeRestTicks > 0);
        clean(s, 40);                         // 20 s later: still under the knee
        QVERIFY(s.currentKbps <= s.capKbps);
        QVERIFY(s.currentKbps < 60000);
    }

    // 2026-12-11 benchmark: 60 Mbps failed every time and 58.5 never; a knee
    // rest only delayed the next failure. Two failures at the top lower it.
    void twoFailuresAtTheTopLowerItForTheStream()
    {
        auto s = fresh(60000, 120, true);
        sustainedLoss(s);                     // failure 1 at 60
        QCOMPARE(s.ceilingKbps, 60000);
        clean(s, 400);                        // long clean: back at 60, failures reset
        QCOMPARE(s.currentKbps, 60000);
        sustainedLoss(s);                     // failure 2 at 60
        QCOMPARE(s.ceilingKbps, 56000);
        QVERIFY(s.loweredCeiling);
        clean(s, 2000);
        QVERIFY(s.currentKbps <= 56000);      // never back to 60 this stream
    }

    void aFailedReturnRestsAtTheKnee()
    {
        auto s = fresh(84000, 120, true);
        s.topFailuresToLower = 0;  // the knee rest alone
        sustainedLoss(s);
        clean(s, 6);
        QCOMPARE(s.currentKbps, 84000);
        // Sustained loss again within 30 s of going back: the knee for a minute
        clean(s, 10);
        QCOMPARE(sustainedLoss(s), 71500);
        QCOMPARE(clean(s, 18), 75500);    // 6 s clean, then the knee in two steps
        QCOMPARE(clean(s, 90), 75500);
        clean(s, 40);
        QCOMPARE(s.currentKbps, 84000);     // after the rest, up in steps
        // A cut long after the return (2 min held resets the failures) goes
        // straight back again
        clean(s, 250);
        QCOMPARE(s.failedReturns, 0);
        sustainedLoss(s);
        QCOMPARE(clean(s, 6), 84000);
    }

    // Host advice: the link did not hold 60 Mbps, and the client kept jumping
    // back to it within seconds
    void failedReturnsWaitLongerAndClimbInSteps()
    {
        auto s = fresh(84000, 120, true);
        s.topFailuresToLower = 0;  // the knee rest alone
        sustainedLoss(s);                     // 71500
        QCOMPARE(clean(s, 6), 84000);         // first return: one jump after 3 s
        clean(s, 4);
        sustainedLoss(s);                     // failed return 1: knee 75500 for 1 min
        QCOMPARE(s.failedReturns, 1);
        QCOMPARE(s.kneeRestTicks, 120);
        QCOMPARE(clean(s, 11), 71500);        // 6 s clean needed now
        QCOMPARE(clean(s, 1), 73500);         // half the gap to the knee
        QCOMPARE(clean(s, 6), 75500);
        clean(s, 120);                        // knee rest over: half the gap again, then all of it
        QVERIFY(s.currentKbps == 84000 || s.currentKbps == 80000);
        clean(s, 12);
        QCOMPARE(s.currentKbps, 84000);
        clean(s, 4);
        sustainedLoss(s);                     // failed return 2: the knee rest doubles
        QCOMPARE(s.failedReturns, 2);
        QCOMPARE(s.kneeRestTicks, 240);
        // Two minutes held at the user's bitrate reset it all (one is not enough)
        auto t = fresh(84000, 120, true);
        t.failedReturns = 2;
        t.ticksSinceRestore = 0;
        clean(t, 120);
        QCOMPARE(t.failedReturns, 2);
        clean(t, 120);
        QCOMPARE(t.failedReturns, 0);
    }

    void hostSendStallsCutAtOnceAndBlockRaises()
    {
        auto s = fresh(60000, 120, true);
        Window w = win(60);
        w.sendStalls = 1;
        QCOMPARE(step(s, w), 51000);
        QCOMPARE(QString(s.cutReason), QString("host send stalls (in the last 2 s)"));
        // No step up while stalls continue (no new cut during the hold either)
        for (int i = 0; i < 20; i++) step(s, w);
        QVERIFY(s.currentKbps <= 51000);
        QCOMPARE(clean(s, 6), 60000);
    }

    void inPlaceHostsPauseAfterAnIsolatedLoss()
    {
        auto s = fresh(84000, 120, true);
        sustainedLoss(s);
        QCOMPARE(clean(s, 4), 71500);
        QCOMPARE(step(s, win(55, 1, 3)), 71500);   // isolated: no cut, but not clean
        QCOMPARE(clean(s, 5), 71500);              // 3 clean seconds again first
        QCOMPARE(clean(s, 1), 84000);
    }

    // Keyframe hosts (or not yet identified)

    void keyframeHostsWaitThirtySecondsAndStepFifteenPercent()
    {
        auto s = fresh();
        QCOMPARE(sustainedLoss(s), 71500);
        s.currentKbps = 55000;       // far under the knee of 75500
        QCOMPARE(clean(s, 59), 55000);
        QCOMPARE(clean(s, 1), 63000);   // +15%
        QCOMPARE(clean(s, 17), 63000);  // steps at least 9 s apart
        QCOMPARE(clean(s, 1), 72500);
        QCOMPARE(clean(s, 17), 72500);
        QCOMPARE(clean(s, 1), 75500);   // up to the knee
        QCOMPARE(clean(s, 100), 75500);
    }

    void keyframeHostsSkipTinySteps()
    {
        auto s = fresh();
        sustainedLoss(s);
        s.currentKbps = 74500;          // 1000 kbps (1.3%) under the knee
        QCOMPARE(clean(s, 200), 74500); // not worth a keyframe
    }

    void keyframeHostsProbePastTheKneeAfterFiveMinutes()
    {
        auto s = fresh();
        sustainedLoss(s);                  // 71500, knee 75500
        QCOMPARE(clean(s, 60), 75500);    // 30 s: one step to the knee
        QCOMPARE(clean(s, 539), 75500);   // 599 clean windows since the cut
        QCOMPARE(clean(s, 1), 78000);     // 5 min: 3% past the knee, in one change
        QCOMPARE(clean(s, 599), 78000);
        QCOMPARE(clean(s, 1), 80500);
        for (int i = 0; i < 5000 && s.currentKbps < 84000; i++) {
            clean(s, 1);
        }
        QCOMPARE(s.currentKbps, 84000);
    }

    void keyframeHostsDoubleTheProbeWaitWithEachCut()
    {
        auto s = fresh();
        sustainedLoss(s);                  // 1st cut
        QCOMPARE(s.capLiftWaitTicks, 600);
        clean(s, 10);
        sustainedLoss(s);                  // 2nd cut
        QCOMPARE(s.capLiftWaitTicks, 1200);
        clean(s, 10);
        sustainedLoss(s);                  // 3rd
        QCOMPARE(s.capLiftWaitTicks, 2400);
        clean(s, 10);
        sustainedLoss(s);                  // capped at 20 min
        QCOMPARE(s.capLiftWaitTicks, 2400);
    }

    void theKneeProbeNeverRoundsToNoChange()
    {
        auto s = fresh(9000, 120);
        s.capKbps = 7000;
        s.currentKbps = 7000;
        s.floorKbps = 7000;
        QCOMPARE(clean(s, 600), 7500);
    }

    void neverBelowTheFloor()
    {
        auto s = fresh();
        for (int i = 0; i < 60; i++) {
            step(s, win(30, 2, 10));
        }
        QCOMPARE(s.currentKbps, 45000);
        QVERIFY(s.capKbps >= s.floorKbps);
    }

    void unknownFpsCountsAnyJudgeableWindowAsFull()
    {
        auto s = fresh(84000, 0, true);
        sustainedLoss(s);
        QCOMPARE(clean(s, 6, 10), 84000);
    }
};

QTEST_APPLESS_MAIN(BitratePolicyTest)
#include "tst_bitratepolicy.moc"
