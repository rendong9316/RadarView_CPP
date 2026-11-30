#include "selftest.h"

#include "appshellwidgets.h"
#include "globewidget.h"
#include "mainwindow.h"
#include "point3dadvancedpanel.h"
#include "point3dwindow.h"
#include "radarsite.h"
#include "replaycontroller.h"
#include "track.h"
#include "trackanalysiswindow.h"
#include "tracklayer.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QListWidget>
#include <QPointer>
#include <QTextStream>
#include <QTimer>
#include <functional>
#include <memory>
#include <stdexcept>

// 交互性能基线：RadarView.exe --perftest <track.mat> <detPointDir> [adsb.csv]
//
// 用真实数据把排查出的「点一下卡很久」的操作逐个执行一遍，每项记录：
//   sync  = 调用本身在 UI 线程上的同步耗时（界面无响应的时长）
//   total = sync + 之后渲染 2 帧（含 GL 缓冲重建）的耗时
// 结果写 perftest.log；每行 `PERF <名称> sync=<ms> total=<ms>` 便于脚本对比。
// 基线只记录耗时；输入、动作或渲染失败时返回非零。

namespace selftest {

namespace {

using Done = std::function<void()>;
using Step = std::function<void(Done)>;

struct PerfState {
    QFile log;
    QTextStream out;
    int failures = 0;
    QElapsedTimer clock;
    QVector<Step> steps;
    int next = 0;
    QPointer<Point3dWindow> pointWindow;
};

void runNext(const std::shared_ptr<PerfState> &st)
{
    const Step step = st->steps.at(st->next++);
    QTimer::singleShot(0, [st, step]() { step([st]() { runNext(st); }); });
}

} // namespace

void runPerfTest(MainWindow *w, const QString &mat, const QString &detDir, const QString &adsbCsv)
{
    auto st = std::make_shared<PerfState>();
    st->log.setFileName(QCoreApplication::applicationDirPath() + QStringLiteral("/perftest.log"));
    if (!st->log.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        qWarning("perftest.log: %s", qPrintable(st->log.errorString()));
        QTimer::singleShot(0, []() { QCoreApplication::exit(1); });
        return;
    }
    st->out.setDevice(&st->log);
    st->out.setCodec("UTF-8");
    st->clock.start();
    w->setProperty("noDialogs", true);

    GlobeWidget *g = w->globe();
    TrackStore *store = w->trackStore();
    ReplayController *rp = w->replay();

    auto say = [st](const QString &s) {
        st->out << s << "\n";
        st->out.flush();
    };
    auto fail = [st, say](const QString &s) {
        say(QStringLiteral("FAIL ") + s);
        ++st->failures;
    };
    // 只在动作返回后统计新画的帧；其他窗口的重绘也可能触发合成。
    auto afterFrames = [g](int n, Done next) {
        const quint64 target = g->frameCount() + quint64(n);
        auto conn = std::make_shared<QMetaObject::Connection>();
        *conn = QObject::connect(g, &QOpenGLWidget::frameSwapped, g, [=]() {
            if (g->frameCount() >= target) {
                QObject::disconnect(*conn);
                next();
            } else {
                g->update();
            }
        });
        g->update();
    };
    // 计时一个场景：action 同步执行，随后等 2 帧
    auto measure = [say, fail, afterFrames, g](const QString &name, Done action) -> Step {
        return [=](Done done) {
            if (!g->isValid() || !g->isVisible()) {
                fail(name + QStringLiteral(" 地图无法渲染"));
                done();
                return;
            }
            QElapsedTimer t;
            t.start();
            try {
                action();
            } catch (const std::exception &e) {
                fail(name + QLatin1Char(' ') + QString::fromUtf8(e.what()));
                done();
                return;
            } catch (...) {
                fail(name + QStringLiteral(" 未知异常"));
                done();
                return;
            }
            const qint64 syncMs = t.elapsed();
            afterFrames(2, [=]() {
                const qint64 totalMs = t.elapsed();
                say(QStringLiteral("PERF %1 sync=%2 total=%3").arg(name).arg(syncMs).arg(totalMs));
                done();
            });
        };
    };
    auto waitUntil = [w](std::function<bool()> cond, Done done) {
        auto timer = new QTimer(w);
        QObject::connect(timer, &QTimer::timeout, w, [=]() {
            if (cond()) {
                timer->stop();
                timer->deleteLater();
                done();
            }
        });
        timer->start(20);
    };
    auto importAndWait = [w, say, fail, waitUntil](TrackSource kind, const QString &path) -> Step {
        return [=](Done done) {
            if (!QFileInfo(path).isFile()) {
                fail(QStringLiteral("导入文件不存在：%1").arg(path));
                done();
                return;
            }
            QElapsedTimer t;
            t.start();
            auto conn = std::make_shared<QMetaObject::Connection>();
            *conn = QObject::connect(w, &MainWindow::importFinished, w, [=](bool ok, const QString &msg) {
                QObject::disconnect(*conn);
                if (!ok)
                    fail(QStringLiteral("导入 %1：%2").arg(path, msg));
                waitUntil([w]() { return !w->isPersisting(); }, [=]() {
                    say(QStringLiteral("IMPORT %1 %2 ms（含入库）").arg(QFileInfo(path).fileName()).arg(t.elapsed()));
                    done();
                });
            });
            w->importFile(kind, path, kind == TrackSource::Radar ? QStringLiteral("Radar") : QString());
        };
    };

    // ---- 准备数据 ----
    st->steps << importAndWait(TrackSource::Radar, mat);
    if (!adsbCsv.isEmpty())
        st->steps << importAndWait(TrackSource::Adsb, adsbCsv);
    QObject::connect(w, &MainWindow::persistFinished, w, [fail](bool ok, const QString &msg) {
        if (!ok)
            fail(msg);
    });
    st->steps << [=](Done done) {
        say(QStringLiteral("DATA 航迹 %1 条").arg(store->size()));
        if (store->size() < 2 || st->failures) {
            if (store->size() < 2)
                fail(QStringLiteral("航迹不足 2 条，无法测量"));
            st->next = st->steps.size() - 1;   // 直接跳到收尾
        }
        done();
    };
    st->steps << [=](Done done) {
        QDir dir(detDir);
        QStringList files = dir.entryList(QStringList() << QStringLiteral("detPoint_*.mat"), QDir::Files, QDir::Name);
        for (QString &f : files)
            f = dir.filePath(f);
        if (files.isEmpty()) {
            fail(QStringLiteral("%1 下无 detPoint_*.mat").arg(detDir));
            done();
            return;
        }
        w->showPoint3dWindow();
        st->pointWindow = w->point3dWindows().value(w->point3dWindows().size() - 1);
        if (!st->pointWindow) {
            fail(QStringLiteral("未能打开点迹三维窗口"));
            done();
            return;
        }
        QElapsedTimer t;
        t.start();
        st->pointWindow->loadDetectionFiles(files);
        QPointer<Point3dWindow> pw = st->pointWindow;
        waitUntil([pw]() { return !pw || !pw->isLoading(); }, [=]() {
            if (!pw || pw->frameCount() == 0) {
                fail(QStringLiteral("点迹窗口未加载检测帧"));
                done();
                return;
            }
            int pts = 0;
            for (const DetPointFrame &f : pw->dataset()->frames)
                pts += f.points.size();
            say(QStringLiteral("DATA 点迹 %1 帧 / %2 点，加载 %3 ms")
                    .arg(pw->frameCount()).arg(pts).arg(t.elapsed()));
            done();
        });
    };

    // ---- P0 场景 ----
    st->steps << measure(QStringLiteral("diag.open_panel"), [w]() { w->activatePanel(PanelId::Diagnostics); });
    st->steps << measure(QStringLiteral("diag.close_panel"), [w]() { w->closeSidebar(); });
    st->steps << measure(QStringLiteral("ppi.toggle_off"), [w]() {
        w->radarSites()->setPpiVisible(false);
    });
    st->steps << measure(QStringLiteral("ppi.toggle_on"), [w]() {
        w->radarSites()->setPpiVisible(true);
    });
    st->steps << measure(QStringLiteral("point3d.track_check_toggle"), [st]() {
        QListWidget *list = st->pointWindow
            ? st->pointWindow->findChild<QListWidget *>(QStringLiteral("point3dTrackList")) : nullptr;
        if (!list || list->count() == 0)
            throw std::runtime_error("no overlay track to toggle");
        QListWidgetItem *item = list->item(0);
        item->setCheckState(item->checkState() == Qt::Checked ? Qt::Unchecked : Qt::Checked);
    });
    st->steps << measure(QStringLiteral("point3d.continuity_recompute"), [st]() {
        Point3dAdvancedPanel *panel = st->pointWindow
            ? st->pointWindow->findChild<Point3dAdvancedPanel *>() : nullptr;
        if (!panel || !st->pointWindow->frameCount())
            throw std::runtime_error("no detection frames to recompute");
        // 从 400ms 防抖结束时的信号进入窗口的实际重算与刷新路径。
        emit panel->continuityConfigChanged(panel->continuityConfig());
    });
    st->steps << measure(QStringLiteral("analysis.first_open"), [w]() { w->showTrackAnalysis(0, 0); });
    st->steps << measure(QStringLiteral("analysis.reopen"), [w]() { w->showTrackAnalysis(1, 0); });
    st->steps << [w](Done done) {
        if (w->analysisWindow())
            w->analysisWindow()->close();
        done();
    };
    st->steps << measure(QStringLiteral("filters.reset_all"), [w]() { w->resetAllFilters(); });
    st->steps << measure(QStringLiteral("color.apply_track_color"), [w]() { w->applyTrackColor(0, QColor(0x33, 0x99, 0xff)); });
    st->steps << measure(QStringLiteral("radar_mode.associated"), [w]() { w->setRadarPointMode(RadarPointMode::Associated); });
    st->steps << measure(QStringLiteral("radar_mode.smooth"), [w]() { w->setRadarPointMode(RadarPointMode::Smooth); });

    // ---- P1 场景 ----
    st->steps << measure(QStringLiteral("color_mode.by_track"), [w]() { w->setTrackColorMode(TrackLayer::TrackColorMode::ByTrack); });
    st->steps << measure(QStringLiteral("color_mode.by_file"), [w]() { w->setTrackColorMode(TrackLayer::TrackColorMode::ByFile); });
    st->steps << measure(QStringLiteral("isolate.one"), [w]() { w->isolateTrack(0); });
    st->steps << measure(QStringLiteral("isolate.back_all"), [w]() { w->isolateTrack(-1); });
    st->steps << [rp](Done done) {
        rp->stop();
        rp->seekTime(rp->start());
        done();
    };
    st->steps << measure(QStringLiteral("replay.step_x10"), [w]() {
        for (int i = 0; i < 10; ++i)
            w->stepReplay(+1);
    });
    st->steps << [st](Done done) {
        if (st->pointWindow)
            st->pointWindow->setSyncMasterClock(true);
        done();
    };
    st->steps << measure(QStringLiteral("replay.seek_synced_point3d_x10"), [rp, st]() {
        if (!st->pointWindow || st->pointWindow->frameCount() < 2)
            throw std::runtime_error("no detection frame range to seek");
        const qint64 start = qMax(rp->start(), st->pointWindow->minTime());
        const qint64 span = qMin(rp->end(), st->pointWindow->maxTime()) - start;
        if (span <= 0)
            throw std::runtime_error("no overlap with the replay range");
        for (int i = 1; i <= 10; ++i)
            rp->seekTime(start + span * i / 11);
    });

    // ---- 收尾 ----
    st->steps << [st, say, g, fail](Done) {
        if (st->pointWindow)
            st->pointWindow->close();
        say(g->debugInfo());
        if (g->glErrorCount())
            fail(QStringLiteral("OpenGL 错误 %1").arg(g->glErrorCount()));
        say(QStringLiteral("%1 (%2 failures, %3 ms)")
                .arg(st->failures == 0 ? QStringLiteral("RESULT OK") : QStringLiteral("RESULT FAILED"))
                .arg(st->failures).arg(st->clock.elapsed()));
        st->log.close();
        st->steps.clear();
        QCoreApplication::exit(st->failures == 0 ? 0 : 1);
    };

    QTimer::singleShot(500, w, [st]() { runNext(st); });
}

} // namespace selftest
