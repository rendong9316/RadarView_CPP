#include "selftest.h"

#include "apppaths.h"
#include "appstatusbar.h"
#include "diagnosticspanel.h"
#include "drawingcontroller.h"
#include "globewidget.h"
#include "mainwindow.h"
#include "managepanel.h"
#include "point3dadvancedpanel.h"
#include "point3dwindow.h"
#include "radarsite.h"
#include "replaycontroller.h"
#include "track.h"
#include "trackanalysis.h"
#include "trackanalysiswindow.h"
#include "trackdiag.h"
#include "tracklayer.h"
#include "trackparsers.h"
#include "trackpointdialog.h"

#include <QAbstractSpinBox>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QFileDialog>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMessageBox>
#include <QTemporaryDir>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QMouseEvent>
#include <QOpenGLContext>
#include <QOpenGLFramebufferObject>
#include <QTemporaryFile>
#include <QTextStream>
#include <QTimer>
#include <QWindow>
#include <cmath>
#include <functional>
#include <memory>

namespace selftest {

// 独立 framebuffer 只画航迹。读取线段中点像素，覆盖 ES2 实际上传、时间比较和绘制。
static void testTrackCacheLifetime(GlobeWidget *g, const std::function<void(bool, const QString &)> &check)
{
    g->makeCurrent();
    QOpenGLFunctions *gl = g->context()->functions();
    const QSize size(256, 128);
    QOpenGLFramebufferObject target(size);
    TrackLayer layer;
    if (!target.bind() || !layer.initialize(gl)) {
        check(false, QStringLiteral("缓存回归离屏初始化：%1").arg(layer.shaderLog()));
        layer.cleanup();
        return;
    }
    TrackStore store;
    layer.setStore(&store);
    const QVector3D eye(3, 0, 0);
    layer.setEye(eye);
    QMatrix4x4 mvp;
    mvp.ortho(-0.5f, 0.5f, -0.25f, 0.25f, 0.1f, 10.0f);
    mvp.lookAt(eye, QVector3D(), QVector3D(0, 0, 1));
    auto draw = [&]() {
        target.bind();
        gl->glViewport(0, 0, size.width(), size.height());
        gl->glClearColor(0, 0, 0, 1);
        gl->glClear(GL_COLOR_BUFFER_BIT);
        layer.draw(mvp, size, 1);
    };
    const QPoint center(128, 64);
    auto centerLit = [&]() {
        GLubyte pixel[4] = {};
        gl->glReadPixels(center.x(), center.y(), 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
        return qMax(pixel[0], qMax(pixel[1], pixel[2])) > 80;
    };
    const qint64 jan2025 = 1735689600000LL;
    const qint64 jan2026 = 1767225600000LL;
    auto track = [](const QString &file, qint64 start) {
        Track t;
        t.id = file;
        t.fileName = file;
        t.source = TrackSource::Radar;
        TrackPoint p;
        p.t = start;
        p.lon = -14;
        t.points.append(p);
        p.t += 1000;
        p.lon = 14;
        t.points.append(p);
        t.rawPoints = t.points;
        for (TrackPoint &point : t.rawPoints)
            point.t += 5000;
        return t;
    };
    const Track early = track(QStringLiteral("2025"), jan2025);
    const Track late = track(QStringLiteral("2026"), jan2026);
    const QString group = QStringLiteral("Radar::2026");
    auto pick = [&]() { return layer.pick(mvp, eye, size, center, 4); };
    using Upload = TrackLayer::UploadForTest;
    layer.setForceUploadFailureForTest(true, 0, Upload::Index);
    store.addTracks({early});
    draw();
    const bool retryIndex = layer.needsUploadRetry();
    draw();
    layer.setForceUploadFailureForTest(false, 0, Upload::Index);
    draw();
    check(retryIndex && !layer.needsUploadRetry() && !centerLit() && pick() < 0
              && layer.visibleTrackCount() == 0 && layer.staticRebuildCount() == 0
              && !layer.uploadWarning().isEmpty() && layer.builtVersion() != store.version(),
          QStringLiteral("索引连续两次失败：停画、停止拾取和重试，产生状态栏提示"));
    layer.setRadarPointMode(RadarPointMode::Associated);
    draw();
    check(centerLit() && pick() == 0 && layer.visibleTrackCount() == 1 && layer.staticRebuildCount() == 1
              && layer.builtVersion() == store.version() && layer.uploadWarning().isEmpty()
              && gl->glGetError() == GL_NO_ERROR,
          QStringLiteral("切换点列后恢复索引、发布新几何、拾取与像素，GL 错误数 0"));
    layer.setRadarPointMode(RadarPointMode::Smooth);
    draw();
    store.addTracks({late});
    layer.setPointDotTracks({0, 1});
    draw();
    for (RadarPointMode mode : {RadarPointMode::Associated, RadarPointMode::Smooth}) {
        layer.setRadarPointMode(mode);
        draw();
    }
    check(layer.liveGeometryBuffers() == 4 && layer.peakGeometryBuffers() == 4,
          QStringLiteral("两组同时替换线段与点迹时 VBO 峰值=%1（四份有效缓冲）").arg(layer.peakGeometryBuffers()));
    pick();
    const quint64 uploads = layer.pointDotUploadCount();
    const quint64 projections = layer.pickRebuildCount();
    store.removeTracks({early.key()});
    layer.setPointDotTracks({0});
    draw();
    check(pick() == 0 && layer.pointDotUploadCount() == uploads && layer.pickRebuildCount() == projections,
          QStringLiteral("删除首轨后保留轨迹：点迹上传 %1 -> %2，拾取重投影 %3 -> %4")
              .arg(uploads).arg(layer.pointDotUploadCount()).arg(projections).arg(layer.pickRebuildCount()));
    check(layer.groupBaseTime(group) == jan2026, QStringLiteral("跨年删除后剩余文件原点=%1").arg(layer.groupBaseTime(group)));
    layer.setReplay(true, jan2026);
    draw();
    const bool earlyVisible = centerLit();
    layer.setReplay(true, jan2026 + 1000);
    draw();
    check(!earlyVisible && centerLit(), QStringLiteral("逐秒回放：线段中点在终点前一秒不可见，到时可见"));

    int index = -1;
    layer.setTimeFilter(true, jan2026 + 1000, jan2026 + 1000);
    const QPoint end(190, 64);
    check(!layer.pickPointDot(mvp, eye, size, end, 0, &index), QStringLiteral("时间筛选待绘制时无过期点命中"));
    draw();
    check(layer.pickPointDot(mvp, eye, size, end, 0, &index) && index == 1, QStringLiteral("筛选重绘后命中原始点序号 1"));
    layer.setTimeFilter(false, 0, 0);
    for (int n = 0; n < 4; ++n) {
        layer.setRadarPointMode(n % 2 ? RadarPointMode::Smooth : RadarPointMode::Associated);
        draw();
        check(layer.groupBaseTime(group) == jan2026 + (n % 2 ? 0 : 5000)
                  && layer.liveGeometryBuffers() == 2 && layer.peakGeometryBuffers() == 4,
              QStringLiteral("切换点列 %1：原点 %2，存活/峰值 VBO %3/%4")
                  .arg(n).arg(layer.groupBaseTime(group)).arg(layer.liveGeometryBuffers()).arg(layer.peakGeometryBuffers()));
    }
    Track sameFile = track(late.fileName, jan2025);
    sameFile.id = early.id;
    for (TrackPoint &p : sameFile.points)
        p.lat = 70;
    store.addTracks({sameFile});
    layer.setReplay(true, jan2026);
    draw();
    const bool longGroupEarly = centerLit();
    layer.setReplay(true, jan2026 + 1000);
    draw();
    check(layer.groupBaseTime(group) == jan2025 && !longGroupEarly && centerLit(),
          QStringLiteral("单个文件组跨度一年时仍区分相邻秒"));
    store.clear();
    draw();
    check(pick() == -1 && !layer.pickPointDot(mvp, eye, size, end, 0, &index)
              && layer.cachedPickTrackCount() == 0 && layer.liveGeometryBuffers() == 0,
          QStringLiteral("清空后航迹与点拾取均为空，拾取缓存和几何 VBO 归零"));
    const quint64 published = layer.builtVersion();
    const quint64 builds = layer.staticRebuildCount();
    const quint64 dotUploads = layer.pointDotUploadCount();
    layer.setReplay(false, 0);
    // 第一批线段已上传，故障落在点迹上传；下一帧重试则落在线段上传。
    layer.setForceUploadFailureForTest(true, 1);
    store.addTracks({late});
    layer.setPointDotTracks({0});
    draw();
    check(layer.needsUploadRetry() && !centerLit() && layer.segmentCount() == 0
              && layer.visibleTrackCount() == 0 && layer.pointDotCount() == 0 && pick() < 0
              && layer.liveGeometryBuffers() == 0 && layer.builtVersion() == published
              && layer.staticRebuildCount() == builds && layer.pointDotUploadCount() == dotUploads,
          QStringLiteral("上传失败：无批次、像素、拾取及上传计数，已发布版本保留"));
    draw();
    check(!layer.needsUploadRetry() && layer.liveGeometryBuffers() == 0 && layer.builtVersion() == published,
          QStringLiteral("连续两次失败后停止申请重绘"));
    layer.setForceUploadFailureForTest(false);
    layer.retryFailedUploads();
    draw();
    check(centerLit() && layer.segmentCount() > 0 && layer.pointDotCount() == 2 && pick() == 0
              && layer.builtVersion() == store.version() && layer.staticRebuildCount() == builds + 1
              && layer.pointDotUploadCount() == dotUploads + 1 && layer.liveGeometryBuffers() == 2,
          QStringLiteral("解除注入后首帧恢复批次、像素、点迹、拾取和版本"));

    const quint64 recovered = layer.builtVersion();
    layer.setForceUploadFailureForTest(true);
    store.addTracks({early});
    draw();
    check(centerLit() && pick() == 0 && layer.visibleTrackCount() == 1 && layer.pointDotCount() == 2
              && layer.builtVersion() == recovered && layer.staticRebuildCount() == builds + 1,
          QStringLiteral("新组上传失败时已就绪组仍可绘制、拾取且未重传"));
    layer.setForceUploadFailureForTest(false);

    // 离屏轨迹建立跨年原点；每次测试的可见线段只走 1 ms，避免插值头部经过中点。
    const qint64 boundary = jan2025 + (1LL << 35);
    for (int offset : {0, 1}) {
        store.clear();
        Track sample = track(late.fileName, boundary + offset - 1);
        sample.points[1].t = boundary + offset;
        store.addTracks({sameFile, sample});
        layer.setPointDotTracks({});
        layer.setReplay(true, sample.points.first().t);
        draw();
        const bool before = centerLit();
        layer.setReplay(true, sample.points.last().t);
        draw();
        check(!before && centerLit(), QStringLiteral("跨年块边界 %1 → %2 ms 相邻帧像素可区分")
                  .arg(offset - 1).arg(offset));
    }
    store.clear();
    Track single = late;
    single.points.resize(1);
    single.points[0].lon = 0;
    store.addTracks({single});
    layer.setReplay(false, 0);
    draw();
    const bool initialDot = centerLit() && pick() == 0;
    layer.setForceUploadFailureForTest(true, 0, Upload::Dynamic);
    layer.setReplay(true, jan2026);
    draw();
    check(initialDot && !centerLit() && pick() < 0 && layer.endpoints().isEmpty() && layer.needsUploadRetry(),
          QStringLiteral("动态上传失败：单点航迹端点像素和拾取同时消失"));
    layer.setForceUploadFailureForTest(false, 0, Upload::Dynamic);
    draw();
    check(centerLit() && pick() == 0 && layer.visibleTrackCount() == 1 && !layer.needsUploadRetry(),
          QStringLiteral("动态上传解除故障后首帧恢复端点和拾取"));
    layer.setForceUploadFailureForTest(true, 0, Upload::Dynamic);
    layer.setReplay(true, jan2026 + 1);
    draw();
    draw();
    draw();
    const bool paused = !layer.needsUploadRetry() && !layer.uploadWarning().isEmpty() && pick() < 0;
    mvp.scale(1.1f);
    draw();
    const bool cameraRetried = layer.needsUploadRetry() && pick() < 0;
    draw();
    layer.setReplay(true, jan2026 + 2);
    draw();
    check(paused && cameraRetried && layer.needsUploadRetry() && pick() < 0,
          QStringLiteral("动态重试耗尽后相机和回放时刻变化均重新尝试"));
    layer.setForceUploadFailureForTest(false, 0, Upload::Dynamic);
    draw();

    store.clear();
    store.addTracks({late});
    layer.setForceUploadFailureForTest(true, 0, Upload::Dynamic);
    layer.setReplay(true, jan2026 + 500);
    draw();
    const bool missingHead = !centerLit() && pick() < 0;
    layer.setReplay(true, jan2026 + 1000);
    draw();
    check(missingHead && centerLit() && pick() == 0 && layer.endpoints().isEmpty(),
          QStringLiteral("动态失败时插值头部不可拾取，已走完的静态线段仍可见且可拾取"));
    layer.setForceUploadFailureForTest(false, 0, Upload::Dynamic);
    check(gl->glGetError() == GL_NO_ERROR, QStringLiteral("跨年回放专项 GL 错误数 0"));
    layer.cleanup();
}

// 走正式的绘图导入路径：接受文件选择并关闭成功提示，触发 errorMessage(QString())。
static bool importTestDrawing(MainWindow *w)
{
    DrawingController *controller = w->findChild<DrawingController *>();
    QTemporaryDir dir;
    DrawingManager drawing;
    drawing.addText(32, 119, QStringLiteral("暂停提示测试"), Qt::white, 14);
    const QString path = dir.filePath(QStringLiteral("drawing.json"));
    QString error;
    if (!controller || !dir.isValid() || !drawing.saveToFile(path, &error))
        return false;

    const bool previous = QApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    bool selected = false;
    bool cleared = false;
    const auto conn = QObject::connect(controller, &DrawingController::errorMessage, w,
                                       [&](const QString &msg) { cleared = msg.isEmpty(); });
    QElapsedTimer elapsed;
    elapsed.start();
    QTimer dialogs;
    QObject::connect(&dialogs, &QTimer::timeout, w, [&]() {
        QWidget *modal = QApplication::activeModalWidget();
        if (elapsed.elapsed() > 10000) {
            if (QDialog *dialog = qobject_cast<QDialog *>(modal))
                dialog->reject();
        } else if (QFileDialog *file = qobject_cast<QFileDialog *>(modal)) {
            QLineEdit *name = file->findChild<QLineEdit *>(QStringLiteral("fileNameEdit"));
            if (!name)
                return;
            name->setText(path);
            QMetaObject::invokeMethod(file, "accept");
            selected = true;
        } else if (QMessageBox *message = qobject_cast<QMessageBox *>(modal)) {
            message->accept();
        }
    });
    dialogs.start(30);
    controller->importDrawings();
    QObject::disconnect(conn);
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, previous);
    return selected && cleared && w->drawing()->count() == 1;
}

// 调试态势专项自检：RadarView.exe --debugtest <track.mat> <detPointDir> [adsb.csv]
// 使用真实 data/ 数据验证 Phase 1/2/3 新增能力，日志写 debugtest.log
void runDebugTest(MainWindow *w, const QString &mat, const QString &detDir, const QString &adsbCsv)
{
    struct State {
        QFile log;
        QTextStream out;
        int failures = 0;
        QElapsedTimer clock;
    };
    auto st = std::make_shared<State>();
    st->log.setFileName(QCoreApplication::applicationDirPath() + QStringLiteral("/debugtest.log"));
    st->log.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text);
    st->out.setDevice(&st->log);
    st->out.setCodec("UTF-8");
    st->clock.start();
    w->setProperty("noDialogs", true);

