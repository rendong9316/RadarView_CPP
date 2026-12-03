#include "selftest_common.h"
#include "selftest.h"

#include "mainwindow.h"
#include "globewidget.h"
#include "track.h"
#include "trackparsers.h"
#include "tracklayer.h"
#include "replaycontroller.h"
#include "trackpointdialog.h"
#include "appstatusbar.h"
#include "apppaths.h"
#include "drawingmanager.h"
#include "uiwidgets.h"
#include "geocalc.h"
#include "geo.h"
#include "managepanel.h"
#include "maptools.h"
#include "sidepanels.h"
#include "spatiallasso.h"
#include "trackdb.h"
#include "theme.h"
#include "settingspanel.h"
#include "trackimporter.h"
#include "point3dparsers.h"
#include "point3dcanvas.h"
#include "point3dwindow.h"

#include <QAction>
#include <QApplication>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QGroupBox>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QMenuBar>
#include <QMouseEvent>
#include <QScrollArea>
#include <QSettings>
#include <QSpinBox>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QStackedWidget>
#include <QTemporaryFile>
#include <QTextStream>
#include <QTimer>
#include <QToolBar>
#include <QToolTip>
#include <QUndoStack>
#include <QVector3D>
#include <QWindow>
#include <QtEndian>
#include <QtMath>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>

namespace selftest {

// 航迹自检：HelloVscode.exe --tracktest <adsb.csv> <radar.mat>
// 走真实的菜单导入流程（后台线程），检查航迹数、上传线段数、可见端点数、图层开关和 GL 错误
void runTrackTest(MainWindow *w, const QString &csv, const QString &mat)
{
    struct SampleProfile {
        QString csvName, matName;
        int tracks[3], points[3];   // ADS-B、雷达平滑、雷达原始量测
        int totalTracks() const { return tracks[0] + tracks[1] + tracks[2]; }
    };
    static const SampleProfile profiles[] = {
        { QStringLiteral("2026-04-27 09-30-00.csv"), QStringLiteral("track_20251210175946.mat"),
          { 2900, 311, 311 }, { 274081, 6098, 3776 } },
        { QStringLiteral("fr24_adsb_20261021.csv"), QStringLiteral("track_20251210175946.mat"),
          { 2070, 84, 84 }, { 253468, 1286, 513 } }
    };
    const SampleProfile *profile = nullptr;
    for (const SampleProfile &candidate : profiles)
        if (QFileInfo(csv).fileName() == candidate.csvName && QFileInfo(mat).fileName() == candidate.matName)
            profile = &candidate;

    struct State {
        QFile log;
        QTextStream out;
        int failures = 0;
        qint64 adsbMidTime = 0;
        int tracks[3] = {};
        QString testTrackKey;
        QElapsedTimer clock;
    };
    auto st = std::make_shared<State>();
    st->log.setFileName(QCoreApplication::applicationDirPath() + QStringLiteral("/tracktest.log"));
    st->log.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text);
    st->out.setDevice(&st->log);
    st->out.setCodec("UTF-8");
    st->clock.start();
    w->setProperty("noDialogs", true);

    GlobeWidget *g = w->globe();
    TrackStore *store = w->trackStore();
    auto check = [st](bool ok, const QString &what) {
        st->out << (ok ? "PASS " : "FAIL ") << what << "\n";
        st->out.flush();
        if (!ok)
            ++st->failures;
    };
    // 等到至少再画 3 帧，保证图层状态已刷新
    auto afterFrames = [g, st](std::function<void()> next) {
        const quint64 target = g->frameCount() + 3;
        auto poll = std::make_shared<std::function<void()>>();
        QElapsedTimer t;
        t.start();
        *poll = [g, st, target, next, poll, t]() {
            if (g->frameCount() >= target || t.elapsed() > 10000) {
                if (g->frameCount() < target) {
                    QWindow *win = g->window()->windowHandle();
                    st->out << "WAIT timeout: frames " << g->frameCount() << " < " << target
                            << " at " << st->clock.elapsed() << " ms; exposed=" << (win ? win->isExposed() : false)
                            << " visible=" << g->isVisible() << " minimized=" << g->window()->isMinimized()
                            << " active=" << g->window()->isActiveWindow() << "\n";
                }
                next();
                return;
            }
            g->update();
            QTimer::singleShot(30, *poll);
        };
        QTimer::singleShot(30, *poll);
    };
    auto skip = [st](const QString &reason) { st->out << "SKIP " << reason << "\n"; };
    auto checkFixture = [=](bool ok, const QString &what) {
        if (ok || profile)
            check(ok, what);
        else
            skip(what);
    };
    auto finish = [st, profile]() {
        const int exitCode = st->failures ? 1 : (profile ? 0 : 2);
        if (exitCode == 2)
            st->out << QStringLiteral("样本未匹配，只完成通用回归\n");
        st->out << (exitCode == 1 ? "RESULT FAILED" : exitCode == 2 ? "RESULT SKIP" : "RESULT OK")
                << " (" << st->failures << " failures, " << st->clock.elapsed() << " ms)\n";
        st->out.flush();
        st->log.close();
        QCoreApplication::exit(exitCode);
    };

    // 状态栏与回放时钟一致：进度条、时间文字都必须等于 ReplayController 当前值；回放控件任何时候都显示
    AppStatusBar *sb = w->appStatusBar();
    auto statusConsistent = [=](const QString &when) {
        ReplayController *rp = w->replay();
        const bool hasData = rp->end() > rp->start();
        const QString expectTime = hasData ? formatReplayRange(rp->current(), rp->end())
                                           : QString();
        const double expectProg = hasData ? rp->progress() : 0.0;
        QString layout;
        const bool layoutOk = sb->checkLayout(&layout);
        const bool ok = sb->areReplayControlsShown() && sb->isTimeShown() == hasData && sb->timeText() == expectTime
                        && std::fabs(sb->seekProgress() - expectProg) < 1e-9 && layoutOk;
        check(ok, QStringLiteral("状态栏一致（%1）：控件=%2 时间=[%3] 期望=[%4] 进度=%5/%6 布局=%7")
                      .arg(when).arg(sb->areReplayControlsShown()).arg(sb->timeText(), expectTime)
                      .arg(sb->seekProgress(), 0, 'f', 6).arg(expectProg, 0, 'f', 6).arg(layoutOk ? QStringLiteral("OK") : layout));
    };
    statusConsistent(QStringLiteral("无数据"));
    check(sb->trackCountText() == QStringLiteral("航迹: 0") && sb->sourceTexts() == QStringList(QStringLiteral("ADS-B:0")),
          QStringLiteral("无数据时：%1 | %2").arg(sb->trackCountText(), sb->sourceTexts().join(QLatin1Char(' '))));
    check(sb->heightText().startsWith(QStringLiteral("高 ")) && sb->heightText().endsWith(QStringLiteral(" km"))
              && sb->lonLatText().startsWith(QStringLiteral("经纬 ")) && sb->fpsText().startsWith(QStringLiteral("FPS ")),
          QStringLiteral("视图项：%1 | %2 | %3").arg(sb->heightText(), sb->lonLatText(), sb->fpsText()));

    // 依次导入 ADS-B、雷达、雷达原始量测
    struct Job { TrackSource kind; QString path; };
    auto jobs = std::make_shared<QVector<Job>>(QVector<Job>{
        { TrackSource::Adsb, csv },
        { TrackSource::Radar, mat },
        { TrackSource::RadarRaw, mat } });
    auto step = std::make_shared<int>(0);
    auto conn = std::make_shared<QMetaObject::Connection>();
    auto runNext = std::make_shared<std::function<void()>>();
    auto testFeatures = std::make_shared<std::function<void()>>();   // 管理面板 / 入库 / 标签 / 点迹 / 筛选 / 旗标 / 标尺

