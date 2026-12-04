#include <QtTest>
#include <vector>

#include "plankwatchdog.h"

using namespace PlankWatchdog;

class TestPlankWatchdog : public QObject
{
    Q_OBJECT

private slots:
    void quietLinkAnsweringProbeNeverTriggers();
    void deadLinkProbesTwiceThenTriggers();
    void firstFrameGetsLongerGrace();
    void stallGapResets();
    void flappingIsCapped();
};

void TestPlankWatchdog::quietLinkAnsweringProbeNeverTriggers()
{
    State s;
    s.reset(1000);
    QCOMPARE(s.update(2000, 900, 5, 10000), Action::None);
    QCOMPARE(s.update(4500, 900, 5, 10000), Action::Probe);
    QCOMPARE(s.update(5000, 4600, 9, 10000), Action::None);
    QCOMPARE(s.update(9000, 4600, 9, 10000), Action::None);
}

void TestPlankWatchdog::deadLinkProbesTwiceThenTriggers()
{
    State s;
    s.reset(1000);
    int probes = 0;
    quint64 triggerAt = 0;
    for (quint64 t = 2000; t < 30000 && triggerAt == 0; t += 1000) {
        const Action a = s.update(t, 1000, 7, 10000);
        if (a == Action::Probe) ++probes;
        if (a == Action::Trigger) triggerAt = t;
    }
    QCOMPARE(probes, MaxProbesPerEpisode);
    QCOMPARE(triggerAt, quint64(11000));
}

void TestPlankWatchdog::firstFrameGetsLongerGrace()
{
    State s;
    s.reset(1000);
    quint64 t = 2000;
    Action a = Action::None;
    for (; t < 60000 && a != Action::Trigger; t += 1000) {
        a = s.update(t, 0, 0, 10000);
    }
    QCOMPARE(t - 1000, quint64(31000));
}

void TestPlankWatchdog::stallGapResets()
{
    State s;
    s.reset(1000);
    QCOMPARE(s.update(100000, 1000, 1, 10000), Action::None);
    QCOMPARE(s.silentMs(100000), quint64(0));
}

void TestPlankWatchdog::flappingIsCapped()
{
    std::vector<quint64> times;
    QVERIFY(mayReconnect(times, 1000, true));
    times.push_back(1000);
    QVERIFY(!mayReconnect(times, 2000, false));   // no video since last
    QVERIFY(mayReconnect(times, 2000, true));
    times.push_back(2000);
    QVERIFY(mayReconnect(times, 3000, true));     // third is allowed
    times.push_back(3000);
    QVERIFY(!mayReconnect(times, 4000, true));    // fourth in the window is not
    QVERIFY(mayReconnect(times, 700000, true));   // window expired
}

QTEST_APPLESS_MAIN(TestPlankWatchdog)

#include "test_plankwatchdog.moc"