    GlobeWidget *g = w->globe();
    TrackStore *store = w->trackStore();
    ReplayController *rp = w->replay();
    AppStatusBar *sb = w->appStatusBar();

    auto check = [st](bool ok, const QString &what) {
        st->out << (ok ? "PASS " : "FAIL ") << what << "\n";
        st->out.flush();
        if (!ok)
            ++st->failures;
    };
    auto afterFrames = [g, st](std::function<void()> next) {
        const quint64 target = g->frameCount() + 3;
        auto poll = std::make_shared<std::function<void()>>();
        QElapsedTimer t;
        t.start();
        *poll = [g, target, next, poll, t]() {
            if (g->frameCount() >= target || t.elapsed() > 10000) {
                next();
                return;
            }
            g->update();
            QTimer::singleShot(30, *poll);
        };
        QTimer::singleShot(30, *poll);
    };
    auto finish = [st, g, check]() {
        testTrackCacheLifetime(g, check);
        st->out << (st->failures == 0 ? "RESULT OK" : "RESULT FAILED")
                << " (" << st->failures << " failures, " << st->clock.elapsed() << " ms)\n";
        st->out.flush();
        st->log.close();
        QCoreApplication::exit(st->failures == 0 ? 0 : 1);
    };

    // 前面的诊断用例依赖纯雷达数据；最后再导入 CSV，同时观察两组真实 VBO。
    auto testStaticGroups = [=]() {
        if (adsbCsv.isEmpty()) {
            finish();
            return;
        }
        const int radarCount = store->size();
        auto imported = std::make_shared<QMetaObject::Connection>();
        *imported = QObject::connect(w, &MainWindow::importFinished, w, [=](bool ok, const QString &msg) {
            QObject::disconnect(*imported);
            check(ok && store->size() > radarCount, QStringLiteral("导入对照 ADS-B 文件：%1").arg(msg));
            if (!ok || store->size() <= radarCount) {
                finish();
                return;
            }
            afterFrames([=]() {
                TrackLayer *layer = g->trackLayer();
                const auto groupKey = [](const Track &t) {
                    return trackSourceName(t.source) + QStringLiteral("::") + t.fileName;
                };
                const QString radar = groupKey(store->tracks().first());
                const QString adsb = groupKey(store->tracks().at(radarCount));
                rp->stop();
                layer->setPointDotTracks({0, radarCount});
                g->grabFramebuffer();
                const quint64 dotUploads = layer->pointDotUploadCount();
                const quint64 version = layer->builtVersion();
                const quint64 total = layer->staticRebuildCount();
                const quint64 radarBefore = layer->groupRebuildCount(radar);
                const quint64 adsbBefore = layer->groupRebuildCount(adsb);
                check(version == store->version() && radarBefore > 0 && adsbBefore > 0
                          && layer->pointDotColor(0).isValid() && layer->pointDotColor(radarCount).isValid(),
                      QStringLiteral("静态几何就绪 version=%1 total=%2 radar=%3 adsb=%4")
                          .arg(version).arg(total).arg(radarBefore).arg(adsbBefore));

                w->setTrackColorMode(TrackLayer::TrackColorMode::ByTrack);
                const quint64 frame = g->frameCount();
                g->grabFramebuffer();
                g->grabFramebuffer();
                check(g->frameCount() >= frame + 2 && layer->builtVersion() == version
                          && layer->staticRebuildCount() == total && layer->pointDotUploadCount() == dotUploads,
                      QStringLiteral("按批号分色两帧后静态重建 %1 -> %2").arg(total).arg(layer->staticRebuildCount()));
                w->setTrackColorMode(TrackLayer::TrackColorMode::ByFile);
                const QColor color(Qt::magenta);
                w->applyTrackColor(0, color);
                layer->setDotScale(TrackSource::Radar, layer->dotScale(TrackSource::Radar) + 0.5);
                g->grabFramebuffer();
                check(layer->trackColor(0) == color && layer->builtVersion() == store->version()
                          && layer->pointDotColor(0) == color && layer->pointDotUploadCount() == dotUploads
                          && layer->staticRebuildCount() == total,
                      QStringLiteral("单文件颜色与端点大小修改后静态重建 %1 -> %2").arg(total).arg(layer->staticRebuildCount()));

                layer->setGroupVisible(adsb, false);
                g->grabFramebuffer();
                const int hiddenCount = layer->visibleTrackCount();
                layer->setGroupVisible(adsb, true);
                g->grabFramebuffer();
                check(hiddenCount == radarCount && layer->visibleTrackCount() == store->size()
                          && layer->staticRebuildCount() == total && layer->pointDotUploadCount() == dotUploads,
                      QStringLiteral("切换 ADS-B 显隐后端点 %1 -> %2，静态重建 %3")
                          .arg(hiddenCount).arg(layer->visibleTrackCount()).arg(layer->staticRebuildCount()));

                QHash<QString, quint64> radarGroupBefore;
                for (const Track &track : store->tracks()) {
                    if ((track.source == TrackSource::Radar || track.source == TrackSource::RadarRaw)
                            && !track.pointsForMode(RadarPointMode::Smooth)
                                    .isSharedWith(track.pointsForMode(RadarPointMode::Associated))) {
                        const QString key = groupKey(track);
                        radarGroupBefore.insert(key, layer->groupRebuildCount(key));
                    }
                }
                const int radarGroups = radarGroupBefore.size();
                quint64 expectedDotUploads = dotUploads;
                RadarPointMode previousMode = layer->radarPointMode();
                int switches = 0;
                for (RadarPointMode mode : {RadarPointMode::Associated, RadarPointMode::Smooth}) {
                    for (int index : {0, radarCount}) {
                        const Track &track = store->tracks().at(index);
                        const auto &nextPoints = track.pointsForMode(mode);
                        if (!nextPoints.isEmpty() && !track.pointsForMode(previousMode).isSharedWith(nextPoints))
                            ++expectedDotUploads;
                    }
                    w->setRadarPointMode(mode);
                    g->grabFramebuffer();
                    ++switches;
                    bool radarGroupsRebuilt = radarGroups > 0;
                    QStringList radarCounts;
                    for (auto it = radarGroupBefore.constBegin(); it != radarGroupBefore.constEnd(); ++it) {
                        const quint64 rebuilt = layer->groupRebuildCount(it.key());
                        radarGroupsRebuilt = radarGroupsRebuilt && rebuilt == it.value() + switches;
                        radarCounts.append(QStringLiteral("%1=%2").arg(it.key()).arg(rebuilt));
                    }
                    check(radarGroupsRebuilt
                              && layer->groupRebuildCount(adsb) == adsbBefore
                              && layer->pointDotUploadCount() == expectedDotUploads
                              && layer->staticRebuildCount() == total + switches * radarGroups,
                          QStringLiteral("切换%1后静态重建 radarGroups=%2 radar=[%3] adsb=%4 total=%5 dots=%6")
                              .arg(radarPointModeName(mode)).arg(radarGroups).arg(radarCounts.join(QStringLiteral("、")))
                              .arg(layer->groupRebuildCount(adsb)).arg(layer->staticRebuildCount())
                              .arg(layer->pointDotUploadCount()));
                    previousMode = mode;
                }
                check(g->glErrorCount() == 0, QStringLiteral("分组重绘 OpenGL 错误数=%1").arg(g->glErrorCount()));
                layer->setForceUploadFailureForTest(true);
                w->setRadarPointMode(RadarPointMode::Associated);
                afterFrames([=]() {
                    const int healthyCount = store->size() - radarCount;
                    const QString warning = sb->uploadWarningText();
                    check(!warning.isEmpty() && warning == layer->uploadWarning() && warning.contains(radar)
                              && !layer->needsUploadRetry() && layer->visibleTrackCount() == healthyCount,
                          QStringLiteral("雷达文件组暂停提示可见，健康 ADS-B 仍绘出 %1 条").arg(layer->visibleTrackCount()));
                    sb->setError(QStringLiteral("绘图操作前的临时错误"));
                    const bool imported = importTestDrawing(w);
                    check(imported && sb->errorText().isEmpty() && !warning.isEmpty() && sb->uploadWarningText() == warning,
                          QStringLiteral("正常导入绘图=%1，临时错误=[%2]，文件组暂停提示=[%3]")
                              .arg(imported).arg(sb->errorText(), sb->uploadWarningText()));
                    layer->setForceUploadFailureForTest(false);
                    afterFrames([=]() {
                        check(!warning.isEmpty() && sb->uploadWarningText() == warning
                                  && layer->visibleTrackCount() == healthyCount && layer->groupRebuildCount(adsb) == adsbBefore,
                              QStringLiteral("持续重绘时暂停提示保留，健康组端点数和重建计数稳定"));
                        QApplication::setActiveWindow(w);
                        QKeyEvent press(QEvent::KeyPress, Qt::Key_F5, Qt::NoModifier);
                        QApplication::sendEvent(w, &press);
                        QKeyEvent release(QEvent::KeyRelease, Qt::Key_F5, Qt::NoModifier);
                        QApplication::sendEvent(w, &release);
                        afterFrames([=]() {
                            check(sb->uploadWarningText().isEmpty() && layer->uploadWarning().isEmpty()
                                      && layer->visibleTrackCount() == store->size() && layer->groupRebuildCount(adsb) == adsbBefore
                                      && g->glErrorCount() == 0,
                                  QStringLiteral("F5 恢复故障文件组并撤下常驻提示，健康组持续绘制，GL 错误数 %1").arg(g->glErrorCount()));
                            finish();
                        });
                    });
                });
            });
        });
        w->importFile(TrackSource::Adsb, adsbCsv);
    };