    // 回放：跳到中间时刻，可见端点应等于「已开始」的航迹数；推进到结尾应自动退出回放
    auto testReplay = [=]() {
        ReplayController *rp = w->replay();
        TrackLayer *layer = g->trackLayer();
        check(rp->start() == store->minTime() && rp->end() == store->maxTime(),
              QStringLiteral("回放范围 %1 ~ %2").arg(formatBeijingTime(rp->start()), formatBeijingTime(rp->end())));
        // 所有实测点恰好同一时刻时，先验证真实范围的播放行为，再给时钟一个可推进的范围来测控件。
        if (!profile && store->minTime() == store->maxTime()) {
            rp->play();
            check(!rp->isActive() && !rp->isPlaying(), QStringLiteral("单一时刻的真实数据不能开始播放"));
            skip(QStringLiteral("真实数据内的中间时刻跳转需要正时长，实测 0 ms（%1）").arg(formatBeijingTime(rp->start())));
            rp->setRange(store->minTime(), store->minTime() + 650000);
        }
        // ADS-B 数据时段的中点；各源的已开始数从实际时间推导。
        const qint64 mid = st->adsbMidTime;
        int expectStarted = 0;
        for (const Track &t : store->tracks())
            if (t.minTime() <= mid)
                ++expectStarted;
        rp->seekTime(mid);
        statusConsistent(QStringLiteral("跳转后"));
        afterFrames([=]() {
            check(rp->isActive() && !rp->isPlaying(), QStringLiteral("跳转后处于回放暂停状态"));
            check(layer->visibleTrackCount() == expectStarted,
                  QStringLiteral("t=%1 可见端点 %2（期望 %3）").arg(formatBeijingTime(mid))
                      .arg(layer->visibleTrackCount()).arg(expectStarted));
            // 播放 1 秒真实时间（500x）应前进约 500 秒
            rp->setSpeed(500);
            check(sb->speedText() == QStringLiteral("500x") && !sb->isCustomSpeedShown(),
                  QStringLiteral("倍速显示 %1").arg(sb->speedText()));
            if (rp->end() - rp->current() < 650000)
                rp->seekTime(rp->start());
            const qint64 before = rp->current();
            rp->play();
            // 播放中每 100 ms 采样一次：状态栏必须与回放时钟同步
            auto samples = std::make_shared<int>(0);
            auto sampleFails = std::make_shared<int>(0);
            QTimer *sampler = new QTimer(w);
            QObject::connect(sampler, &QTimer::timeout, w, [=]() {
                ++*samples;
                const QString expect = formatReplayRange(rp->current(), rp->end());
                if (!sb->areReplayControlsShown() || sb->timeText() != expect
                        || std::fabs(sb->seekProgress() - rp->progress()) > 1e-9)
                    ++*sampleFails;
            });
            sampler->start(100);
            QTimer::singleShot(1000, w, [=]() {
                sampler->stop();
                sampler->deleteLater();
                check(*samples >= 5 && *sampleFails == 0,
                      QStringLiteral("播放中状态栏与时钟同步：采样 %1 次，不一致 %2 次").arg(*samples).arg(*sampleFails));
                rp->pause();
                statusConsistent(QStringLiteral("暂停后"));
                rp->setSpeed(123);
                check(sb->isCustomSpeedShown() && sb->speedText() == QStringLiteral("自定义... 123"),
                      QStringLiteral("非预设倍速显示自定义输入 %1").arg(sb->speedText()));
                rp->setSpeed(500);
                check(!sb->isCustomSpeedShown(), QStringLiteral("回到预设倍速后收起输入框"));
                // 在预设倍速下点「自定义...」必须出现输入框，键入后倍速生效
                sb->chooseCustomSpeed();
                check(sb->isCustomSpeedShown(), QStringLiteral("点「自定义...」后显示输入框：%1").arg(sb->speedText()));
                sb->typeCustomSpeed(QStringLiteral("37.5"));
                check(rp->speed() == 37.5 && sb->isCustomSpeedShown(),
                      QStringLiteral("自定义倍速 37.5 生效：speed=%1 显示 %2").arg(rp->speed()).arg(sb->speedText()));
                sb->chooseCustomSpeed();
                sb->typeCustomSpeed(QStringLiteral("50"));
                check(rp->speed() == 50 && !sb->isCustomSpeedShown() && sb->speedText() == QStringLiteral("50x"),
                      QStringLiteral("自定义输入预设值 50 收回下拉：%1").arg(sb->speedText()));
                rp->setSpeed(500);
                const double gained = (rp->current() - before) / 1000.0;
                if (rp->end() - before >= 650000 || profile)
                    check(gained > 350 && gained < 650, QStringLiteral("播放 1 s 前进 %1 s（期望约 500）").arg(gained, 0, 'f', 1));
                else
                    skip(QStringLiteral("500x 倍速计时需要至少 650 s，剩余 %1 s").arg((rp->end() - before) / 1000.0));
                // 一次推进到结尾
                rp->play();
                rp->advance(rp->end() - rp->start());
                afterFrames([=]() {
                    check(!rp->isActive() && !rp->isPlaying() && rp->current() == rp->end(),
                          QStringLiteral("到达结尾自动退出回放"));
                    statusConsistent(QStringLiteral("播放到结尾"));
                    check(layer->visibleTrackCount() == store->size(),
                          QStringLiteral("退出回放后恢复全部端点 %1").arg(layer->visibleTrackCount()));
                    // 再次播放应从头开始
                    rp->play();
                    check(rp->current() == rp->start() && rp->isPlaying(), QStringLiteral("结尾处再播放从头开始"));
                    rp->stop();
                    statusConsistent(QStringLiteral("停止后"));
                    // 窗口很窄时状态栏不能把主窗口撑大，回放控件仍要显示
                    const QSize oldSize = w->size();
                    w->resize(700, oldSize.height());
                    afterFrames([=]() {
                        statusConsistent(QStringLiteral("窗口宽 %1").arg(w->width()));
                        check(sb->width() <= w->width(), QStringLiteral("状态栏宽 %1 不超过窗口宽 %2").arg(sb->width()).arg(w->width()));
                        w->resize(oldSize);
                        afterFrames([=]() {
                            check(g->glErrorCount() == 0, QStringLiteral("回放后 OpenGL 错误数 %1").arg(g->glErrorCount()));
                            (*testFeatures)();
                        });
                    });
                });
            });
        });
    };

    // 地图交互：拾取、悬停高亮、单击单独显示 / 单击空白返回、点迹表与导出。
    // 自检期间屏蔽真实鼠标（spontaneous 事件），否则桌面上鼠标的实际位置会触发 Leave/Move 干扰结果
    RealMouseBlocker *blocker = new RealMouseBlocker(g);
    g->installEventFilter(blocker);
    auto sendMouse = [g](QEvent::Type type, const QPointF &pos, Qt::MouseButton button) {
        const Qt::MouseButtons buttons = type == QEvent::MouseButtonPress ? Qt::MouseButtons(button) : Qt::NoButton;
        QMouseEvent ev(type, pos, g->mapToGlobal(pos.toPoint()), button, buttons, Qt::NoModifier);
        QCoreApplication::sendEvent(g, &ev);
    };
    auto testInteraction = [=]() {
        TrackLayer *layer = g->trackLayer();
        const int ti = store->indexOf(st->testTrackKey);
        check(ti >= 0, QStringLiteral("找到测试航迹 %1").arg(ti));
        if (ti < 0) {
            testReplay();
            return;
        }
        const Track &t = store->tracks()[ti];
        const TrackPoint mid = t.points[t.points.size() / 2];
        g->lookAt(mid.lon, mid.lat, 300.0);
        afterFrames([=]() {
            QPointF sp;
            const bool onScreen = g->screenPos(mid.lon, mid.lat, TrackLayer::kAltitudeM, &sp);
            const QPointF center(g->width() / 2.0, g->height() / 2.0);
            check(onScreen && (sp - center).manhattanLength() < 4.0,
                  QStringLiteral("航迹点投影到屏幕中心 (%1, %2)").arg(sp.x(), 0, 'f', 1).arg(sp.y(), 0, 'f', 1));
            const int hit = g->trackAt(sp.toPoint()); // 鼠标事件使用整数像素，与实际点击位置一致
            check(hit >= 0, QStringLiteral("中心点拾取到航迹 %1").arg(hit));

            // 悬停：移动鼠标到航迹上，下一帧应画出高亮
            sendMouse(QEvent::MouseMove, sp, Qt::NoButton);
            afterFrames([=]() {
                check(layer->hoveredTrack() == hit && layer->hoverDrawn(),
                      QStringLiteral("悬停高亮 hovered=%1 drawn=%2").arg(layer->hoveredTrack()).arg(layer->hoverDrawn()));
                check(QToolTip::text().contains(QStringLiteral("font-size:14px")),
                      QStringLiteral("航迹悬停信息使用独立的 14px 字号"));
                if (qEnvironmentVariableIsSet("RV_SHOT"))
                    for (QWidget *tip : QApplication::topLevelWidgets())
                        if (tip->inherits("QTipLabel") && tip->isVisible())
                            tip->grab().save(QCoreApplication::applicationDirPath() + QStringLiteral("/hover-preview.png"));
                // 单击：单独显示
                sendMouse(QEvent::MouseButtonPress, sp, Qt::LeftButton);
                sendMouse(QEvent::MouseButtonRelease, sp, Qt::LeftButton);
                afterFrames([=]() {
                    if (hit < 0) {               // 前面已记 FAIL；没有命中就不再往下测，避免越界
                        testReplay();
                        return;
                    }
                    const Track &ht = store->tracks()[hit];
                    check(w->isolatedTrack() == hit && layer->visibleTrackCount() == 1,
                          QStringLiteral("单击后单独显示 %1，可见端点 %2").arg(w->isolatedTrack()).arg(layer->visibleTrackCount()));
                    check(w->replay()->start() == ht.minTime() && w->replay()->end() == ht.maxTime(),
                          QStringLiteral("单独显示时回放范围为该航迹 %1 ~ %2")
                              .arg(formatBeijingTime(w->replay()->start()), formatBeijingTime(w->replay()->end())));
                    check(g->trackAt(sp) == hit, QStringLiteral("单独显示时只能拾取到该航迹"));
                    statusConsistent(QStringLiteral("单独显示"));

                    // 点迹表 + CSV 导出
                    QDialog *dlg = w->showTrackPoints(hit);
                    TrackPointDialog *pd = qobject_cast<TrackPointDialog *>(dlg);
                    check(pd && pd->rowCount() == ht.points.size(),
                          QStringLiteral("点迹表行数 %1（期望 %2）").arg(pd ? pd->rowCount() : -1).arg(ht.points.size()));
                    const QString csvOut = QCoreApplication::applicationDirPath() + QStringLiteral("/points_export_test.csv");
                    QString err;
                    const bool exported = pd && pd->exportCsv(csvOut, &err);
                    QFile f(csvOut);
                    int lines = 0;
                    bool bom = false;
                    if (exported && f.open(QIODevice::ReadOnly)) {
                        const QByteArray all = f.readAll();
                        bom = all.startsWith("\xEF\xBB\xBF");
                        lines = all.count('\n');
                        f.close();
                    }
                    QFile::remove(csvOut);
                    check(exported && bom && lines == ht.points.size() + 1,
                          QStringLiteral("导出 CSV：%1 行（期望 %2），BOM=%3 %4")
                              .arg(lines).arg(ht.points.size() + 1).arg(bom).arg(err));
                    if (dlg)
                        dlg->close();

                    // 单击空白处（屏幕外缘远离该航迹的位置）返回全部
                    QPointF empty(4, 4);
                    for (const QPointF &c : { QPointF(4, 4), QPointF(g->width() - 4.0, 4), QPointF(4, g->height() - 4.0) })
                        if (g->trackAt(c) < 0) {
                            empty = c;
                            break;
                        }
                    sendMouse(QEvent::MouseButtonPress, empty, Qt::LeftButton);
                    sendMouse(QEvent::MouseButtonRelease, empty, Qt::LeftButton);
                    // 鼠标离开地图：悬停应取消（返回全部后 empty 处可能正好压着别的航迹，所以用 Leave 测）
                    QEvent leave(QEvent::Leave);
                    blocker->allowed = &leave;
                    QCoreApplication::sendEvent(g, &leave);
                    blocker->allowed = nullptr;
                    afterFrames([=]() {
                        check(w->isolatedTrack() < 0 && layer->visibleTrackCount() == store->size(),
                              QStringLiteral("单击空白处返回全部，可见端点 %1").arg(layer->visibleTrackCount()));
                        check(layer->hoveredTrack() < 0, QStringLiteral("移开后取消悬停"));
                        // 拖动不应触发单击
                        sendMouse(QEvent::MouseButtonPress, sp, Qt::LeftButton);
                        sendMouse(QEvent::MouseMove, sp + QPointF(60, 0), Qt::NoButton);
                        sendMouse(QEvent::MouseButtonRelease, sp + QPointF(60, 0), Qt::LeftButton);
                        check(w->isolatedTrack() < 0, QStringLiteral("拖动不触发单独显示"));
                        check(g->glErrorCount() == 0, QStringLiteral("交互后 OpenGL 错误数 %1").arg(g->glErrorCount()));
                        testReplay();
                    });
                });
            });
        });
    };