    // 1. 导入真实雷达数据 track_20251210175946.mat
    auto conn = std::make_shared<QMetaObject::Connection>();
    *conn = QObject::connect(w, &MainWindow::importFinished, w, [=](bool ok, const QString &msg) {
        QObject::disconnect(*conn);
        check(ok && store->size() > 0, QStringLiteral("导入雷达 MAT：%1（%2 条）").arg(msg).arg(store->size()));
        if (!ok || store->size() < 2) {
            finish();
            return;
        }
        afterFrames([=]() {
            TrackLayer *layer = g->trackLayer();

            // 2. Phase 1: 按批号分色 vs 按文件分色（默认按文件分色）
            check(w->trackColorMode() == TrackLayer::TrackColorMode::ByFile,
                  QStringLiteral("默认着色模式为按数据源文件"));
            const QColor fileCol0 = layer->trackColor(0);
            const QColor fileCol1 = layer->trackColor(1);
            check(fileCol0 == fileCol1, QStringLiteral("按数据源文件模式同文件航迹同色"));
            w->setTrackColorMode(TrackLayer::TrackColorMode::ByTrack);
            const QColor batchCol0 = layer->trackColor(0);
            const QColor batchCol1 = layer->trackColor(1);
            check(batchCol0 != batchCol1, QStringLiteral("按批号分色模式不同航迹颜色区分：%1 vs %2")
                                              .arg(batchCol0.name(), batchCol1.name()));

            // 3. Phase 1: Ctrl+多选对比隔离 + 缩放至航迹
            w->toggleIsolatedTrack(0);
            w->toggleIsolatedTrack(1);
            check(w->isolatedTracks().size() == 2 && w->isolatedTrack() == -1,
                  QStringLiteral("多选隔离 2 条航迹生效"));
            afterFrames([=]() {
                check(layer->visibleTrackCount() == 2,
                      QStringLiteral("多选隔离渲染可见航迹数=%1（期望 2）").arg(layer->visibleTrackCount()));
                w->zoomToTrack(0);
                double camLon = 0, camLat = 0, camAlt = 0;
                g->cameraView(&camLon, &camLat, &camAlt);
                check(camAlt > 0.0 && camAlt < 4000.0,
                      QStringLiteral("缩放至航迹相机视高=%1 km").arg(camAlt, 0, 'f', 1));

                // 4. Phase 1: 回放尾迹时长 + 逐点步进 + A-B 循环
                rp->setTrailSeconds(60.0);
                check(qFuzzyCompare(rp->trailSeconds(), 60.0), QStringLiteral("尾迹时长设置 60s"));
                rp->seekTime(rp->start());
                const qint64 t0 = rp->current();
                w->stepReplay(+1);
                const qint64 t1 = rp->current();
                check(t1 > t0, QStringLiteral("单步前进：%1 -> %2").arg(t0).arg(t1));
                w->stepReplay(-1);
                check(rp->current() == t0, QStringLiteral("单步后退还原至 %1").arg(rp->current()));
                const qint64 loopA = rp->start() + 30000;
                const qint64 loopB = rp->start() + 90000;
                rp->setLoopRange(true, loopA, loopB);
                rp->seekTime(loopB - 1000);
                rp->setSpeed(1.0);
                rp->advance(2500);
                check(rp->isActive() && rp->current() >= loopA && rp->current() < loopB,
                      QStringLiteral("A-B 循环越界回卷至区间内：%1 in [%2,%3]").arg(rp->current()).arg(loopA).arg(loopB));
                rp->clearLoop();
                rp->setTrailSeconds(0.0);

                // 5. Phase 1: 点迹表双击定位地图 + 准星 + 回放跳转
                QDialog *dlg = w->showTrackPoints(0);
                TrackPointDialog *tpd = qobject_cast<TrackPointDialog *>(dlg);
                check(tpd != nullptr && tpd->rowCount() > 0, QStringLiteral("打开点迹数据表"));
                if (tpd && tpd->rowCount() > 2) {
                    tpd->activateRow(2);
                    check(g->hasFocusPoint(), QStringLiteral("点迹表双击行设置地图聚焦准星"));
                    check(rp->isActive(), QStringLiteral("点迹表双击行同步回放时刻"));
                    tpd->close();
                }

                // 6. Phase 1: 点迹三维窗口可选「同步主时钟」
                w->isolateTrack(-1);
                w->setTrackColorMode(TrackLayer::TrackColorMode::ByFile);
                QString layoutRep;
                check(sb->checkLayout(&layoutRep),
                      QStringLiteral("状态栏布局校验：%1").arg(layoutRep.isEmpty() ? QStringLiteral("OK") : layoutRep));

                QDir dir(detDir);
                QStringList detFiles = dir.entryList(QStringList() << QStringLiteral("detPoint_*.mat"),
                                                     QDir::Files, QDir::Name);
                for (QString &f : detFiles)
                    f = dir.filePath(f);
                if (detFiles.isEmpty()) {
                    check(false, QStringLiteral("未找到 DetPoint 文件：%1").arg(detDir));
                    finish();
                    return;
                }
                w->showPoint3dWindow();
                Point3dWindow *pwin = w->point3dWindows().isEmpty() ? nullptr : w->point3dWindows().last();
                check(pwin != nullptr && !pwin->isSyncMasterClock(),
                      QStringLiteral("新建点迹三维窗口默认关闭主时钟同步"));
                if (!pwin) {
                    finish();
                    return;
                }
                // 屏蔽加载完成时的 dataChanged，单独验证打开诊断面板的同步入口。
                const bool signalsBlocked = pwin->blockSignals(true);
                pwin->loadDetectionFiles(detFiles);
                auto pollLoad = std::make_shared<QTimer>();
                pollLoad->setInterval(100);
                QObject::connect(pollLoad.get(), &QTimer::timeout, w, [=]() {
                    if (pwin->isLoading())
                        return;
                    pollLoad->stop();
                    pwin->blockSignals(signalsBlocked);
                    check(pwin->frameCount() > 5,
                          QStringLiteral("点迹窗口加载完成：%1 帧").arg(pwin->frameCount()));
                    DiagnosticsPanel *dp = w->diagnosticsPanel();
                    check(dp != nullptr, QStringLiteral("Phase 4 诊断面板已创建"));
                    if (!dp) {
                        pwin->close();
                        finish();
                        return;
                    }
                    const int beforeOpen = dp->refreshCount();
                    check(beforeOpen == 0, QStringLiteral("Phase 4 首次打开前诊断次数为 0"));
                    QElapsedTimer openTimer;
                    openTimer.start();
                    w->activatePanel(PanelId::Diagnostics);
                    QCoreApplication::processEvents();
                    check(dp->detFrameCount() == pwin->frameCount() && dp->detFrameCount() > 0,
                          QStringLiteral("打开诊断面板主动同步点迹：诊断 %1 帧，点迹窗口 %2 帧")
                              .arg(dp->detFrameCount()).arg(pwin->frameCount()));
                    const int afterOpen = dp->refreshCount();
                    check(dp->isVisible() && afterOpen == beforeOpen + 1,
                          QStringLiteral("Phase 4 首次打开只刷新一次（%1 → %2，耗时 %3 ms）")
                              .arg(beforeOpen).arg(afterOpen).arg(openTimer.elapsed()));
                    w->closeSidebar();
                    w->activatePanel(PanelId::Diagnostics);
                    QCoreApplication::processEvents();
                    check(dp->refreshCount() == afterOpen,
                          QStringLiteral("数据源和内容版本未变，重开诊断沿用结果"));

                    RadarSiteStore *rs = w->radarSites();
                    const bool ppiVisible = rs->ppiVisible();
                    rs->setPpiVisible(!ppiVisible); // 排队后立即收起，回调也须检查可见性
                    w->closeSidebar();
                    emit pwin->dataChanged();
                    rs->setPpiVisible(ppiVisible);
                    QCoreApplication::processEvents();
                    check(!dp->isVisible() && dp->refreshCount() == afterOpen,
                          QStringLiteral("Phase 4 隐藏面板期间切换 PPI 和变更点迹均不刷新"));

                    // 未勾选同步时，主地图跳转不应改变点迹窗口当前帧
                    pwin->seekToFrame(0);
                    const qint64 midTime = pwin->dataset()->frames.at(pwin->frameCount() / 2).timeMs;
                    rp->seekTime(midTime);
                    check(pwin->currentFrame() == 0,
                          QStringLiteral("关闭同步时主地图跳转不影响点迹窗口帧=%1").arg(pwin->currentFrame()));
                    // 开启同步后，主地图跳转应驱动点迹窗口切到对应帧
                    pwin->setSyncMasterClock(true);
                    rp->seekTime(midTime);
                    check(pwin->currentFrame() == pwin->frameCount() / 2,
                          QStringLiteral("开启同步后点迹窗口同步到帧=%1（期望 %2）")
                              .arg(pwin->currentFrame()).arg(pwin->frameCount() / 2));
                    // 反向：点迹窗口手动切帧同步主地图
                    const int targetF = qMin(pwin->frameCount() - 1, pwin->frameCount() / 2 + 3);
                    pwin->seekToFrame(targetF);
                    check(rp->current() == pwin->dataset()->frames.at(targetF).timeMs,
                          QStringLiteral("点迹窗口手动切帧反向驱动主地图时钟"));
                    // 保留点迹窗口以便 Phase 4 诊断面板联动 60 帧 DetPoint，先关闭主时钟同步避免干扰 Phase 2/3
                    pwin->setSyncMasterClock(false);

                    // 7. Phase 2: 滤波残差与两航迹定量误差对比
                    const Track &tr0 = store->tracks().at(0);
                    const QVector<trackanalysis::FilterResidualPoint> res = trackanalysis::computeFilterResiduals(tr0);
                    check(!res.isEmpty() && res.first().hasPred && std::isfinite(res.first().predGeoErrKm),
                          QStringLiteral("Phase 2 滤波残差计算：航迹 %1 得 %2 帧新息（首帧水平误差 %3 km）")
                              .arg(tr0.id).arg(res.size())
                              .arg(res.isEmpty() ? -1.0 : res.first().predGeoErrKm, 0, 'f', 3));

                    const trackanalysis::TrackCompareResult cmpSP =
                        trackanalysis::compareTracks(tr0.points, tr0.predPoints, 30000);
                    check(cmpSP.timeOverlapped && cmpSP.geoDistKm.valid() && cmpSP.samples.size() > 5,
                          QStringLiteral("Phase 2 同航迹平滑 vs 预测对比：N=%1 RMSE=%2 km Max=%3 km")
                              .arg(cmpSP.samples.size())
                              .arg(cmpSP.geoDistKm.rmse, 0, 'f', 3)
                              .arg(cmpSP.geoDistKm.maxAbs, 0, 'f', 3));

                    // 无重叠时间窗安全处理
                    QVector<TrackPoint> shifted = tr0.points;
                    for (TrackPoint &pt : shifted)
                        pt.t += 86400LL * 1000LL * 30LL;
                    const trackanalysis::TrackCompareResult cmpNone = trackanalysis::compareTracks(tr0.points, shifted, 30000);
                    check(!cmpNone.timeOverlapped && cmpNone.samples.isEmpty(),
                          QStringLiteral("Phase 2 非重叠时间窗安全返回空对比"));

                    // 开启滤波叠加对比并渲染验证
                    w->isolateTrack(0);
                    w->zoomToTrack(0);
                    rp->stop();
                    w->setFilterOverlayEnabled(true);
                    TrackAnalysisWindow *awin = w->showTrackAnalysis(0, 0);
                    check(awin != nullptr && awin->seriesChartCount() >= 4,
                          QStringLiteral("Phase 2 打开时序分析窗口并生成 %1 张曲线图")
                              .arg(awin ? awin->seriesChartCount() : 0));
                    if (awin) {
                        auto checkTrackCombos = [&](int index) {
                            for (const QString &name : {QStringLiteral("analysisTrack"), QStringLiteral("compareTrackA"),
                                                        QStringLiteral("compareTrackB")}) {
                                const QComboBox *combo = awin->findChild<QComboBox *>(name);
                                check(combo && combo->count() == store->size() &&
                                          combo->currentData().toString() == store->tracks().at(index).key(),
                                      QStringLiteral("Phase 2 %1 列出全部 %2 条航迹并选中请求的航迹 %3")
                                          .arg(name).arg(store->size()).arg(index));
                            }
                        };
                        check(awin->trackComboRefreshCount() == 1, QStringLiteral("Phase 2 首开仅填充一次航迹列表"));
                        checkTrackCombos(0);
                        const auto charts = awin->findChildren<TimeSeriesChart *>();
                        const int visibleCharts = awin->seriesChartCount();
                        QCheckBox *residuals = awin->findChild<QCheckBox *>(QStringLiteral("analysisResiduals"));
                        const auto seriesCharts = residuals ? residuals->parentWidget()->findChildren<TimeSeriesChart *>()
                                                            : QList<TimeSeriesChart *>();
                        if (!seriesCharts.isEmpty()) {
                            QVector<QPair<double, double>> fullRanges;
                            for (TimeSeriesChart *chart : seriesCharts)
                                fullRanges.append(qMakePair(chart->viewMinX(), chart->viewMaxX()));
                            const double lo = tr0.minTime() + 1000, hi = lo + 2000;
                            seriesCharts.first()->setXRange(lo, hi, true);
                            residuals->setChecked(false);
                            check(awin->seriesChartCount() < visibleCharts, QStringLiteral("Phase 2 取消显示新息隐藏残差图"));
                            residuals->setChecked(true);
                            bool linked = true;
                            for (TimeSeriesChart *chart : seriesCharts)
                                linked = linked && (chart->isHidden() || (chart->viewMinX() == lo && chart->viewMaxX() == hi));
                            check(linked, QStringLiteral("Phase 2 显式缩放后隐藏再显示残差，组内各图保持相同时间范围"));
                            residuals->setChecked(false);
                            QMouseEvent reset(QEvent::MouseButtonDblClick, QPointF(50, 50), Qt::LeftButton,
                                              Qt::LeftButton, Qt::NoModifier);
                            QCoreApplication::sendEvent(seriesCharts.first(), &reset);
                            residuals->setChecked(true);
                            bool autoRange = true;
                            for (int i = 0; i < seriesCharts.size(); ++i)
                                autoRange = autoRange && fullRanges[i] == qMakePair(seriesCharts[i]->viewMinX(),
                                                                                   seriesCharts[i]->viewMaxX());
                            check(autoRange, QStringLiteral("Phase 2 双击复位后各图按可见序列恢复完整范围"));
                        }
                        check(residuals && awin->seriesChartCount() == visibleCharts &&
                                  awin->findChildren<TimeSeriesChart *>() == charts,
                              QStringLiteral("Phase 2 恢复显示项时复用原图表控件"));
                        const auto samples = awin->lastCompareResult().samples;
                        w->showTrackAnalysis(0, 1);
                        check(!samples.isEmpty() && samples.isSharedWith(awin->lastCompareResult().samples),
                              QStringLiteral("Phase 2 同航迹切页复用误差对比结果"));
                        const int residualBuilds = awin->residualBuildCount();
                        if (residuals)
                            residuals->setChecked(false);
                        w->showTrackAnalysis(1, 0);
                        check(residualBuilds > 0 && awin->residualBuildCount() == residualBuilds,
                              QStringLiteral("Phase 2 关闭残差时切换航迹跳过残差计算"));
                        check(awin->trackComboRefreshCount() == 1, QStringLiteral("Phase 2 切换航迹复用列表"));
                        checkTrackCombos(1);
                        awin->openForTrack(0, 1);
                        if (residuals) {
                            residuals->setChecked(true);
                            check(awin->residualBuildCount() == residualBuilds + 1,
                                  QStringLiteral("Phase 2 首次打开残差时只补算一次"));
                            residuals->setChecked(false);
                            residuals->setChecked(true);
                            check(awin->residualBuildCount() == residualBuilds + 1,
                                  QStringLiteral("Phase 2 再次打开残差复用缓存"));
                        }
                        check(awin->lastCompareResult().samples.size() > 0,
                              QStringLiteral("Phase 2 误差对比页生成配对样本 %1 条")
                                  .arg(awin->lastCompareResult().samples.size()));
                        QTemporaryFile tf;
                        tf.open();
                        const QString csvPath = tf.fileName() + QStringLiteral(".csv");
                        tf.close();
                        QString csvErr;
                        const bool expOk = awin->exportLastCompareCsv(csvPath, &csvErr);
                        check(expOk && QFileInfo(csvPath).size() > 100,
                              QStringLiteral("Phase 2 导出对比 CSV 成功（%1 字节）").arg(QFileInfo(csvPath).size()));
                        QFile::remove(csvPath);
                    }
                    afterFrames([=]() {
                        check(g->filterOverlayItemsDrawn() > 0,
                              QStringLiteral("Phase 2 地图同屏滤波叠加绘制图元=%1").arg(g->filterOverlayItemsDrawn()));
                        check(g->compareLinksDrawn() > 0,
                              QStringLiteral("Phase 2 地图误差对比连线绘制=%1").arg(g->compareLinksDrawn()));
                        if (awin)
                            awin->close();
                        w->setFilterOverlayEnabled(false);
                        w->isolateTrack(-1);

                        // 8. Phase 3: sysPara 自动提取双基地站址/探测扇区 + PPI 网格绘制 + 持久化 + 状态栏相对极坐标
                        RadarSiteStore *rs = w->radarSites();
                        check(rs != nullptr && rs->sites().size() == 1,
                              QStringLiteral("Phase 3 导入 MAT 自动注册雷达站点（count=%1）")
                                  .arg(rs ? rs->sites().size() : 0));
                        const RadarSite *active = rs ? rs->activeSite() : nullptr;
                        check(active != nullptr && active->hasTx && active->hasRx && active->hasSector,
                              QStringLiteral("Phase 3 站点包含双基地 Tx/Rx 与探测扇区"));
                        if (active) {
                            check(std::fabs(active->txLat - 35.28) < 0.01 && std::fabs(active->txLon - 113.93) < 0.01,
                                  QStringLiteral("Phase 3 Tx 坐标 (%1, %2)").arg(active->txLat, 0, 'f', 4).arg(active->txLon, 0, 'f', 4));
                            check(std::fabs(active->rxLat - 33.0108) < 0.01 && std::fabs(active->rxLon - 112.6503) < 0.01,
                                  QStringLiteral("Phase 3 Rx 坐标 (%1, %2)").arg(active->rxLat, 0, 'f', 4).arg(active->rxLon, 0, 'f', 4));
                            check(std::fabs(active->minRangeKm - 2201.25) < 1.0 && std::fabs(active->maxRangeKm - 4200.0) < 1.0,
                                  QStringLiteral("Phase 3 探测距离门 %1 ~ %2 km")
                                      .arg(active->minRangeKm, 0, 'f', 2).arg(active->maxRangeKm, 0, 'f', 1));
                            check(std::fabs(active->startAzDeg - 83.6) < 0.2 && std::fabs(active->endAzDeg - 113.6) < 0.2
                                      && std::fabs(active->beamDirDeg - 113.0) < 0.2,
                                  QStringLiteral("Phase 3 方位扇区 %1°~%2° beamDir=%3°")
                                      .arg(active->startAzDeg, 0, 'f', 1).arg(active->endAzDeg, 0, 'f', 1)
                                      .arg(active->beamDirDeg, 0, 'f', 1));
                            // 持久化往返验证
                            RadarSiteStore reloaded;
                            reloaded.load();
                            check(reloaded.sites().size() == 1 && reloaded.activeSite() != nullptr,
                                  QStringLiteral("Phase 3 RadarSiteStore 持久化与恢复一致"));
                        }
                        // 切视角对准探测扇区，验证 PPI 网格与状态栏布局
                        g->lookAt(125.0, 31.0, 5000.0);
                        afterFrames([=]() {
                            check(g->radarPpiPrimitivesDrawn() > 5,
                                  QStringLiteral("Phase 3 地图绘制 PPI 网格/站址图元=%1").arg(g->radarPpiPrimitivesDrawn()));
                            QString layoutRep2;
                            check(sb->checkLayout(&layoutRep2),
                                  QStringLiteral("Phase 3 启用极坐标状态栏后布局校验：%1")
                                      .arg(layoutRep2.isEmpty() ? QStringLiteral("OK") : layoutRep2));

                            // 9. Phase 4: 航迹诊断面板 + 虚假航迹/消失断航双引擎自检
                            const trackdiag::TrackDiagBundle &bundle = w->diagBundle();
                            int metaWithQuality = 0;
                            int metaWithAssc = 0;
                            int metaWithGate = 0;
                            int metaWithLife = 0;
                            for (auto it = bundle.metas.constBegin(); it != bundle.metas.constEnd(); ++it) {
                                const trackdiag::TrackDiagMeta &m = it.value();
                                if (m.valid && std::isfinite(m.quality) && m.quality >= 0.0 && m.quality <= 1.0)
                                    ++metaWithQuality;
                                if (!m.asscFlags.isEmpty())
                                    ++metaWithAssc;
                                if (m.gate.valid)
                                    ++metaWithGate;
                                if (!m.life.isEmpty())
                                    ++metaWithLife;
                            }
                            check(bundle.metas.size() == 84
                                      && metaWithQuality == 84
                                      && metaWithAssc == 84
                                      && metaWithGate == 84
                                      && metaWithLife > 0,
                                  QStringLiteral("Phase 4 自动解析 TrackDiagBundle 元数据：共 %1 条（Quality=%2 asscFlags=%3 gate=%4 lifeList=%5）")
                                      .arg(bundle.metas.size()).arg(metaWithQuality).arg(metaWithAssc)
                                      .arg(metaWithGate).arg(metaWithLife));
                            check(bundle.tempPoints.size() == 1857,
                                  QStringLiteral("Phase 4 自动解析 tempTrackList=%1 条（期望 1857）")
                                      .arg(bundle.tempPoints.size()));

                            // 9a. 虚假航迹引擎：84 条降序评分 + 沙盒门限与 TrackLayer mutedTracks 同步
                            trackdiag::FalseTrackConfig fcfg;
                            const QVector<trackdiag::FalseTrackItem> falseItems =
                                trackdiag::evaluateFalseTracks(*store, bundle, fcfg);
                            bool scoreDesc = true;
                            for (int i = 1; i < falseItems.size(); ++i) {
                                if (falseItems.at(i - 1).suspicionScore + 1e-6 < falseItems.at(i).suspicionScore) {
                                    scoreDesc = false;
                                    break;
                                }
                            }
                            check(falseItems.size() == 84 && scoreDesc,
                                  QStringLiteral("Phase 4 evaluateFalseTracks 产出 %1 条且按疑点分降序（最高=%2 最低=%3）")
                                      .arg(falseItems.size())
                                      .arg(falseItems.isEmpty() ? 0.0 : falseItems.first().suspicionScore, 0, 'f', 1)
                                      .arg(falseItems.isEmpty() ? 0.0 : falseItems.last().suspicionScore, 0, 'f', 1));

                            w->activatePanel(PanelId::Diagnostics);
                            emit pwin->dataChanged();
                            QCoreApplication::processEvents();
                            check(dp->isVisible() && dp->refreshCount() == afterOpen + 1,
                                  QStringLiteral("Phase 4 重开面板合并同轮多次失效，只刷新一次"));
                            dp->setCurrentTab(0);
                            check(dp->currentTab() == 0 && dp->falseTrackCount() == 84,
                                  QStringLiteral("Phase 4 诊断面板 Tab 1 虚假航迹列表=%1 条").arg(dp->falseTrackCount()));
                            dp->setSandboxMinQuality(0.5);
                            QCoreApplication::processEvents();
                            const int filteredCnt = dp->filteredFalseCount();
                            const int mutedCnt = layer->mutedTracks().size();
                            check(filteredCnt > 0 && mutedCnt == filteredCnt,
                                  QStringLiteral("Phase 4 调整沙盒 minQuality=0.5：拟滤除=%1 条，TrackLayer mutedTracks=%2 条")
                                      .arg(filteredCnt).arg(mutedCnt));
                            dp->selectFalseRow(0);

                            // 9b. 消失/断航引擎：断航 + 波门尸检 + 断批重起 + 漏批挖掘 + 四级漏斗
                            const Point3dDataset *detDs = pwin->dataset();
                            check(detDs != nullptr && detDs->frames.size() == 60,
                                  QStringLiteral("Phase 4 诊断联动 DetPoint 帧数=%1（期望 60）")
                                      .arg(detDs ? detDs->frames.size() : 0));

                            const QVector<trackdiag::BrokenTrackItem> broken =
                                trackdiag::findBrokenTracks(*store, bundle, active);
                            check(!broken.isEmpty(),
                                  QStringLiteral("Phase 4 findBrokenTracks 检出异常断航=%1 条").arg(broken.size()));

                            bool gateValid = false;
                            bool hasVerdict = false;
                            int autopsyIdx = 0;
                            trackdiag::GateAutopsyResult sampleAutopsy;
                            for (int bi = 0; bi < qMin(broken.size(), 15); ++bi) {
                                const trackdiag::GateAutopsyResult ar =
                                    trackdiag::runGateAutopsy(broken.at(bi).trackIndex, *store, bundle, detDs);
                                bool curGate = false;
                                bool curCand = false;
                                for (const trackdiag::GateAutopsyFrame &fr : ar.frames) {
                                    if (fr.gateR > 0.0f && fr.gateAz > 0.0f)
                                        curGate = true;
                                    for (const trackdiag::GateCandidate &c : fr.candidates) {
                                        if (!c.verdict.isEmpty())
                                            curCand = true;
                                    }
                                }
                                if (bi == 0) {
                                    sampleAutopsy = ar;
                                    autopsyIdx = bi;
                                }
                                if (curGate && curCand) {
                                    sampleAutopsy = ar;
                                    autopsyIdx = bi;
                                    gateValid = true;
                                    hasVerdict = true;
                                    break;
                                }
                                if (curGate)
                                    gateValid = true;
                            }
                            check(!sampleAutopsy.frames.isEmpty() && !sampleAutopsy.primaryCause.isEmpty()
                                      && gateValid && hasVerdict,
                                  QStringLiteral("Phase 4 runGateAutopsy 有效波门与候选点判定：frames=%1 cause=%2")
                                      .arg(sampleAutopsy.frames.size()).arg(sampleAutopsy.primaryCause));

                            const QVector<trackdiag::TrackFragmentPair> frags = trackdiag::findFragmentPairs(*store);
                            check(!frags.isEmpty(),
                                  QStringLiteral("Phase 4 findFragmentPairs 检出断批重起=%1 对").arg(frags.size()));

                            const QVector<trackdiag::OrphanDetCluster> orphans =
                                detDs ? trackdiag::findOrphanDetClusters(*detDs, *store, bundle)
                                      : QVector<trackdiag::OrphanDetCluster>();
                            check(!orphans.isEmpty(),
                                  QStringLiteral("Phase 4 findOrphanDetClusters 检出未关联漏批链=%1 条").arg(orphans.size()));

                            const QVector<trackdiag::FunnelFrameStat> funnel =
                                trackdiag::traceTrackFunnel(store->tracks().at(0), *store, bundle, detDs);
                            int funnelHits = 0;
                            for (const trackdiag::FunnelFrameStat &fs : funnel) {
                                if (fs.l1DetCount > 0 || fs.l2TempCount > 0 || fs.l3AsscCount > 0 || fs.l4SmoothCount > 0)
                                    ++funnelHits;
                            }
                            check(!funnel.isEmpty() && funnelHits > 0,
                                  QStringLiteral("Phase 4 traceTrackFunnel 输出 %1 帧（有效命中 %2 帧）")
                                      .arg(funnel.size()).arg(funnelHits));

                            // 9c. 切换 Tab 2 与三子视图，选中异常行触发地图诊断叠加绘制
                            dp->setCurrentTab(1);
                            check(dp->currentTab() == 1
                                      && dp->brokenTrackCount() > 0
                                      && dp->fragmentPairCount() > 0
                                      && dp->orphanClusterCount() > 0,
                                  QStringLiteral("Phase 4 诊断面板 Tab 2 统计：断航=%1 配对=%2 漏批链=%3")
                                      .arg(dp->brokenTrackCount())
                                      .arg(dp->fragmentPairCount())
                                      .arg(dp->orphanClusterCount()));

                            dp->setDisappearSubView(0);
                            dp->selectBrokenRow(autopsyIdx);
                            check(!dp->lastGateAutopsy().frames.isEmpty(),
                                  QStringLiteral("Phase 4 选中异常断航行触发波门尸检（%1 帧）")
                                      .arg(dp->lastGateAutopsy().frames.size()));
                            if (autopsyIdx >= 0 && autopsyIdx < broken.size())
                                g->lookAt(broken.at(autopsyIdx).endLon, broken.at(autopsyIdx).endLat, 500.0);

                            afterFrames([=]() {
                                const int gateDrawn = g->diagnosticsItemsDrawn();
                                check(gateDrawn > 0,
                                      QStringLiteral("Phase 4 地图波门尸检叠加绘制图元=%1").arg(gateDrawn));

                                // 断批重起子视图：先清除波门叠加再选中首对，独立验证双选隔离与桥接虚线绘制
                                g->clearDiagnosticsOverlay();
                                dp->setDisappearSubView(1);
                                dp->selectFragmentRow(0);
                                afterFrames([=]() {
                                    const int fragDrawn = g->diagnosticsItemsDrawn();
                                    check(fragDrawn > 0 && w->isolatedTracks().size() == 2,
                                          QStringLiteral("Phase 4 断批重起叠加绘制图元=%1，双选隔离=%2 条")
                                              .arg(fragDrawn).arg(w->isolatedTracks().size()));

                                    // 漏批挖掘 & 四级漏斗子视图：先清除桥接叠加再选中漏批链与漏斗航迹
                                    g->clearDiagnosticsOverlay();
                                    dp->setDisappearSubView(2);
                                    dp->selectOrphanRow(0);
                                    dp->selectFunnelTrack(0);
                                    check(dp->funnelFrameCount() > 0,
                                          QStringLiteral("Phase 4 面板四级漏斗表=%1 帧").arg(dp->funnelFrameCount()));
                                    afterFrames([=]() {
                                        const int orphanDrawn = g->diagnosticsItemsDrawn();
                                        check(orphanDrawn > 0,
                                              QStringLiteral("Phase 4 漏批点迹链叠加绘制图元=%1").arg(orphanDrawn));

                                        const int beforeContinuity = dp->refreshCount();
                                        Point3dAdvancedPanel *advanced = pwin->findChild<Point3dAdvancedPanel *>();
                                        ContinuityConfig cfg = advanced->continuityConfig();
                                        cfg.rangeScale = 30.0;
                                        cfg.dopplerScale = 3.0;
                                        cfg.azimuthScale = 2.0;
                                        emit advanced->continuityConfigChanged(cfg);
                                        QElapsedTimer scoringTime;
                                        scoringTime.start();
                                        while (pwin->isRecomputingContinuity() && scoringTime.elapsed() < 60000)
                                            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                                        check(!pwin->isRecomputingContinuity(), QStringLiteral("连续性后台重算完成"));
                                        QCoreApplication::processEvents();
                                        const auto expected = trackdiag::findOrphanDetClusters(*pwin->dataset(), *store, w->diagBundle());
                                        bool same = dp->orphanClusterCount() == expected.size();
                                        for (int i = 0; same && i < expected.size(); ++i)
                                            same = dp->orphanClusters().at(i).framePointIndices == expected.at(i).framePointIndices;
                                        check(dp->refreshCount() == beforeContinuity + 1 && same,
                                              QStringLiteral("连续性重算刷新一次，漏批链与新数据一致（%1 条）").arg(expected.size()));

                                        g->grab(); // 连同子控件中的地图叠加层一起重绘
                                        check(g->diagnosticsItemsDrawn() == 0,
                                              QStringLiteral("连续性重算后地图自动清除旧漏批链（%1 个图元）")
                                                  .arg(g->diagnosticsItemsDrawn()));
                                        g->clearDiagnosticsOverlay();
                                        w->isolateTrack(-1);
                                        w->closeSidebar();
                                        auto mutedKeys = [store, layer]() {
                                            QSet<QString> keys;
                                            for (int i : layer->mutedTracks()) {
                                                if (i >= 0 && i < store->size())
                                                    keys.insert(store->tracks().at(i).key());
                                            }
                                            return keys;
                                        };
                                        const QSet<QString> beforeDelete = mutedKeys();
                                        const int beforeChanges = dp->refreshCount();
                                        QString unrelated;
                                        for (const Track &tr : store->tracks()) {
                                            if (!beforeDelete.contains(tr.key())) {
                                                unrelated = tr.key();
                                                break;
                                            }
                                        }
                                        w->manageState()->softDelete(QStringList() << unrelated, QStringLiteral("诊断自检"));
                                        check(!unrelated.isEmpty() && store->indexOf(unrelated) < 0
                                                  && !beforeDelete.isEmpty() && mutedKeys() == beforeDelete,
                                              QStringLiteral("隐藏期间删除非灰显航迹，原 %1 条灰显键保持一致").arg(beforeDelete.size()));
                                        auto grayImport = std::make_shared<QMetaObject::Connection>();
                                        *grayImport = QObject::connect(w, &MainWindow::importFinished, w, [=](bool imported, const QString &) {
                                            QObject::disconnect(*grayImport);
                                            trackdiag::FalseTrackConfig applied;
                                            applied.minQuality = 0.5;
                                            QSet<QString> expectedKeys;
                                            for (const auto &it : trackdiag::evaluateFalseTracks(*store, w->diagBundle(), applied))
                                                if (it.filteredOut)
                                                    expectedKeys.insert(it.trackKey);
                                            check(imported && expectedKeys.size() > beforeDelete.size() && mutedKeys() == expectedKeys
                                                      && dp->refreshCount() == beforeChanges,
                                                  QStringLiteral("隐藏期间导入航迹，灰显补齐为 %1 条且未刷新诊断表").arg(expectedKeys.size()));
                                            auto thresholds = [dp]() {
                                                QVector<double> values;
                                                for (const auto *spin : dp->findChildren<QAbstractSpinBox *>(QStringLiteral("diagSpin")))
                                                    values.append(spin->property("value").toDouble());
                                                return values;
                                            };
                                            const auto oldThresholds = thresholds();
                                            const auto *mute = dp->findChild<QCheckBox *>(QStringLiteral("diagCheck"));
                                            const bool wasEnabled = mute && mute->isChecked() && !layer->mutedTracks().isEmpty();
                                            w->resetAllFilters();
                                            check(wasEnabled && !mute->isChecked() && layer->mutedTracks().isEmpty()
                                                      && oldThresholds.contains(0.5) && thresholds() == oldThresholds,
                                                  QStringLiteral("重置所有筛选关闭沙盒灰显，地图灰显为空并保留全部门限"));
                                            QString unmutedKey;
                                            for (const Track &tr : store->tracks()) {
                                                if (!expectedKeys.contains(tr.key())) {
                                                    unmutedKey = tr.key();
                                                    break;
                                                }
                                            }
                                            w->manageState()->softDelete(QStringList() << unmutedKey, QStringLiteral("重置后删除"));
                                            QCoreApplication::processEvents();
                                            check(!unmutedKey.isEmpty() && store->indexOf(unmutedKey) < 0
                                                      && layer->mutedTracks().isEmpty() && mute && !mute->isChecked(),
                                                  QStringLiteral("重置后删除无关航迹，旧灰显保持关闭"));
                                            pwin->close();
                                            check(g->glErrorCount() == 0,
                                                  QStringLiteral("全程 OpenGL 错误数=%1").arg(g->glErrorCount()));
                                            testStaticGroups();
                                        });
                                        w->importFile(TrackSource::Radar, mat, QStringLiteral("灰显回归"));
                                    });
                                });
                            });
                        });
                    });
                });
                pollLoad->start();
            });
        });
    });
    w->importFile(TrackSource::Radar, mat);
}

} // namespace selftest