    auto verify = [=]() {
        int *tracks = st->tracks;
        qint64 points[3] = {};
        QString preferredTrack;
        int longest = 0;
        qint64 adsbStart = std::numeric_limits<qint64>::max(), adsbEnd = 0;
        for (const Track &t : store->tracks()) {
            ++tracks[int(t.source)];
            points[int(t.source)] += t.points.size();
            if (t.source == TrackSource::Adsb) {
                adsbStart = qMin(adsbStart, t.minTime());
                adsbEnd = qMax(adsbEnd, t.maxTime());
                if (preferredTrack.isEmpty() && t.points.size() >= 100)
                    preferredTrack = t.key();
                if (t.points.size() > longest) {
                    longest = t.points.size();
                    st->testTrackKey = t.key();
                }
            }
        }
        st->out << (profile ? QStringLiteral("PROFILE ") : QStringLiteral("SKIP 未知样本 ")) << QFileInfo(csv).fileName() << " + "
                << QFileInfo(mat).fileName() << " ADS-B=" << tracks[0] << " Radar=" << tracks[1]
                << " RadarRaw=" << tracks[2] << "\n";
        for (TrackSource s : { TrackSource::Adsb, TrackSource::Radar, TrackSource::RadarRaw }) {
            const int i = int(s);
            const QString actual = QStringLiteral("%1 导入 %2 条 / %3 点").arg(trackSourceName(s)).arg(tracks[i]).arg(points[i]);
            if (profile)
                check(tracks[i] == profile->tracks[i] && points[i] == profile->points[i],
                      actual + QStringLiteral("（期望 %1 条 / %2 点）").arg(profile->tracks[i]).arg(profile->points[i]));
            else
                skip(actual + QStringLiteral("，无固定基数档案"));
        }
        if (!preferredTrack.isEmpty())
            st->testTrackKey = preferredTrack;
        else if (longest > 0) {
            const QString reason = QStringLiteral("无至少 100 点的 ADS-B 航迹，最长 %1 点，使用该航迹验证交互")
                                       .arg(longest);
            if (profile)
                check(false, reason);
            else
                skip(reason);
        }
        if (tracks[0] == 0 || tracks[1] == 0 || tracks[2] == 0) {
            check(false, QStringLiteral("三路导入后缺少测试航迹，实测 %1 / %2 / %3").arg(tracks[0]).arg(tracks[1]).arg(tracks[2]));
            finish();
            return;
        }
        st->adsbMidTime = adsbStart + (adsbEnd - adsbStart) / 2;
        TrackLayer *layer = g->trackLayer();
        st->out << "layer: segments=" << layer->segmentCount() << " visible=" << layer->visibleTrackCount()
                << " | " << g->debugInfo() << "\n";
        check(g->isGlReady(), QStringLiteral("GL 就绪（地球 + 航迹着色器）"));
        if (profile) {
            check(store->size() == profile->totalTracks(), QStringLiteral("总航迹数 %1（期望 %2）").arg(store->size()).arg(profile->totalTracks()));
            const int totalPoints = profile->points[0] + profile->points[1] + profile->points[2];
            check(store->pointCount() == totalPoints, QStringLiteral("总点数 %1（期望 %2）").arg(store->pointCount()).arg(totalPoints));
        } else {
            skip(QStringLiteral("无固定总量档案，实际 %1 条 / %2 点").arg(store->size()).arg(store->pointCount()));
        }
        // 相邻非重复点至少生成一段；长边按半度细分，经度按赤道尺度估算上界。
        int minSegs = 0;
        qint64 maxSegs = 0;
        for (const Track &t : store->tracks())
            for (int j = 1; j < t.points.size(); ++j) {
                const double lat = qAbs(t.points[j].lat - t.points[j - 1].lat);
                const double lon = qAbs(t.points[j].lon - t.points[j - 1].lon);
                if (lat == 0 && lon == 0)
                    continue;
                ++minSegs;
                maxSegs += qBound(1, qCeil(qMax(lat, qMin(lon, 360.0 - lon)) / 0.5), 256);
            }
        check(layer->segmentCount() >= minSegs && layer->segmentCount() <= maxSegs
                  && (!profile || layer->segmentCount() < 2LL * minSegs),
              QStringLiteral("已上传线段 %1（非重复线段 %2）").arg(layer->segmentCount()).arg(minSegs));
        check(layer->visibleTrackCount() == store->size(),
              QStringLiteral("可见端点 %1").arg(layer->visibleTrackCount()));
        // 拾取耗时（全部航迹都在视野内时最慢；每次鼠标移动都会做一次）
        {
            QElapsedTimer pt;
            pt.start();
            const int n = 20;
            for (int k = 0; k < n; ++k)
                g->trackAt(QPointF(g->width() * (k + 1) / (n + 1.0), g->height() / 2.0));
            const double perPick = pt.nsecsElapsed() / 1e6 / n;
            // 阈值 80 ms：同一份二进制在这台机器上实测 21–56 ms（CPU 降频/后台负载影响），
            // 30 ms 会误报；真正的回归（例如每个点都重建几何）会远高于此
            check(perPick < 80.0, QStringLiteral("全视野拾取平均 %1 ms（高度 %2 km，视口 %3×%4）")
                                      .arg(perPick, 0, 'f', 2).arg(g->altitudeKm(), 0, 'f', 1)
                                      .arg(g->width()).arg(g->height()));
        }

        // 状态栏数据源项：ADS-B 整体一项，雷达 / 原始量测按文件各一项（与 RadarView 一致）
        const QStringList expectSources = { QStringLiteral("ADS-B:%1").arg(tracks[0]),
                                            QStringLiteral("Radar:%1").arg(tracks[1]),
                                            QStringLiteral("RadarRaw:%1").arg(tracks[2]) };
        check(sb->sourceTexts() == expectSources && sb->trackCountText() == QStringLiteral("航迹: %1").arg(store->size()),
              QStringLiteral("状态栏数据源 %1 | %2").arg(sb->sourceTexts().join(QLatin1Char(' ')), sb->trackCountText()));
        check(sb->errorText().isEmpty(), QStringLiteral("没有错误提示"));

        // 点击状态栏 ADS-B 项隐藏，可见端点应只剩雷达两组；再点一次恢复
        sb->clickSource(0);
        afterFrames([=]() {
            const int radarTracks = tracks[1] + tracks[2];
            check(layer->visibleTrackCount() == radarTracks && sb->sourceTexts().value(0) == QStringLiteral("off ") + expectSources[0],
                  QStringLiteral("点击状态栏隐藏 ADS-B 后可见端点 %1（期望 %2），%3")
                      .arg(layer->visibleTrackCount()).arg(radarTracks).arg(sb->sourceTexts().value(0)));
            sb->clickSource(1);
            afterFrames([=]() {
                check(layer->visibleTrackCount() == tracks[2], QStringLiteral("再隐藏 Radar 后可见端点 %1（期望 %2）")
                          .arg(layer->visibleTrackCount()).arg(tracks[2]));
                sb->clickSource(0);
                sb->clickSource(1);
                afterFrames([=]() {
                    check(layer->visibleTrackCount() == store->size() && sb->sourceTexts() == expectSources,
                          QStringLiteral("恢复显示后可见端点 %1").arg(layer->visibleTrackCount()));
                    // 主题循环 dark -> light -> hc -> dark
                    const QString t0 = sb->theme().id;
                    sb->clickTheme();
                    const QString t1 = sb->theme().id;
                    sb->clickTheme();
                    const QString t2 = sb->theme().id;
                    sb->clickTheme();
                    const QStringList order = { QStringLiteral("dark"), QStringLiteral("light"), QStringLiteral("hc") };
                    const int i0 = order.indexOf(t0);
                    check(i0 >= 0 && t1 == order[(i0 + 1) % 3] && t2 == order[(i0 + 2) % 3] && sb->theme().id == t0,
                          QStringLiteral("主题切换 %1 -> %2 -> %3 -> %4").arg(t0, t1, t2, sb->theme().id));
                    testInteraction();
                });
            });
        });
    };

    // ---- 新功能：入库与启动加载、管理面板、标签、点迹、筛选、旗标、标尺 ----
    *testFeatures = [=]() {
        const int total = st->tracks[0] + st->tracks[1] + st->tracks[2];
        // 等后台入库结束（最多 60 秒）
        auto waitPersist = std::make_shared<std::function<void(std::function<void()>)>>();
        *waitPersist = [w](std::function<void()> next) {
            QElapsedTimer t;
            t.start();
            auto poll = std::make_shared<std::function<void()>>();
            *poll = [w, t, next, poll]() {
                if (!w->isPersisting() || t.elapsed() > 60000) {
                    next();
                    return;
                }
                QTimer::singleShot(50, *poll);
            };
            QTimer::singleShot(0, *poll);
        };
        (*waitPersist)([=]() {
            TrackLayer *layer = g->trackLayer();
            check(!w->isPersisting() && sb->loadingText().isEmpty(), QStringLiteral("后台入库完成，状态栏不再显示保存中"));
            const ManageStats ds = trackdb::stats();
            check(ds.totalTracks == total && ds.totalBatches == 3,
                  QStringLiteral("数据库：%1 条航迹，%2 个批次（期望 %3 / 3）").arg(ds.totalTracks).arg(ds.totalBatches).arg(total));
            // 启动加载：从数据库读回的内容与内存一致
            const QVector<Track> back = trackdb::loadAll();
            qint64 pts = 0;
            for (const Track &t : back)
                pts += t.points.size();
            check(back.size() == store->size() && pts == store->pointCount(),
                  QStringLiteral("数据库读回 %1 条 %2 点（内存 %3 条 %4 点）").arg(back.size()).arg(pts).arg(store->size()).arg(store->pointCount()));
            // 点迹表列：雷达/原始测量显示 prange/paz/pvr/snr，ADS-B 保持高度/航速
            {
                auto headersOf = [w](int idx) {
                    QStringList h;
                    QDialog *dlg = w->showTrackPoints(idx);
                    if (TrackPointDialog *pd = qobject_cast<TrackPointDialog *>(dlg))
                        for (int c = 0; c < pd->columnCount(); ++c)
                            h << pd->headerText(c);
                    if (dlg)
                        dlg->close();
                    return h;
                };
                int radar = -1, raw = -1, adsb = -1;
                for (int i = 0; i < store->size() && (radar < 0 || raw < 0 || adsb < 0); ++i) {
                    const TrackSource s = store->tracks()[i].source;
                    if (s == TrackSource::Radar && radar < 0)
                        radar = i;
                    if (s == TrackSource::RadarRaw && raw < 0)
                        raw = i;
                    if (s == TrackSource::Adsb && adsb < 0)
                        adsb = i;
                }
                const QStringList expectRadar = QStringList()
                        << QStringLiteral("序号") << QStringLiteral("时间戳")
                        << QStringLiteral("纬度") << QStringLiteral("经度")
                        << QStringLiteral("prange(m)") << QStringLiteral("paz(°)")
                        << QStringLiteral("pvr(m/s)") << QStringLiteral("snr(dB)");
                const QStringList radarHeads = radar >= 0 ? headersOf(radar) : QStringList();
                const QStringList rawHeads = raw >= 0 ? headersOf(raw) : QStringList();
                check(radarHeads == expectRadar && rawHeads == expectRadar,
                      QStringLiteral("雷达/原始量测点迹表列：%1 | %2")
                          .arg(radarHeads.join(QLatin1Char('|')), rawHeads.join(QLatin1Char('|'))));
                const QStringList expectAdsb = QStringList()
                        << QStringLiteral("序号") << QStringLiteral("时间戳")
                        << QStringLiteral("纬度") << QStringLiteral("经度")
                        << QStringLiteral("高度(ft)") << QStringLiteral("航向(°)")
                        << QStringLiteral("地速(kn)") << QStringLiteral("垂直率(ft/min)");
                check(adsb >= 0 && headersOf(adsb) == expectAdsb,
                      QStringLiteral("ADS-B 点迹表列不变"));
                bool snrRead = false;
                if (radar >= 0)
                    for (const TrackPoint &p : store->tracks()[radar].rawPoints)
                        if (std::isfinite(p.snr)) {
                            snrRead = true;
                            break;
                        }
                checkFixture(snrRead, QStringLiteral("雷达 MAT 首条航迹关联点列 SNR，%1 个点，存在有效值=%2")
                                      .arg(radar >= 0 ? store->tracks()[radar].rawPoints.size() : 0).arg(snrRead));
                bool rawSnr = false;
                if (raw >= 0)
                    for (const TrackPoint &p : store->tracks()[raw].points)
                        if (std::isfinite(p.snr)) {
                            rawSnr = true;
                            break;
                        }
                checkFixture(rawSnr, QStringLiteral("首条原始测量点迹（asscPointList）SNR，%1 个点，存在有效值=%2")
                                     .arg(raw >= 0 ? store->tracks()[raw].points.size() : 0).arg(rawSnr));
            }
            // 同一数据源的不同文件颜色互不相同：Radar 与 RadarRaw 来自同一个 .mat，再导入一个 Radar 文件
            const QColor c1 = store->fileColor(TrackSource::Radar, QStringLiteral("Radar"));
            bool customColorApplied = false;
            for (int i = 0; i < store->size(); ++i)
                if (store->tracks()[i].source == TrackSource::Radar) {
                    customColorApplied = store->tracks()[i].fileName == QStringLiteral("Radar")
                                         && layer->trackColor(i) == QColor("#0070C0");
                    break;
                }
            check(c1 == QColor("#0070C0") && customColorApplied, QStringLiteral("雷达自定义名称与蓝色已应用到真实导入航迹"));
            check(app::settings().value(QStringLiteral("display.custom_file_color")).toString().contains(QStringLiteral("#0070c0")),
                  QStringLiteral("雷达自定义颜色已持久保存"));
            TrackStore probe;
            probe.setFileColors(store->fileColors());
            QVector<Track> extra;
            Track et;
            et.id = QStringLiteral("X");
            et.source = TrackSource::Radar;
            et.fileName = QStringLiteral("Radar2");
            TrackPoint tp;
            tp.t = 1;
            et.points << tp;
            extra << et;
            et.fileName = QStringLiteral("Radar3");
            extra << et;
            probe.addTracks(extra);
            const QColor c2 = probe.fileColor(TrackSource::Radar, QStringLiteral("Radar2"));
            const QColor c3 = probe.fileColor(TrackSource::Radar, QStringLiteral("Radar3"));
            check(c1 != c2 && c2 != c3 && c1 != c3, QStringLiteral("同源文件轮换颜色 %1 / %2 / %3").arg(c1.name(), c2.name(), c3.name()));

            // 设置面板不再提供「线条颜色」：颜色按数据源文件独立，改在地图右键菜单里
            {
                bool hasColorGroup = false, hasLassoGroup = false;
                const QList<QLabel *> labels = w->settingsPanel()->findChildren<QLabel *>();
                for (QLabel *l : labels) {
                    if (l->text() == QStringLiteral("线条颜色"))
                        hasColorGroup = true;
                    else if (l->text() == QStringLiteral("套索顶点"))
                        hasLassoGroup = true;
                }
                check(!hasColorGroup, QStringLiteral("设置面板已取消「线条颜色」分组"));
                check(hasLassoGroup, QStringLiteral("设置面板有「套索顶点」圆球大小设置"));
            }
            // 右键「设置颜色」：改一条 → 该数据源（文件）全部航迹一起变色，并持久化
            {
                int ti = -1;
                for (int i = 0; i < store->size() && ti < 0; ++i)
                    if (store->tracks()[i].source == TrackSource::Radar)
                        ti = i;
                const Track t0 = store->tracks().at(qMax(0, ti));
                w->applyTrackColor(ti, QColor("#12AB34"));
                g->grabFramebuffer();               // 触发图层按新颜色重建
                int sameFile = 0, colored = 0, mixed = 0;
                for (int i = 0; i < store->size(); ++i) {
                    const Track &tt = store->tracks()[i];
                    const bool same = tt.source == t0.source && tt.fileName == t0.fileName;
                    if (!same)
                        continue;
                    ++sameFile;
                    if (layer->trackColor(i) == QColor("#12AB34"))
                        ++colored;
                    else
                        ++mixed;
                }
                checkFixture(sameFile > 1, QStringLiteral("验证跨航迹改色需要同一批次至少 2 条，实测 %1 条").arg(sameFile));
                check(ti >= 0 && sameFile >= 1 && colored == sameFile && mixed == 0
                          && store->fileColor(t0.source, t0.fileName) == QColor("#12AB34"),
                      QStringLiteral("右键改色：数据源 %1::%2 的 %3 条航迹一起变色")
                          .arg(trackSourceName(t0.source), t0.fileName).arg(sameFile));
                check(app::settings().value(QStringLiteral("display.file_line_color")).toString()
                          .contains(QStringLiteral("#12ab34")),
                      QStringLiteral("右键改色已持久化到 display.file_line_color"));
            }

            // 管理面板：统计、分页、搜索、排序
            w->activatePanel(PanelId::Manage);
            ManagePanel *mp = w->managePanel();
            ManageState *ms = w->manageState();
            const int firstPageSize = qMin(total, 100);
            check(w->activePanel() == int(PanelId::Manage) && mp->totalCount() == total && mp->rowCount() == firstPageSize,
                  QStringLiteral("管理面板 共 %1 条，本页 %2 行，%3").arg(mp->totalCount()).arg(mp->rowCount()).arg(mp->pageText()));
            check(mp->statsText().startsWith(QStringLiteral("总计 %1 条 | ADS-B %2 雷达 %3 原始 %4 | ")
                      .arg(total).arg(st->tracks[0]).arg(st->tracks[1]).arg(st->tracks[2])),
                  QStringLiteral("统计栏：%1").arg(mp->statsText()));
            const QString icao = mp->rows().value(0).icao;
            mp->setSearchText(icao.toLower());
            bool allMatch = mp->totalCount() >= 1;
            for (const ManageRow &r : mp->rows())
                allMatch = allMatch && (r.icao.contains(icao, Qt::CaseInsensitive) || r.flightNo.contains(icao, Qt::CaseInsensitive)
                                        || r.registration.contains(icao, Qt::CaseInsensitive));
            check(allMatch, QStringLiteral("搜索 %1：匹配 %2 条").arg(icao).arg(mp->totalCount()));
            // 与 ManageDataTable.vue 相同：匹配总数为 0 时显示「暂无航迹数据」，有匹配但本页为空才是「未找到匹配」
            mp->setSearchText(QStringLiteral("没有这条航迹zz"));
            check(mp->totalCount() == 0 && mp->emptyText() == QStringLiteral("暂无航迹数据，请先导入文件"),
                  QStringLiteral("无匹配提示：%1").arg(mp->emptyText()));
            mp->clickResetFilters();
            mp->clickSort(ManageModel::Pts);
            bool asc = mp->rowCount() == firstPageSize;
            for (int i = 1; i < mp->rows().size(); ++i)
                asc = asc && mp->rows()[i - 1].pointCount <= mp->rows()[i].pointCount;
            mp->clickSort(ManageModel::Pts);
            bool desc = mp->rows().size() > 1 && mp->rows()[0].pointCount >= mp->rows()[1].pointCount;
            check(asc && desc, QStringLiteral("点数列排序 升序=%1 降序=%2").arg(asc).arg(desc));

            // 勾选显示：地图只显示可见集合，回放范围跟随
            const ManageRow r0 = mp->rows().value(0);
            mp->clickEye(0);
            const int ti0 = store->indexOf(r0.trackKey());
            check(w->displayedTrackCount() == 1 && ti0 >= 0
                      && w->replay()->start() == store->tracks()[ti0].minTime() && w->replay()->end() == store->tracks()[ti0].maxTime(),
                  QStringLiteral("勾选 1 条后地图显示 %1 条，回放范围为该航迹").arg(w->displayedTrackCount()));
            check(mp->toolbarText() == QStringLiteral("匹配 %1 条 · 本页 %2 条 · 地图可见 1 条").arg(total).arg(firstPageSize), mp->toolbarText());
            mp->clickClearMap();
            check(w->displayedTrackCount() == store->size(), QStringLiteral("清空地图后显示 %1 条").arg(w->displayedTrackCount()));

            // 删除（软删除）与撤销
            const QString delKey = mp->rows().value(0).trackKey();
            mp->deleteRow(0);
            check(store->size() == total - 1 && store->indexOf(delKey) < 0 && mp->totalCount() == total - 1
                      && w->undoToast()->text().startsWith(QStringLiteral("已删除")),
                  QStringLiteral("删除后内存 %1 条，面板 %2 条，提示 [%3]").arg(store->size()).arg(mp->totalCount()).arg(w->undoToast()->text()));
            check(trackdb::loadAll().size() == total - 1, QStringLiteral("删除的航迹下次启动不加载"));
            ms->undoDelete();
            check(store->size() == total && store->indexOf(delKey) >= 0 && mp->totalCount() == total
                      && ms->isVisible(delKey) && w->undoToast()->text().isEmpty(),
                  QStringLiteral("撤销后恢复 %1 条，并加入地图可见集合").arg(store->size()));
            ms->clearVisible();
            mp->clickResetFilters();

            // 空间套索 → 航迹管理系统执行查询（是查询条件，不是切换地图可见性状态）
            {
                FilterPanel *fp0 = w->filterPanel();
                SpatialLasso *ls = w->spatialLasso();
                const int ti = store->indexOf(st->testTrackKey);
                if (ti < 0) {
                    check(false, QStringLiteral("撤销后找不到套索测试航迹 %1").arg(st->testTrackKey));
                    finish();
                    return;
                }
                const Track &tt = store->tracks()[ti];
                const TrackPoint mid = tt.points[tt.points.size() / 2];
                const double d = 0.05;      // 小方框：只圈住航迹中点附近，保证命中数远小于总数
                QVector<LassoVertex> poly;
                poly << LassoVertex(0, mid.lat - d, mid.lon - d) << LassoVertex(1, mid.lat - d, mid.lon + d)
                     << LassoVertex(2, mid.lat + d, mid.lon + d) << LassoVertex(3, mid.lat + d, mid.lon - d);
                int expect = 0;
                for (const Track &tr : store->tracks())
                    if (lassogeo::trackIntersectsPolygon(tr, poly))
                        ++expect;
                ls->activate();
                for (const LassoVertex &v : poly)
                    ls->addVertex(v.lat, v.lon);
                ls->closePolygon();        // closed() → 写筛选状态 → applyDisplay → 管理系统查询
                checkFixture(expect < store->size(), QStringLiteral("小套索外至少有 1 条航迹，实测 %1 条").arg(store->size() - expect));
                check(expect >= 1,
                      QStringLiteral("套索区域命中 %1 条（库内共 %2 条）").arg(expect).arg(store->size()));
                check(mp->totalCount() == expect,
                      QStringLiteral("管理系统空间查询 共 %1 条（期望 %2）").arg(mp->totalCount()).arg(expect));
                bool allIn = mp->rowCount() > 0;
                for (const ManageRow &r : mp->rows()) {
                    const int idx = store->indexOf(r.trackKey());
                    allIn = allIn && idx >= 0 && lassogeo::trackIntersectsPolygon(store->tracks()[idx], poly);
                }
                check(allIn, QStringLiteral("管理系统本页 %1 行全部落在套索区域内").arg(mp->rowCount()));
                check(ms->visibleKeys().isEmpty() && mp->spatialChipVisible()
                          && mp->spatialChipText().contains(QString::number(expect)),
                      QStringLiteral("查询状态而非可见性：可见集合 %1 条，标签 [%2]")
                          .arg(ms->visibleKeys().size()).arg(mp->spatialChipText()));
                // 搜索叠加在空间查询之上，两者是 AND 关系
                mp->setSearchText(QStringLiteral("zzzz没有这条"));
                check(mp->totalCount() == 0 && mp->emptyText().contains(QStringLiteral("套索区域内没有匹配的航迹")),
                      QStringLiteral("空间查询 + 搜索无匹配：%1").arg(mp->emptyText()));
                mp->setSearchText(QString());
                check(mp->totalCount() == expect, QStringLiteral("清空搜索后回到空间查询结果 %1 条").arg(mp->totalCount()));
                // 大范围套索（把全部数据都圈进来）必须一条不漏
                {
                    double mnLat = 90, mxLat = -90, mnLon = 180, mxLon = -180;
                    for (const Track &tr : store->tracks())
                        for (const TrackPoint &p : tr.points) {
                            mnLat = qMin(mnLat, p.lat);
                            mxLat = qMax(mxLat, p.lat);
                            mnLon = qMin(mnLon, p.lon);
                            mxLon = qMax(mxLon, p.lon);
                        }
                    const double pad = 1.0;
                    QVector<LassoVertex> big;
                    big << LassoVertex(0, mnLat - pad, mnLon - pad) << LassoVertex(1, mnLat - pad, mxLon + pad)
                        << LassoVertex(2, mxLat + pad, mxLon + pad) << LassoVertex(3, mxLat + pad, mnLon - pad);
                    int bigExpect = 0;
                    for (const Track &tr : store->tracks())
                        if (lassogeo::trackIntersectsPolygon(tr, big))
                            ++bigExpect;
                    ls->activate();
                    for (const LassoVertex &v : big)
                        ls->addVertex(v.lat, v.lon);
                    ls->closePolygon();
                    check(bigExpect == store->size() && mp->totalCount() == store->size(),
                          QStringLiteral("大范围套索：内存命中 %1 / 面板 %2 / 总数 %3")
                              .arg(bigExpect).arg(mp->totalCount()).arg(store->size()));
                }
                // 清除空间查询 → 恢复全部
                fp0->clickSpatialClear();
                check(mp->totalCount() == store->size() && !mp->spatialChipVisible(),
                      QStringLiteral("清除空间查询后恢复 %1 条").arg(mp->totalCount()));
            }

            // 标签
            w->toggleLabels();
            afterFrames([=]() {
                check(g->showLabels() && g->labelsDrawn() > 0, QStringLiteral("标签显示 %1 个").arg(g->labelsDrawn()));
                check(GlobeWidget::trackLabel(store->tracks()[0]).size() > 0, QStringLiteral("标签文字 %1").arg(GlobeWidget::trackLabel(store->tracks()[0])));
                w->toggleLabels();
                // 点迹：选一条点数较多的 ADS-B 航迹
                const int ti = store->indexOf(st->testTrackKey);
                const Track &t = store->tracks()[ti];
                w->togglePointDots(ti);
                w->isolateTrack(ti);     // 单独显示，保证鼠标处拾取到的就是这条（ADS-B 航迹很密）
                const TrackPoint mid = t.points[t.points.size() / 2];
                g->lookAt(mid.lon, mid.lat, 300.0);
                afterFrames([=]() {
                    check(w->pointDotsShown(ti) && layer->pointDotCount() == store->tracks()[ti].points.size(),
                          QStringLiteral("点迹 %1 个（期望 %2）").arg(layer->pointDotCount()).arg(store->tracks()[ti].points.size()));
                    check(layer->pointDotColor(ti) == layer->trackColor(ti), QStringLiteral("点迹使用所属航迹的实际颜色"));
                    const QString batchKey = trackSourceName(store->tracks()[ti].source) + QStringLiteral("::") + store->tracks()[ti].fileName;
                    layer->setFileColorOverride(batchKey, QColor("#0070C0"));
                    const QImage dotsImage = g->grabFramebuffer();
                    if (qEnvironmentVariableIsSet("RV_SHOT"))
                        dotsImage.save(QCoreApplication::applicationDirPath() + QStringLiteral("/dots-preview.png"));
                    check(layer->pointDotColor(ti) == QColor("#0070C0") && layer->trackColor(ti) == QColor("#0070C0"),
                          QStringLiteral("更换批次颜色后点迹与航迹一起更新"));
                    QPointF sp;
                    g->screenPos(mid.lon, mid.lat, TrackLayer::kAltitudeM, &sp);
                    sendMouse(QEvent::MouseMove, sp, Qt::NoButton);
                    int ht = -1, hp = -1;
                    g->pointHover(&ht, &hp);
                    check(ht == ti && hp >= 0, QStringLiteral("悬停点迹 航迹 %1 点 %2").arg(ht).arg(hp));
                    w->togglePointDots(ti);
                    check(!w->pointDotsShown(ti), QStringLiteral("单条查看可以临时隐藏点迹"));
                    w->isolateTrack(-1);
                    check(w->pointDotsShown(ti), QStringLiteral("返回总览恢复原点迹选择"));
                    const int other = ti == 0 ? 1 : 0;
                    w->isolateTrack(other);
                    w->onEscape();
                    check(w->pointDotsShown(ti) && layer->hasPointDots(ti), QStringLiteral("查看另一航迹并 Esc 返回仍保留原点迹"));
                    afterFrames([=]() {
                        check(w->pointDotsShown(ti) && layer->pointDotCount() == store->tracks()[ti].points.size(),
                              QStringLiteral("返回总览后实际绘制原航迹全部点迹"));
                        w->togglePointDots(ti);
                        // 时间筛选
                        FilterPanel *fp = w->filterPanel();
                        // 用真实点所在的北京时间日期，保证只填结束时间时不会跨日。
                        const qint64 anchor = mid.t;
                        const qint64 bjOffset = 8LL * 3600000;
                        const qint64 day = (anchor + bjOffset) / 86400000 * 86400000 - bjOffset;
                        const qint64 lo = qBound<qint64>(day, anchor / 60000 * 60000 - 1800000, day + 23 * 3600000 - 60000);
                        const qint64 hi = lo + 3600000;
                        int expect = 0;
                        for (const Track &tr : store->tracks()) {
                            bool any = false;
                            for (const TrackPoint &p : tr.points)
                                if (p.t >= lo && p.t <= hi) {
                                    any = true;
                                    break;
                                }
                            expect += any;
                        }
                        fp->setInputs(hi, lo);
                        fp->clickApply();
                        check(fp->errorText() == QStringLiteral("起始时间必须早于结束时间"), QStringLiteral("时间顺序校验：%1").arg(fp->errorText()));
                        fp->setInputs(lo, hi);
                        fp->clickApply();
                        const bool replayRangeOk = expect ? w->replay()->start() >= lo && w->replay()->end() <= hi
                                                         : w->replay()->start() == 0 && w->replay()->end() == 0;
                        check(w->displayedTrackCount() == expect && replayRangeOk,
                              QStringLiteral("时间筛选后显示 %1 条（期望 %2），回放 %3 ~ %4").arg(w->displayedTrackCount()).arg(expect)
                                  .arg(formatBeijingTime(w->replay()->start()), formatBeijingTime(w->replay()->end())));
                        fp->clickClear();
                        // 宽松格式输入：斜杠日期、紧凑格式、只填时间、只填日期
                        {
                            const QDateTime b = QDateTime::fromMSecsSinceEpoch(lo + 8LL * 3600 * 1000, Qt::UTC);
                            const QString d1 = QLocale::c().toString(b, QStringLiteral("yyyy/M/d H:mm"));
                            const QString d2 = QLocale::c().toString(b.addSecs(3600), QStringLiteral("yyyyMMdd HHmm"));
                            fp->setInputTexts(d1, d2);
                            fp->clickApply();
                            check(fp->errorText().isEmpty() && w->displayedTrackCount() == expect,
                                  QStringLiteral("宽松格式「%1」~「%2」：%3 条（期望 %4）%5").arg(d1, d2).arg(w->displayedTrackCount())
                                      .arg(expect).arg(fp->errorText()));
                            fp->setInputTexts(QLocale::c().toString(b, QStringLiteral("yyyy-MM-dd HH:mm")), QLocale::c().toString(b.addSecs(3600), QStringLiteral("H:mm")));
                            fp->clickApply();
                            check(fp->errorText().isEmpty() && w->displayedTrackCount() == expect,
                                  QStringLiteral("结束只填时间：%1 条 %2").arg(w->displayedTrackCount()).arg(fp->errorText()));
                            fp->setInputTexts(QLocale::c().toString(b, QStringLiteral("yyyy年M月d日")), QLocale::c().toString(b, QStringLiteral("yyyy-MM-dd")));
                            fp->clickApply();
                            check(fp->errorText().isEmpty() && w->displayedTrackCount() > 0,
                                  QStringLiteral("只填日期（整天）：%1 条 %2").arg(w->displayedTrackCount()).arg(fp->errorText()));
                            fp->setInputTexts(QStringLiteral("abc"), QStringLiteral("2026-13-40"));
                            fp->clickApply();
                            check(fp->errorText().contains(QStringLiteral("格式无法识别")),
                                  QStringLiteral("非法格式提示：%1").arg(fp->errorText()));
                            fp->clickClear();
                        }
                        // 点数筛选（按原始总点数）
                        int expectPc = 0;
                        for (const Track &tr : store->tracks())
                            expectPc += tr.source != TrackSource::Adsb || tr.points.size() >= 100;
                        fp->setPointCount(TrackSource::Adsb, true, 100, -1);
                        check(w->displayedTrackCount() == expectPc,
                              QStringLiteral("ADS-B ≥100 点筛选后显示 %1 条（期望 %2）").arg(w->displayedTrackCount()).arg(expectPc));
                        fp->setPointCount(TrackSource::Adsb, false, -1, -1);
                        check(w->displayedTrackCount() == store->size(), QStringLiteral("取消点数筛选后显示 %1 条").arg(w->displayedTrackCount()));
                        afterFrames([=]() {
                            check(layer->visibleTrackCount() == store->size(), QStringLiteral("筛选清除后端点 %1").arg(layer->visibleTrackCount()));
                            // 旗标：双击放置 / 双击删除；勾选两个测距
                            FlagStore *fs = w->flagStore();
                            const QPointF c(g->width() / 2.0, g->height() / 2.0);
                            sendMouse(QEvent::MouseButtonDblClick, c, Qt::LeftButton);
                            check(fs->flags().size() == 1 && fs->flags()[0].label == QStringLiteral("旗标 1"),
                                  QStringLiteral("双击放置旗标 %1 个").arg(fs->flags().size()));
                            fs->addFlag(mid.lat + 0.5, mid.lon + 0.5);
                            check(fs->flags().size() == 2 && fs->flags()[1].label == QStringLiteral("旗标 2"), QStringLiteral("第二个旗标编号"));
                            fs->toggleSelect(fs->flags()[0].id);
                            fs->toggleSelect(fs->flags()[1].id);
                            const MapFlag a = fs->flags()[0], b = fs->flags()[1];
                            const double km = geocalc::vincentyKm(a.lat, a.lon, b.lat, b.lon);
                            check(w->flagPanel()->geoText().startsWith(QStringLiteral("距离: %1 km").arg(km, 0, 'f', 1)),
                                  QStringLiteral("两旗标测距：%1").arg(w->flagPanel()->geoText().replace(QLatin1Char('\n'), QLatin1Char(' '))));
                            w->flagPanel()->placeFlag(QStringLiteral("95"), QStringLiteral("100"));
                            check(w->flagPanel()->coordError() == QStringLiteral("纬度范围 -90 ~ 90"), QStringLiteral("纬度校验"));
                            afterFrames([=]() {
                                check(g->flagsDrawn() == 2, QStringLiteral("地图上画出旗标 %1 个").arg(g->flagsDrawn()));
                                sendMouse(QEvent::MouseButtonDblClick, c + QPointF(0, -10), Qt::LeftButton);
                                check(w->flagStore()->flags().size() == 1, QStringLiteral("双击旗标删除，剩 %1 个").arg(w->flagStore()->flags().size()));
                                w->flagStore()->clearAll();
                                // 标尺：单击放两个航点
                                RulerState *rs = w->ruler();
                                rs->toggle();
                                const QPointF p1 = c + QPointF(-100, 0), p2 = c + QPointF(100, 60);
                                sendMouse(QEvent::MouseButtonPress, p1, Qt::LeftButton);
                                sendMouse(QEvent::MouseButtonRelease, p1, Qt::LeftButton);
                                sendMouse(QEvent::MouseButtonPress, p2, Qt::LeftButton);
                                sendMouse(QEvent::MouseButtonRelease, p2, Qt::LeftButton);
                                check(rs->isActive() && rs->waypoints().size() == 2 && w->isolatedTrack() < 0,
                                      QStringLiteral("标尺航点 %1 个，单击不选航迹").arg(rs->waypoints().size()));
                                const double d = rs->segments().value(0).distanceKm;
                                check(w->flagPanel()->rulerTotalText() == formatRulerDistance(d) && w->flagPanel()->segmentTexts().size() == 1,
                                      QStringLiteral("标尺总距离 %1，%2").arg(w->flagPanel()->rulerTotalText(), w->flagPanel()->segmentTexts().value(0)));
                                afterFrames([=]() {
                                    check(g->rulerMarkersDrawn() == 2, QStringLiteral("地图上画出航点 %1 个").arg(g->rulerMarkersDrawn()));
                                    w->onEscape();
                                    check(!w->ruler()->isActive() && w->ruler()->waypoints().isEmpty(), QStringLiteral("Esc 关闭标尺"));
                                    // 设置面板：字号全局缩放（10–20 钳制），回到 14 后 rem 换算还原
                                    w->activatePanel(PanelId::Settings);
                                    SettingsPanel *sp = w->settingsPanel();
                                    check(int(PanelId::Count) == 5 && w->activePanel() == int(PanelId::Settings),
                                          QStringLiteral("侧栏面板 %1 个，设置面板已打开").arg(int(PanelId::Count)));
                                    sp->setFontValue(18);
                                    check(UiScale::instance()->basePx() == 18 && ui::px(1.0) == 18 && ui::px(0.786) == 14,
                                          QStringLiteral("字号 18：1rem=%1px 0.786rem=%2px").arg(ui::px(1.0)).arg(ui::px(0.786)));
                                    check(Theme::instance()->qss(QStringLiteral("a { font-size: 11px; }")).contains(QStringLiteral("font-size: 14px")),
                                          QStringLiteral("QSS 字号随根字号缩放"));
                                    sp->setFontValue(60);
                                    check(UiScale::instance()->basePx() == ui::kFontMaxPx,
                                          QStringLiteral("字号上限钳制为 %1").arg(UiScale::instance()->basePx()));
                                    QCoreApplication::processEvents();
                                    QCoreApplication::processEvents();
                                    {
                                        QString layout;
                                        const bool lok = w->appStatusBar()->checkLayout(&layout);
                                        check(lok, QStringLiteral("字号 50 时状态栏各项不重叠：%1").arg(layout));
                                    }
                                    if (qEnvironmentVariableIsSet("RV_SHOT")) {
                                        auto settle = []() {
                                            QElapsedTimer t;
                                            t.start();
                                            while (t.elapsed() < 500)
                                                QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
                                        };
                                        const QString dir = QCoreApplication::applicationDirPath();
                                        w->resize(1600, 1000);
                                        w->activatePanel(PanelId::Manage);
                                        settle();
                                        w->grab().save(dir + QStringLiteral("/shot50_manage.png"));
                                        w->activatePanel(PanelId::Settings);
                                        settle();
                                        w->grab().save(dir + QStringLiteral("/shot50_settings.png"));
                                        w->activatePanel(PanelId::TimeFilter);
                                        w->filterPanel()->openCalendar(0);
                                        settle();
                                        w->grab().save(dir + QStringLiteral("/shot50_filter.png"));
                                        sp->setFontValue(14);
                                        settle();
                                        w->grab().save(dir + QStringLiteral("/shot14_filter.png"));
                                        w->filterPanel()->openCalendar(0);   // 收起
                                        sp->setFontValue(14);
                                        w->activatePanel(PanelId::Manage);
                                        settle();
                                        w->grab().save(dir + QStringLiteral("/shot14_manage.png"));
                                    }
                                    sp->setFontValue(14);
                                    check(ui::px(0.786) == 11, QStringLiteral("字号还原 14：0.786rem=%1px").arg(ui::px(0.786)));
                                    // ---- 视图菜单的整体开关：隐藏/显示所有数据源、重置所有筛选、清空点迹 ----
                                    {
                                        QMenu *fileMenu = nullptr, *viewMenu = nullptr;
                                        for (QAction *a : w->menuBar()->actions()) {
                                            if (a->text() == QStringLiteral("文件"))
                                                fileMenu = a->menu();
                                            else if (a->text() == QStringLiteral("视图"))
                                                viewMenu = a->menu();
                                        }
                                        auto findAct = [](QMenu *m, const QString &t) -> QAction * {
                                            if (!m)
                                                return nullptr;
                                            const QList<QAction *> acts = m->actions();
                                            for (QAction *a : acts)
                                                if (a->text() == t)
                                                    return a;
                                            return nullptr;
                                        };
                                        check(fileMenu && viewMenu,
                                              QStringLiteral("菜单栏有「文件」「视图」菜单"));
                                        check(!findAct(fileMenu, QStringLiteral("清空航迹")),
                                              QStringLiteral("文件菜单已取消「清空航迹」"));
                                        QAction *hideAll = findAct(viewMenu, QStringLiteral("隐藏所有数据源"));
                                        QAction *resetAll = findAct(viewMenu, QStringLiteral("重置所有筛选"));
                                        QAction *clearDots = findAct(viewMenu, QStringLiteral("清空所有点迹显示"));
                                        check(hideAll && resetAll && clearDots,
                                              QStringLiteral("视图菜单有隐藏数据源 / 重置筛选 / 清空点迹三项"));
                                        auto shownChips = [sb]() {
                                            int n = 0;
                                            const QStringList chips = sb->sourceTexts();
                                            for (const QString &s : chips)
                                                if (!s.startsWith(QStringLiteral("off ")))
                                                    ++n;
                                            return n;
                                        };
                                        if (hideAll) {
                                            const int chipTotal = sb->sourceTexts().size();
                                            hideAll->trigger();
                                            check(shownChips() == 0
                                                      && hideAll->text() == QStringLiteral("显示所有数据源"),
                                                  QStringLiteral("隐藏所有数据源：%1 个 chip 全部隐藏，按钮变为「显示所有数据源」")
                                                      .arg(chipTotal));
                                            hideAll->trigger();
                                            check(shownChips() == chipTotal
                                                      && hideAll->text() == QStringLiteral("隐藏所有数据源"),
                                                  QStringLiteral("显示所有数据源：%1 个 chip 全部恢复").arg(chipTotal));
                                            // 手动逐个点掉 chip 到全部隐藏，文字也要跟着变
                                            for (int i = 0; i < chipTotal; ++i)
                                                sb->clickSource(i);
                                            check(shownChips() == 0
                                                      && hideAll->text() == QStringLiteral("显示所有数据源"),
                                                  QStringLiteral("手动隐藏全部数据源后按钮同样变为「显示所有数据源」"));
                                            hideAll->trigger();     // 恢复全部显示
                                        }
                                        if (clearDots) {
                                            w->togglePointDots(0);
                                            const bool on = w->pointDotsShown(0);
                                            clearDots->trigger();
                                            check(on && !w->pointDotsShown(0),
                                                  QStringLiteral("清空所有点迹显示：右键显示的航迹点迹被全部取消"));
                                        }
                                        if (resetAll) {
                                            FilterPanel *filters = w->filterPanel();
                                            const TrackFilterState *state = w->filterPanelState();
                                            ManageState *manage = w->manageState();
                                            SpatialLasso *lasso = w->spatialLasso();
                                            filters->setInputs(store->minTime(), store->maxTime() + 60000);
                                            filters->clickApply();
                                            for (TrackSource s : { TrackSource::Adsb, TrackSource::Radar, TrackSource::RadarRaw })
                                                filters->setPointCount(s, true, 2, 100);
                                            w->isolateTrack(1);
                                            QStringList visKeys;
                                            for (int i = 0; i < qMin(5, store->size()); ++i)
                                                visKeys << store->tracks().at(i).key();
                                            manage->showAll(visKeys);
                                            const TrackPoint &p = store->tracks().first().points.first();
                                            lasso->activate();
                                            lasso->addVertex(p.lat - 0.05, p.lon - 0.05);
                                            lasso->addVertex(p.lat - 0.05, p.lon + 0.05);
                                            lasso->addVertex(p.lat + 0.05, p.lon);
                                            lasso->closePolygon();
                                            manage->addHighlight(store->tracks().first().id);
                                            w->managePanel()->setSearchText(QStringLiteral("no matches"));
                                            manage->page = 2;
                                            if (hideAll)
                                                hideAll->trigger();     // 再全部隐藏
                                            check(state->hasSpatialFilter() && manage->spatialQueryActive()
                                                      && state->timeActive && !manage->highlighted().isEmpty()
                                                      && !manage->visibleKeys().isEmpty() && w->displayedTrackCount() == visKeys.size(),
                                                  QStringLiteral("重置前套索、时间、高亮与可见集合均已生效"));
                                            const int before = w->property("applyDisplayCount").toInt();
                                            // 每次 reloadPage 完成查询后用 setRows 重置管理表格模型。
                                            int pageQueries = 0;
                                            ManageModel *model = w->managePanel()->findChild<ManageModel *>();
                                            const auto countPages = QObject::connect(model, &ManageModel::modelReset, w,
                                                                                     [&pageQueries]() { ++pageQueries; });
                                            resetAll->trigger();
                                            QObject::disconnect(countPages);
                                            check(pageQueries == 1, QStringLiteral("重置所有筛选查询管理分页 %1 次（期望 1）").arg(pageQueries));
                                            const int calls = w->property("applyDisplayCount").toInt() - before;
                                            check(calls == 1, QStringLiteral("重置所有筛选调用 applyDisplay %1 次（期望 1）").arg(calls));
                                            check(!state->hasSpatialFilter() && state->spatialPolygon.isEmpty()
                                                      && lasso->vertices().isEmpty() && !lasso->isActive() && !lasso->isClosed()
                                                      && !manage->spatialQueryActive() && manage->spatialKeys().isEmpty(),
                                                  QStringLiteral("重置后空间几何判定条件关闭、套索顶点与管理空间查询清空"));
                                            check(!state->timeActive && state->timeMin == 0 && state->timeMax == 0,
                                                  QStringLiteral("重置后时间筛选清空"));
                                            for (const TrackFilterState::PointCount &pc : state->pc)
                                                check(!pc.enabled && pc.min == -1 && pc.max == -1, QStringLiteral("重置后点数筛选与上下限清空"));
                                            check(manage->highlighted().isEmpty() && manage->filter.searchText.isEmpty()
                                                      && manage->page == 1 && w->managePanel()->totalCount() == store->size()
                                                      && !w->managePanel()->spatialChipVisible(),
                                                  QStringLiteral("重置后管理面板清除高亮与查询，并回到全库第一页"));
                                            check(w->displayedTrackCount() == store->size()
                                                      && w->isolatedTrack() < 0
                                                      && manage->visibleKeys().isEmpty()
                                                      && shownChips() == sb->sourceTexts().size()
                                                      && (!hideAll || hideAll->text() == QStringLiteral("隐藏所有数据源")),
                                                  QStringLiteral("重置所有筛选：%1 条全部显示、单独显示/可见集合/点数筛选清空、数据源恢复显示")
                                                      .arg(w->displayedTrackCount()));
                                        }
                                    }
                                    // 批量数据管理：按批次从数据库硬删除 Radar 批次
                                    qint64 radarId = -1;
                                    int radarCount = 0;
                                    for (const BatchInfo &b : trackdb::batches())
                                        if (b.source == TrackSource::Radar) {
                                            radarId = b.id;
                                            radarCount = b.trackCount;
                                        }
                                    const int before = store->size();
                                    QString derr;
                                    const bool delOk = radarId >= 0 && w->manageState()->hardDeleteBatch(radarId, &derr);
                                    const ManageStats after = trackdb::stats();
                                    int radarLeft = 0;
                                    for (const Track &tr : store->tracks())
                                        radarLeft += tr.source == TrackSource::Radar;
                                    check(delOk && after.totalBatches == 2 && after.totalTracks == total - radarCount
                                              && store->size() == before - radarCount && radarLeft == 0
                                              && trackdb::loadBatchTracks(radarId).isEmpty(),
                                          QStringLiteral("硬删除 Radar 批次 %1 条：库内剩 %2 条 / %3 批次，内存 %4 条 %5")
                                              .arg(radarCount).arg(after.totalTracks).arg(after.totalBatches).arg(store->size()).arg(derr));
                                    // loadDefaultTiles 的优先级是「离线高德近岸 > natural_earth4 > maxZoom 最高」，
                                    // 打包目录里带了 amap_coast 时就该选中它（这条断言原来只认 natural_earth4，已过时）
                                    {
                                        const QString tn = g->tileName();
                                        check(tn.contains(QStringLiteral("amap"), Qt::CaseInsensitive)
                                                  || tn.contains(QStringLiteral("Natural Earth")),
                                              QStringLiteral("默认瓦片源：%1").arg(tn));
                                    }
                                    afterFrames([=]() {
                                        check(g->glErrorCount() == 0, QStringLiteral("新功能测试后 OpenGL 错误数 %1").arg(g->glErrorCount()));
                                        finish();
                                    });
                                });
                            });
                        });
                    });
                });
            });
        });
    };

    *runNext = [=]() {
        if (*step >= jobs->size()) {
            QObject::disconnect(*conn);
            afterFrames(verify);
            return;
        }
        const Job &j = jobs->at(*step);
        w->importFile(j.kind, j.path, j.kind == TrackSource::Radar ? QStringLiteral("Radar") : QString(),
                      j.kind == TrackSource::Radar ? QColor("#0070C0") : QColor());
        check(sb->isLoadingShown(), QStringLiteral("导入 %1 时显示进度").arg(trackSourceName(j.kind)));
        statusConsistent(QStringLiteral("导入中"));
    };
    *conn = QObject::connect(w, &MainWindow::importFinished, w, [=](bool ok, const QString &msg) {
        const Job &j = jobs->at(*step);
        check(ok, QStringLiteral("导入 %1：%2").arg(trackSourceName(j.kind), msg));
        // 解析完成后进度百分比消失；后台入库期间显示「保存中」（StatusBar.vue persisting）
        check(sb->loadingText() == (w->isPersisting() ? QStringLiteral("保存中") : QString()),
              QStringLiteral("导入完成后进度项 [%1]（入库中=%2）").arg(sb->loadingText()).arg(w->isPersisting()));
        statusConsistent(QStringLiteral("导入 %1 后").arg(trackSourceName(j.kind)));
        ++*step;
        QTimer::singleShot(0, *runNext);
    });
    QTimer::singleShot(200, *runNext);
}

} // namespace selftest
