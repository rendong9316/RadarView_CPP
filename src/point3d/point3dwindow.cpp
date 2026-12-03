#include "point3dwindow.h"

#include "apppaths.h"
#include "point3dadvancedpanel.h"
#include "point3dcanvas.h"
#include "point3dimportjob.h"
#include "point3dparsers.h"
#include "point3dsidepanel.h"
#include "theme.h"
#include "trackdb.h"
#include "trackpicker.h"

#include <QAction>
#include <QAtomicInt>
#include <QActionGroup>
#include <QApplication>
#include <QCloseEvent>
#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QSet>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <cmath>
#include <functional>
#include <limits>

namespace {

QVariant setting(const char *key, const QVariant &def)
{
    return app::settings().value(QString::fromLatin1(key), def);
}

QString toolbarQss()
{
    return ui::menuBarQss() + ui::scrollbarQss() + ui::segmentedQss() + QStringLiteral(
        // 顶部导航栏：与主窗口标题栏/菜单栏完全一致
        "QWidget#point3dNavBar { background: var(--titlebar-bg);"
        " border-bottom: 1px solid var(--titlebar-border); }"
        "QMenuBar#point3dMenuBar { background: transparent; border: none; }"
        // 左侧侧栏：与主窗口 SidePanel 统一
        "QStackedWidget#point3dSideStack { background: var(--sidebar-bg);"
        " border-right: 1px solid var(--sidebar-border); }"
        "QSplitter::handle { background: transparent; }"
        "QSplitter::handle:hover { background: var(--accent-primary); }"
        "QScrollArea#point3dSide, QScrollArea#point3dAdvanced { background: var(--sidebar-bg);"
        " border: none; }"
        "QWidget#point3dSidePage, QWidget#point3dAdvancedPage { background: var(--sidebar-bg); }"
        "QGroupBox { color: var(--text-primary); border: 1px solid var(--border-secondary);"
        " border-radius: 4px; margin-top: 12px; padding-top: 4px;"
        " font-family: %1; font-size: 11px; font-weight: 600; }"
        "QGroupBox::title { subcontrol-origin: margin; left: 8px; padding: 0 4px;"
        " color: var(--text-secondary); }"
        // 底部状态栏：与主窗口 AppStatusBar 统一
        "QWidget#point3dStatus { background: var(--statusbar-bg);"
        " border-top: 1px solid var(--statusbar-border); }"
        "QWidget#point3dStatus QLabel { color: var(--statusbar-fg); }"
        "QLabel { color: var(--text-secondary); background: transparent; font-family: %1; font-size: 11px; }"
        "QCheckBox { color: var(--text-secondary); background: transparent; font-family: %1; font-size: 11px; }"
        "QPushButton { color: var(--button-fg); background: var(--button-bg);"
        " border: 1px solid var(--border-primary); border-radius: 4px; padding: 4px 10px;"
        " font-family: %1; font-size: 11px; }"
        "QPushButton:hover { background: var(--button-hover); color: var(--text-primary); }"
        "QPushButton:checked { background: var(--accent-primary); color: var(--accent-fg);"
        " border-color: var(--accent-primary); font-weight: 600; }"
        "QPushButton:disabled { color: var(--text-muted); border-color: var(--border-secondary); }"
        "QWidget#point3dNavBar QPushButton { background: transparent; border-color: transparent;"
        " color: var(--titlebar-fg); padding: 3px 10px; font-size: 12px; }"
        "QWidget#point3dNavBar QPushButton:hover { background: var(--button-hover); color: var(--text-primary); }"
        "QWidget#point3dNavBar QPushButton:checked { background: var(--accent-primary); color: var(--accent-fg);"
        " border-color: var(--accent-primary); }"
        "QPushButton#point3dBackAllBtn { background: var(--accent-primary); color: var(--accent-fg);"
        " border: 1px solid var(--accent-primary); border-radius: 4px; padding: 3px 10px;"
        " font-size: 11px; font-weight: 600; }"
        "QPushButton#point3dBackAllBtn:hover { background: var(--accent-hover); border-color: var(--accent-hover); }"
        "QListWidget#point3dTrackList { background: var(--bg-primary); color: var(--text-primary);"
        " border: 1px solid var(--border-primary); border-radius: 4px; outline: none;"
        " font-family: %1; font-size: 11px; }"
        "QListWidget#point3dTrackList::item { padding: 3px 4px; border-radius: 3px; }"
        "QListWidget#point3dTrackList::item:hover { background: var(--bg-hover); }"
        "QListWidget#point3dTrackList::item:selected { background: var(--accent-subtle); color: var(--text-primary); }"
        "QLabel#point3dTrackSummary { color: var(--text-tertiary); font-size: 10px; }"
        "QLineEdit, QComboBox, QSpinBox, QDoubleSpinBox { color: var(--input-fg); background: var(--input-bg);"
        " border: 1px solid var(--input-border); border-radius: 4px; padding: 3px 6px;"
        " font-family: %1; font-size: 11px; }"
        "QLineEdit:focus, QComboBox:focus, QSpinBox:focus, QDoubleSpinBox:focus { border-color: var(--accent-primary); }"
        "QSlider::groove:horizontal { height: 4px; background: var(--bg-tertiary);"
        " border-radius: 2px; }"
        "QSlider::sub-page:horizontal { background: var(--accent-primary); border-radius: 2px; }"
        "QSlider::handle:horizontal { width: 12px; height: 12px; margin: -4px 0;"
        " border-radius: 6px; background: var(--accent-primary); }"
        "QComboBox QAbstractItemView { background: var(--dropdown-bg); color: var(--dropdown-fg);"
        " border: 1px solid var(--border-primary); selection-background-color: var(--dropdown-hover);"
        " selection-color: var(--text-primary); }")
        .arg(ui::uiFamilies());
}

// 点迹三维窗口操作教程：MATLAB 风格单轴量程、区域筛选与常用鼠标操作
QDialog *createPoint3dHelpDialog(QWidget *parent)
{
    QDialog *dlg = new QDialog(parent);
    dlg->setObjectName(QStringLiteral("point3dHelpDialog"));
    dlg->setWindowTitle(QStringLiteral("点迹三维窗口操作帮助"));
    dlg->resize(ui::sz(700), ui::sz(660));
    dlg->setAttribute(Qt::WA_DeleteOnClose);

    QVBoxLayout *lay = new QVBoxLayout(dlg);
    lay->setContentsMargins(ui::sz(12), ui::sz(12), ui::sz(12), ui::sz(12));
    lay->setSpacing(ui::sz(8));

    QScrollArea *scroll = new QScrollArea(dlg);
    scroll->setObjectName(QStringLiteral("point3dHelpScroll"));
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);

    QLabel *text = new QLabel(scroll);
    text->setObjectName(QStringLiteral("point3dHelpText"));
    text->setTextFormat(Qt::RichText);
    text->setWordWrap(true);
    text->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    text->setTextInteractionFlags(Qt::TextSelectableByMouse);
    text->setContentsMargins(ui::sz(8), ui::sz(8), ui::sz(8), ui::sz(8));
    text->setText(QStringLiteral(R"HTML(
<h2>点迹三维窗口操作教程</h2>
<p>本窗口按 MATLAB 三维坐标轴的习惯操作：X/Y/Z 三个轴可以各自调整显示量程，
用来按量测误差平衡各维度的显示比例（例如把方位噪声压窄，让船目标航迹更连续）。</p>

<h3>一、单轴缩放与平移（对应 MATLAB 的 XLim / YLim / ZLim）</h3>
<ul>
<li><b>悬停刻度轴 + 滚轮</b>：只缩放这一条轴，以鼠标所指的数值为锚点；上滚放大（量程收窄），下滚缩小（量程变宽）。</li>
<li><b>拖动刻度轴</b>：只沿这条轴平移量程，不会旋转视角。</li>
<li><b>双击刻度轴</b>：这一条轴恢复「自动」量程。</li>
<li><b>绘图区滚轮</b>：X/Y/Z 三轴同时缩放，这是 MATLAB 三维的默认滚轮行为——改的是坐标轴量程，不是相机远近。</li>
<li><b>Ctrl + 滚轮</b>：相机整体缩放（立方体整体变大变小，刻度数值不变）。</li>
<li><b>双击画布空白处</b>：相机和三轴量程一起复位。</li>
</ul>

<h3>二、侧栏「坐标轴量程」</h3>
<ul>
<li>每个轴都有「自动」勾选框：勾选时跟随数据量程；有区域筛选时跟随筛选区间。</li>
<li>取消「自动」后可以输入下限 / 上限，数值含义与 MATLAB 的 <b>XLim / YLim / ZLim</b> 相同。</li>
<li>「全部自动」一次恢复三轴；手动量程和自动量程都会按视图分别保存（距离-速度、距离-方位、速度-方位各一套）。</li>
</ul>

<h3>三、和区域筛选的关系</h3>
<ul>
<li>区域筛选负责「裁掉哪些点」，坐标轴量程负责「这些点怎么显示」。</li>
<li>点「应用」或「重置」区域筛选时，三轴量程会回到自动，视图重新贴合筛选框。</li>
<li>量程只影响显示，不删除数据；手动量程收窄后，超出立方体的点、航迹和区域框会按 MATLAB 语义被裁剪掉。</li>
</ul>

<h3>四、船目标 / 杂波调参建议</h3>
<ol>
<li>先用「区域筛选」把船所在的距离、方位、帧范围框出来并应用。</li>
<li>观察哪一维最「散」——通常方位方向最明显，因为方位量测误差相对较大。</li>
<li>把鼠标移到方位刻度轴上滚动，或取消「自动」后把上下限拉开，压缩方位方向的噪声。</li>
<li>距离、速度轴保持自动或按需微调，直到航迹看起来连续、杂波不再占满屏幕。</li>
</ol>

<h3>五、其它常用操作</h3>
<ul>
<li><b>左键拖拽空白</b>：旋转视角；<b>右键拖拽</b>：平移视图。</li>
<li><b>左键单击航迹</b>：高亮聚焦并联动主地图；<b>双击航迹</b>：单独显示；点空白、按 Esc 或顶栏「← 返回全部」退出单独显示。</li>
<li><b>P / T / L</b>：切换点迹、航迹、编号标签；悬停点迹可查看距离、方位、速度、SNR 等信息。</li>
<li>底部回放条只回放本窗口的数据，与主窗口时间轴相互独立；拖动帧进度条时自动暂停，松手继续。</li>
<li>侧栏「叠加航迹」列表可勾选显隐、过滤批号/文件名，也可以从数据库重新选择航迹。</li>
</ul>

<p>提示：所有量程与区域筛选都会随窗口会话保存，下次启动按「启动时恢复」设置自动还原。</p>
)HTML"));
    scroll->setWidget(text);
    lay->addWidget(scroll, 1);

    QDialogButtonBox *box = new QDialogButtonBox(QDialogButtonBox::Close, dlg);
    box->button(QDialogButtonBox::Close)->setText(QStringLiteral("关闭"));
    QObject::connect(box, &QDialogButtonBox::rejected, dlg, &QDialog::close);
    lay->addWidget(box);

    setThemedStyle(dlg, ui::dialogQss() + QStringLiteral(
        "QLabel#point3dHelpText { color: var(--text-primary); background: transparent;"
        " font-family: %1; font-size: 12px; }"
        "QScrollArea#point3dHelpScroll { background: var(--bg-primary);"
        " border: 1px solid var(--border-primary); border-radius: 4px; }"
        "QScrollArea#point3dHelpScroll > QWidget > QWidget { background: var(--bg-primary); }")
        .arg(ui::uiFamilies()));
    return dlg;
}

} // namespace

class Point3dContinuityJob : public QThread
{
public:
    Point3dContinuityJob(const QVector<DetPointFrame> &input, const ContinuityConfig &cfg,
                         QObject *parent)
        : QThread(parent), frames(input), config(cfg) {}

    QVector<DetPointFrame> frames;   // Qt 写时复制：只分离帧表和评分，检测点列保持共享
    QAtomicInt enteredRun{0};

protected:
    void run() override
    {
        enteredRun.storeRelease(1);
        computeContinuity(frames, config, {}, [this]() { return isInterruptionRequested(); });
    }

private:
    const ContinuityConfig config;
};

Point3dWindow::Point3dWindow(QWidget *parent) : QWidget(parent)
{
    setAttribute(Qt::WA_DeleteOnClose);
    setWindowFlag(Qt::Window, true);
    setWindowTitle(QStringLiteral("点迹三维可视化"));
    buildUi();

    const QByteArray geo = setting("point3d.window_geometry", QByteArray()).toByteArray();
    if (geo.isEmpty() || !restoreGeometry(geo))
        resize(1200, 800);
}

Point3dWindow::~Point3dWindow()
{
    if (m_continuityJob) {
        m_continuityJob->requestInterruption();
        m_continuityJob->wait();
    }
    if (m_job) {
        m_job->requestCancel();
        m_job->wait();
    }
}

void Point3dWindow::setNumber(int n)
{
    m_number = qMax(1, n);
    setWindowTitle(m_number <= 1 ? QStringLiteral("点迹三维可视化")
                                 : QStringLiteral("点迹三维可视化 %1").arg(m_number));
}

// ---------------------------------------------------------------------------
//  本窗口自带的回放：独立于主窗口时间轴，只按本窗口点迹帧逐帧推进
//  - 不做插值：一帧停留一段时间后直接切到下一帧
//  - 停留时长 = 相邻两帧的时间差 / 倍速（1× 即按数据真实节奏回放）
//  - 进度条绑定帧序号（有级），拖动只能落在某一帧上
// ---------------------------------------------------------------------------
int Point3dWindow::currentFrame() const
{
    return m_canvas->currentFrame();
}

int Point3dWindow::frameHoldMs() const
{
    const int n = m_data.frames.size();
    if (n < 2)
        return 100;
    const int cur = qBound(0, m_canvas->currentFrame(), n - 1);
    const int next = qMin(cur + 1, n - 1);
    qint64 interval = m_data.frames.at(next).timeMs - m_data.frames.at(cur).timeMs;
    if (interval <= 0)
        interval = 100;                       // 时间戳异常时的兜底
    const double hold = double(interval) / qMax(0.01, m_speed);
    return int(qBound<qint64>(1, qint64(std::llround(hold)), 600000));
}

void Point3dWindow::setPlaying(bool on)
{
    if (on == m_playing)
        return;
    if (on) {
        if (m_data.frames.isEmpty())
            return;
        if (m_canvas->currentFrame() >= m_data.frames.size() - 1)
            setFrameInternal(0);              // 已在末尾：从头播
        m_frameClock.start();
        m_playTimer->start();
    } else {
        m_playTimer->stop();
    }
    m_playing = on;
    updatePlaybackUi();
}

void Point3dWindow::togglePlay()
{
    setPlaying(!m_playing);
}

void Point3dWindow::setSpeed(double speed)
{
    if (!(speed > 0.0) || !std::isfinite(speed))
        return;
    m_speed = speed;
    m_frameClock.restart();                   // 新倍速从当前帧重新计时
    app::setValue(QStringLiteral("point3d.play_speed"), m_speed);
}

void Point3dWindow::onPlayTick()
{
    if (!m_playing || m_data.frames.isEmpty())
        return;
    const int n = m_data.frames.size();
    const int cur = m_canvas->currentFrame();
    if (cur >= n - 1) {
        setPlaying(false);
        return;
    }
    if (m_frameClock.elapsed() < frameHoldMs())
        return;
    setFrameInternal(cur + 1);
    if (m_canvas->currentFrame() >= n - 1) {
        setPlaying(false);                    // 最后一帧显示完就停
    } else {
        m_frameClock.restart();
    }
}

void Point3dWindow::seekToFrame(int index)
{
    if (m_data.frames.isEmpty())
        return;
    const int clamped = qBound(0, index, m_data.frames.size() - 1);
    setFrameInternal(clamped);
    m_frameClock.restart();                   // 拖拽后重新计时，避免刚拖完就跳帧
    if (m_syncMasterClock && !m_applyingMasterTime)
        emit frameTimeActivated(m_data.frames.at(clamped).timeMs);
}

void Point3dWindow::setSyncMasterClock(bool on)
{
    if (m_syncMasterClock == on)
        return;
    m_syncMasterClock = on;
    if (m_syncClockBtn) {
        QSignalBlocker blk(m_syncClockBtn);
        m_syncClockBtn->setChecked(on);
    }
    if (on)
        setPlaying(false);                    // 跟随主时钟时暂停本地播放器，避免互相抢帧
    updateStatus();
}

void Point3dWindow::syncToMasterTime(qint64 masterTimeMs)
{
    if (!m_syncMasterClock || m_data.frames.isEmpty())
        return;
    // 二分找与 masterTimeMs 最近的检测帧
    int lo = 0, hi = m_data.frames.size() - 1;
    while (lo < hi) {
        const int mid = (lo + hi) / 2;
        if (m_data.frames.at(mid).timeMs < masterTimeMs)
            lo = mid + 1;
        else
            hi = mid;
    }
    int best = lo;
    if (best > 0) {
        const qint64 dCur = std::llabs(m_data.frames.at(best).timeMs - masterTimeMs);
        const qint64 dPrev = std::llabs(m_data.frames.at(best - 1).timeMs - masterTimeMs);
        if (dPrev <= dCur)
            best = best - 1;
    }
    if (best == m_canvas->currentFrame())
        return;
    m_applyingMasterTime = true;
    setPlaying(false);
    setFrameInternal(best);
    m_applyingMasterTime = false;
}

void Point3dWindow::setFrameInternal(int index)
{
    m_canvas->setCurrentFrame(index);
    syncPlaybackUi();
    updateStatus();
}

void Point3dWindow::syncPlaybackUi()
{
    const int n = m_data.frames.size();
    const int cur = n > 0 ? qBound(0, m_canvas->currentFrame(), n - 1) : 0;
    m_syncing = true;
    m_seekSlider->setRange(0, qMax(0, n - 1));
    m_seekSlider->setPageStep(1);
    m_seekSlider->setSingleStep(1);
    m_seekSlider->setValue(cur);
    m_seekSlider->setEnabled(n > 1);
    if (n > 0)
        m_timeLabel->setText(QStringLiteral("%1  帧 %2/%3")
                                 .arg(formatBeijingTime(m_data.frames.at(cur).timeMs))
                                 .arg(cur + 1).arg(n));
    else
        m_timeLabel->setText(QStringLiteral("--"));
    m_syncing = false;
}

void Point3dWindow::updatePlaybackUi()
{
    m_playBtn->setText(m_playing ? QStringLiteral("暂停") : QStringLiteral("播放"));
    m_playBtn->setEnabled(!m_data.frames.isEmpty());
}

// ---------------------------------------------------------------------------
//  航迹叠加与地图 / 数据库联动
// ---------------------------------------------------------------------------
void Point3dWindow::setTrackColorProvider(
    const std::function<QColor(TrackSource, const QString &)> &provider)
{
    m_colorProvider = provider;
}

void Point3dWindow::refreshOverlayColors()
{
    QHash<QString, QColor> changed;
    for (TrackOverlay &track : m_data.tracks) {
        const QColor color = m_colorProvider ? m_colorProvider(track.source, track.fileName) : QColor();
        if (color != track.color) {
            track.color = color;
            changed.insert(point3dOverlayKey(track), color);
        }
    }
    if (!changed.isEmpty()) {
        m_sideSettings->updateTrackColors(changed);
        m_canvas->update();
    }
}

void Point3dWindow::reloadOverlaysFromKeys()
{
    m_data.tracks.clear();
    m_skippedTracks = 0;
    if (!m_trackKeys.isEmpty() && !m_data.frames.isEmpty() && trackdb::isOpen()) {
        const double rangeScale = setting("point3d.track_range_scale", 1.0).toDouble();
        const int minLen = qMax(1, setting("point3d.min_track_length", 4).toInt());
#ifdef RADARVIEW_WITH_SELFTEST
        ++m_overlayDbLoads;
#endif
        const QVector<Track> tracks = trackdb::loadTracks(m_trackKeys);
        for (const Track &t : tracks) {
#ifdef RADARVIEW_WITH_SELFTEST
            ++m_overlayGeometryBuilds;
#endif
            TrackOverlay ov;
            const QColor color = m_colorProvider ? m_colorProvider(t.source, t.fileName)
                                                 : QColor();
            if (!overlayFromTrack(t, m_data.frames, &ov, color, rangeScale)) {
                ++m_skippedTracks;       // 与点迹时间窗对不上（一致性校验）
                continue;
            }
            if (qMax(ov.points.size(), qMax(ov.rawPoints.size(), ov.predPoints.size())) < minLen)
                continue;                // 最小航迹长度：太短的航迹不画（对应 MATLAB MinTrackLength）
            m_data.tracks.append(ov);
        }
    }
    // 清理不再存在于当前叠加集里的隐藏键，保持状态干净
    QSet<QString> validKeys;
    for (const TrackOverlay &ov : qAsConst(m_data.tracks))
        validKeys.insert(point3dOverlayKey(ov));
    m_hiddenTrackKeys.intersect(validKeys);
    m_canvas->setHiddenTrackKeys(m_hiddenTrackKeys);
    m_canvas->refreshLimits();
    if (m_sideSettings)
        m_sideSettings->refreshTrackList(m_hiddenTrackKeys, m_pinnedBatch);
    applyLinkedSelection();              // 重载后重新套用地图当前的选中/筛选
    updateBackAllButton();
}

void Point3dWindow::autoLoadMatchingTracks()
{
    if (m_manualTracksChosen || !m_trackKeys.isEmpty() || m_data.frames.isEmpty() || !trackdb::isOpen())
        return;
    QString err;
    const QVector<DbTrackSummary> sums = trackdb::trackSummaries(QString(), &err);
    for (const DbTrackSummary &s : sums) {
        if (!(s.hasMeasure || s.hasRaw || s.hasPred))
            continue;
        if (s.maxMs < m_data.minTime || s.minMs > m_data.maxTime)
            continue;
        m_trackKeys << s.icao + QStringLiteral("::") + trackSourceName(s.source)
                    + QStringLiteral("::") + s.fileName;
    }
}

void Point3dWindow::clearIsolation()
{
    const bool hadIso = !m_canvas->isolatedBatches().isEmpty();
    const bool hadPin = m_pinnedBatch >= 0 || m_canvas->highlightedBatch() >= 0;
    m_linkedSelection.clear();
    m_pinnedBatch = -1;
    m_canvas->setIsolatedBatches(QSet<int>());
    m_canvas->setHighlightedBatch(-1);
    if (m_sideSettings)
        m_sideSettings->setHighlightedTrackBatch(-1);
    updateBackAllButton();
    updateStatus();
    if (hadIso)
        emit isolationCleared();
    if (hadPin)
        emit trackFocusChanged(-1, TrackSource::Radar, 0, 0);
}

void Point3dWindow::toggleTrackHighlight(int batchNo, TrackSource source, qint64 t0, qint64 t1)
{
    if (batchNo <= 0)
        return;
    if (m_pinnedBatch == batchNo) {
        m_pinnedBatch = -1;
        m_canvas->setHighlightedBatch(-1);
        if (m_sideSettings)
            m_sideSettings->setHighlightedTrackBatch(-1);
        updateStatus();
        emit trackFocusChanged(-1, TrackSource::Radar, 0, 0);
        return;
    }
    m_pinnedBatch = batchNo;
    m_canvas->setHighlightedBatch(batchNo);
    if (m_sideSettings)
        m_sideSettings->setHighlightedTrackBatch(batchNo);
    updateStatus();
    emit trackFocusChanged(batchNo, source, t0, t1);
}

void Point3dWindow::toggleTrackIsolation(int batchNo, TrackSource source, qint64 t0, qint64 t1)
{
    if (batchNo <= 0)
        return;
    const QSet<int> cur = m_canvas->isolatedBatches();
    if (cur.size() == 1 && cur.contains(batchNo)) {
        clearIsolation();
        return;
    }
    QSet<int> only;
    only.insert(batchNo);
    m_pinnedBatch = batchNo;
    m_canvas->setIsolatedBatches(only);
    m_canvas->setHighlightedBatch(batchNo);
    if (m_sideSettings)
        m_sideSettings->setHighlightedTrackBatch(batchNo);
    updateBackAllButton();
    updateStatus();
    emit trackActivated(batchNo, source, t0, t1);
}

void Point3dWindow::updateBackAllButton()
{
    if (!m_backAllBtn || !m_canvas)
        return;
    const QSet<int> iso = m_canvas->isolatedBatches();
    if (iso.isEmpty()) {
        m_backAllBtn->hide();
    } else {
        m_backAllBtn->setText(QStringLiteral("← 返回全部（独显 %1 条 · Esc）").arg(iso.size()));
        m_backAllBtn->show();
    }
}

// 地图侧选中/筛选 → 本窗口同步"单独显示"对应航迹
void Point3dWindow::setLinkedSelection(const QVector<LinkedTrackRef> &refs)
{
    m_linkedSelection = refs;
    applyLinkedSelection();
}

void Point3dWindow::applyLinkedSelection()
{
    if (m_linkedSelection.isEmpty()) {
        m_canvas->setIsolatedBatches(QSet<int>());
        updateBackAllButton();
        updateStatus();
        return;
    }
    QSet<int> batches;
    for (const TrackOverlay &ov : qAsConst(m_data.tracks))
        for (const LinkedTrackRef &r : qAsConst(m_linkedSelection))
            if (point3dRefsMatch(ov.batchNo, ov.minTime, ov.maxTime, r.batchNo, r.t0, r.t1)) {
                batches.insert(ov.batchNo);
                break;
            }
    if (batches.isEmpty())
        return;                          // 地图选中的航迹本窗口没有：保持原样
    m_canvas->setIsolatedBatches(batches);
    updateBackAllButton();
    updateStatus();
}

// 地图悬停某条航迹 → 本窗口里"同一条航迹"同步高亮
void Point3dWindow::setLinkedHighlight(int batchNo, qint64 t0, qint64 t1)
{
    int resolved = -1;
    if (batchNo > 0)
        for (const TrackOverlay &ov : qAsConst(m_data.tracks))
            if (point3dRefsMatch(ov.batchNo, ov.minTime, ov.maxTime, batchNo, t0, t1)) {
                resolved = ov.batchNo;
                break;
            }
    m_canvas->setHighlightedBatch(resolved);
    updateStatus();
}

QSet<int> Point3dWindow::isolatedBatches() const
{
    return m_canvas->isolatedBatches();
}

// ---------------------------------------------------------------------------
//  区域筛选与视图转发（委托给左侧设置栏 Point3dSidePanel）
// ---------------------------------------------------------------------------
Point3dRegion Point3dWindow::regionForView(Point3dViewMode mode) const
{
    return m_sideSettings->regionForView(mode);
}

bool Point3dWindow::regionAppliedForView(Point3dViewMode mode) const
{
    return m_sideSettings->regionAppliedForView(mode);
}

bool Point3dWindow::setRegionForCurrentView(const Point3dRegion &r, bool apply)
{
    return m_sideSettings->setRegionForCurrentView(r, apply);
}

void Point3dWindow::focusLocalBox(double rMin, double rMax, double vMin, double vMax,
                                  double azMin, double azMax, int frameStart, int frameEnd)
{
    if (m_data.frames.isEmpty() || !m_sideSettings || !m_canvas)
        return;
    const Point3dViewMode mode = m_canvas->viewMode();
    Point3dRegion reg;
    reg.valid = true;
    point3dViewCoordinates(mode, rMin, vMin, azMin, &reg.x0, &reg.y0);
    point3dViewCoordinates(mode, rMax, vMax, azMax, &reg.x1, &reg.y1);
    if (reg.x0 > reg.x1)
        qSwap(reg.x0, reg.x1);
    if (reg.y0 > reg.y1)
        qSwap(reg.y0, reg.y1);

    double z0 = double(qMin(frameStart, frameEnd));
    double z1 = double(qMax(frameStart, frameEnd));
    const double dataZ0 = m_data.frames.first().zValue;
    const double dataZ1 = m_data.frames.last().zValue;
    if (z1 < dataZ0 || z0 > dataZ1 || !(z1 > z0)) {
        z0 = dataZ0;
        z1 = dataZ1;
    }
    reg.z0 = z0;
    reg.z1 = z1;

    int bestFrame = m_data.frames.size() - 1;
    double bestDiff = std::numeric_limits<double>::infinity();
    for (int i = 0; i < m_data.frames.size(); ++i) {
        const double d = std::fabs(m_data.frames.at(i).zValue - z1);
        if (d < bestDiff) {
            bestDiff = d;
            bestFrame = i;
        }
    }
    setPlaying(false);
    const int needWin = int(std::ceil(z1 - z0)) + 2;
    if (m_canvas->windowLength() > 0 && m_canvas->windowLength() < needWin)
        m_sideSettings->setWindowLength(0);
    setFrameInternal(bestFrame);
    m_sideSettings->setRegionForCurrentView(reg, true);
    m_canvas->update();
}

void Point3dWindow::setViewMode(Point3dViewMode mode)
{
    m_sideSettings->setViewMode(mode);
}

void Point3dWindow::syncViewMenuChecks(Point3dViewMode mode)
{
    for (int i = 0; i < 3; ++i)
        if (m_viewActions[i])
            m_viewActions[i]->setChecked(i == int(mode));
}

void Point3dWindow::chooseTracksFromDb()
{
    if (!trackdb::isOpen()) {
        QMessageBox::information(this, QStringLiteral("选择航迹"),
                                 QStringLiteral("数据库未打开。请先在主窗口导入雷达航迹数据。"));
        return;
    }
    QSet<QString> preselected;
    for (const QString &k : qAsConst(m_trackKeys))
        preselected.insert(k);
    TrackPicker dlg(this, preselected);
    if (dlg.exec() != QDialog::Accepted)
        return;

    m_manualTracksChosen = true;
    const QVector<DbTrackSummary> sel = dlg.selectedTracks();
    m_trackKeys.clear();
    for (const DbTrackSummary &s : sel)
        m_trackKeys << s.icao + QStringLiteral("::") + trackSourceName(s.source)
                    + QStringLiteral("::") + s.fileName;

    reloadOverlaysFromKeys();

    // 一致性校验：航迹必须与点迹在时间上对得上，否则单独提示
    if (m_skippedTracks > 0 && !app::testMode())
        QMessageBox::warning(
            this, QStringLiteral("时间不匹配"),
            QStringLiteral("%1 条航迹与点迹时间窗对不上，已忽略。\n"
                           "本窗口点迹：%2 ~ %3\n\n"
                           "请确认选的是与点迹同一批数据的航迹。")
                .arg(m_skippedTracks)
                .arg(formatBeijingTime(m_data.minTime), formatBeijingTime(m_data.maxTime)));

    // 用户明确选中的航迹不能被「点源」过滤静默藏起来：当前模式取不到点列就自动切另一列
    if (!m_data.tracks.isEmpty()) {
        bool admitted = false;
        for (const TrackOverlay &ov : qAsConst(m_data.tracks))
            if (point3dOverlayHasColumn(ov, m_canvas->trackSource())) {
                admitted = true;
                break;
            }
        if (!admitted) {
            for (Point3dTrackSource cand : { Point3dTrackSource::Smooth,
                                             Point3dTrackSource::Associated,
                                             Point3dTrackSource::Predicted }) {
                bool ok = false;
                for (const TrackOverlay &ov : qAsConst(m_data.tracks))
                    if (point3dOverlayHasColumn(ov, cand)) {
                        ok = true;
                        break;
                    }
                if (ok) {
                    m_sideSettings->setTrackSource(cand);
                    break;
                }
            }
        }
    } else if (!sel.isEmpty() && !app::testMode()) {
        // 选了航迹却一条也叠加不上：多半是时间窗不重叠或旧数据没有测量坐标
        QMessageBox::information(
            this, QStringLiteral("选择航迹"),
            QStringLiteral("所选 %1 条航迹都无法叠加到本窗口：\n"
                           "· 点迹与航迹时间窗不重叠，或\n"
                           "· 该航迹是升级前导入的，缺少测量坐标（prange/pvr/paz）。\n\n"
                           "请检查时间范围，或在地球侧重导该雷达 MAT。").arg(sel.size()));
    }
    updateStatus();
}

// ---------------------------------------------------------------------------
//  多窗口会话保存 / 恢复
// ---------------------------------------------------------------------------
QJsonObject Point3dWindow::sessionJson() const
{
    QJsonObject o;
    QJsonArray files;
    for (const QString &f : m_files)
        files.append(f);
    o.insert(QStringLiteral("files"), files);

    QJsonArray tracks;
    for (const QString &k : m_trackKeys)
        tracks.append(k);
    o.insert(QStringLiteral("tracks"), tracks);

    QJsonArray hidden;
    for (const QString &k : qAsConst(m_hiddenTrackKeys))
        hidden.append(k);
    o.insert(QStringLiteral("hidden_tracks"), hidden);
    o.insert(QStringLiteral("manual_tracks"), m_manualTracksChosen);

    double yaw = 42.0, pitch = 23.0, zoom = 1.0, panX = 0.0, panY = 0.0;
    m_canvas->camera(&yaw, &pitch, &zoom, &panX, &panY);
    QJsonObject cam;
    cam.insert(QStringLiteral("yaw"), yaw);
    cam.insert(QStringLiteral("pitch"), pitch);
    cam.insert(QStringLiteral("zoom"), zoom);
    cam.insert(QStringLiteral("pan_x"), panX);
    cam.insert(QStringLiteral("pan_y"), panY);
    o.insert(QStringLiteral("camera"), cam);

    o.insert(QStringLiteral("view_mode"), int(m_sideSettings->viewMode()));
    o.insert(QStringLiteral("window_length"), m_canvas->windowLength());
    o.insert(QStringLiteral("regions"), m_sideSettings->regionsToJson());

    // 三轴量程（MATLAB XLim/YLim/ZLim）：三个视图各一套，随窗口会话恢复
    QJsonArray axisRanges;
    for (int mode = 0; mode < 3; ++mode) {
        const Point3dAxisRanges ar = m_canvas->axisRanges(Point3dViewMode(mode));
        QJsonArray axes;
        for (int a = 0; a < 3; ++a) {
            QJsonObject ao;
            ao.insert(QStringLiteral("auto"), ar.axis[a].autoMode);
            ao.insert(QStringLiteral("lo"), ar.axis[a].lo);
            ao.insert(QStringLiteral("hi"), ar.axis[a].hi);
            axes.append(ao);
        }
        axisRanges.append(axes);
    }
    o.insert(QStringLiteral("axis_ranges"), axisRanges);
    o.insert(QStringLiteral("geometry"),
             QString::fromLatin1(saveGeometry().toBase64()));
    o.insert(QStringLiteral("number"), m_number);
    o.insert(QStringLiteral("sync_master_clock"), m_syncMasterClock);
    return o;
}

void Point3dWindow::restoreSession(const QJsonObject &obj)
{
    m_restoring = true;
    m_sideSettings->setRestoring(true);

    if (obj.contains(QStringLiteral("number")))
        setNumber(obj.value(QStringLiteral("number")).toInt(m_number));

    const QByteArray geo = QByteArray::fromBase64(
        obj.value(QStringLiteral("geometry")).toString().toLatin1());
    if (!geo.isEmpty())
        restoreGeometry(geo);

    // 区域筛选（三个视图各一套）：先恢复状态，再切视图，切完统一套用到画布
    m_sideSettings->restoreRegionsFromJson(obj.value(QStringLiteral("regions")).toArray());

    // 三轴量程：先恢复三个视图，再按当前视图刷新侧栏
    const QJsonArray axisRanges = obj.value(QStringLiteral("axis_ranges")).toArray();
    for (int mode = 0; mode < 3 && mode < axisRanges.size(); ++mode) {
        const QJsonArray axes = axisRanges.at(mode).toArray();
        Point3dAxisRanges ranges;
        for (int a = 0; a < 3 && a < axes.size(); ++a) {
            const QJsonObject ao = axes.at(a).toObject();
            ranges.axis[a].autoMode = ao.value(QStringLiteral("auto")).toBool(true);
            ranges.axis[a].lo = ao.value(QStringLiteral("lo")).toDouble(0.0);
            ranges.axis[a].hi = ao.value(QStringLiteral("hi")).toDouble(1.0);
        }
        m_canvas->setAxisRanges(Point3dViewMode(mode), ranges);
    }

    const int mode = obj.value(QStringLiteral("view_mode")).toInt(
        int(Point3dViewMode::RVF));
    m_sideSettings->setViewMode(Point3dViewMode(mode));
    const Point3dViewMode resolvedMode = m_sideSettings->viewMode();
    m_canvas->setViewMode(resolvedMode);
    syncViewMenuChecks(resolvedMode);
    m_sideSettings->loadRegionForCurrentView();
    m_sideSettings->loadAxisRangesForCurrentView();

    const int len = obj.value(QStringLiteral("window_length")).toInt(0);
    m_sideSettings->setWindowLength(len);

    const QJsonObject cam = obj.value(QStringLiteral("camera")).toObject();
    if (!cam.isEmpty())
        m_canvas->setCamera(cam.value(QStringLiteral("yaw")).toDouble(42.0),
                            cam.value(QStringLiteral("pitch")).toDouble(23.0),
                            cam.value(QStringLiteral("zoom")).toDouble(1.0),
                            cam.value(QStringLiteral("pan_x")).toDouble(0.0),
                            cam.value(QStringLiteral("pan_y")).toDouble(0.0));

    m_files.clear();
    for (const QJsonValue &v : obj.value(QStringLiteral("files")).toArray())
        m_files << v.toString();
    m_trackKeys.clear();
    for (const QJsonValue &v : obj.value(QStringLiteral("tracks")).toArray())
        m_trackKeys << v.toString();
    m_hiddenTrackKeys.clear();
    for (const QJsonValue &v : obj.value(QStringLiteral("hidden_tracks")).toArray())
        m_hiddenTrackKeys.insert(v.toString());
    m_manualTracksChosen = obj.value(QStringLiteral("manual_tracks")).toBool(!m_trackKeys.isEmpty());
    setSyncMasterClock(obj.value(QStringLiteral("sync_master_clock")).toBool(false));

    m_sideSettings->setRestoring(false);
    m_restoring = false;
    if (!m_files.isEmpty())
        startPendingLoad();
}

void Point3dWindow::startPendingLoad()
{
    QStringList existing;
    for (const QString &f : qAsConst(m_files))
        if (QFileInfo::exists(f))
            existing << f;
    if (existing.isEmpty()) {
        m_status->setText(QStringLiteral("上次打开的点迹文件已不存在"));
        m_files.clear();
        return;
    }
    loadDetectionFiles(existing);
}

// ---------------------------------------------------------------------------
//  主界面搭建与连接
// ---------------------------------------------------------------------------
void Point3dWindow::buildUi()
{
    m_restoring = true;

    QVBoxLayout *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // ---- 菜单栏（对齐地图窗口：动作进菜单、参数进侧栏、回放放底部）----
    m_canvas = new Point3dCanvas(this);

    QMenuBar *mb = new QMenuBar(this);
    mb->setObjectName(QStringLiteral("point3dMenuBar"));
    QMenu *fileMenu = mb->addMenu(QStringLiteral("文件"));
    QAction *actImport = fileMenu->addAction(QStringLiteral("导入点迹…"));
    actImport->setShortcut(QKeySequence(QStringLiteral("Ctrl+O")));
    QAction *actPick = fileMenu->addAction(QStringLiteral("选择航迹…"));
    QAction *actExport = fileMenu->addAction(QStringLiteral("导出 PNG…"));
    fileMenu->addSeparator();
    QAction *actClose = fileMenu->addAction(QStringLiteral("关闭"));
    actClose->setShortcut(QKeySequence(QStringLiteral("Ctrl+W")));

    QMenu *viewMenu = mb->addMenu(QStringLiteral("视图"));
    {
        QActionGroup *group = new QActionGroup(this);
        const QString names[3] = { QStringLiteral("距离–速度–帧号"),
                                   QStringLiteral("距离–方位–帧号"),
                                   QStringLiteral("速度–方位–帧号") };
        for (int i = 0; i < 3; ++i) {
            m_viewActions[i] = viewMenu->addAction(names[i]);
            m_viewActions[i]->setCheckable(true);
            group->addAction(m_viewActions[i]);
            const Point3dViewMode mode = Point3dViewMode(i);
            connect(m_viewActions[i], &QAction::triggered, this,
                    [this, mode]() { setViewMode(mode); });
        }
    }
    viewMenu->addSeparator();
    QAction *actResetView = viewMenu->addAction(QStringLiteral("重置视角"));
    connect(actResetView, &QAction::triggered, m_canvas, &Point3dCanvas::resetCamera);

    // 顶部导航：菜单 + 「设置」「高级」「帮助」按钮（帮助紧贴高级右侧）
    QWidget *navBar = new QWidget(this);
    navBar->setObjectName(QStringLiteral("point3dNavBar"));
    navBar->setAttribute(Qt::WA_StyledBackground, true);
    QHBoxLayout *nav = new QHBoxLayout(navBar);
    nav->setContentsMargins(ui::sz(6), 0, ui::sz(8), 0);
    nav->setSpacing(ui::sz(6));
    nav->addWidget(mb);
    m_settingsBtn = new QPushButton(QStringLiteral("设置"), navBar);
    m_settingsBtn->setCheckable(true);
    m_settingsBtn->setToolTip(QStringLiteral("展开 / 收起左侧「显示」设置侧栏"));
    m_advancedBtn = new QPushButton(QStringLiteral("高级"), navBar);
    m_advancedBtn->setCheckable(true);
    m_advancedBtn->setToolTip(QStringLiteral("展开 / 收起左侧「高级参数」侧栏"));
    m_helpBtn = new QPushButton(QStringLiteral("帮助"), navBar);
    m_helpBtn->setObjectName(QStringLiteral("point3dHelpBtn"));
    m_helpBtn->setCursor(Qt::PointingHandCursor);
    m_helpBtn->setToolTip(QStringLiteral("打开操作教程：单轴缩放、区域筛选、鼠标与回放操作"));
    m_backAllBtn = new QPushButton(QStringLiteral("← 返回全部 (Esc)"), navBar);
    m_backAllBtn->setObjectName(QStringLiteral("point3dBackAllBtn"));
    m_backAllBtn->setCursor(Qt::PointingHandCursor);
    m_backAllBtn->setToolTip(QStringLiteral("退出航迹单独显示，恢复显示所有已勾选航迹（Esc 或点击空白处）"));
    m_backAllBtn->hide();
    nav->addWidget(m_settingsBtn);
    nav->addWidget(m_advancedBtn);
    nav->addWidget(m_helpBtn);          // 紧贴「高级」右侧
    nav->addStretch(1);
    nav->addWidget(m_backAllBtn);
    root->addWidget(navBar);

    // ---- 主体：左侧停靠区（设置页 / 高级页）+ 画布 ----
    QHBoxLayout *body = new QHBoxLayout;
    body->setContentsMargins(0, 0, 0, 0);
    body->setSpacing(0);
    m_sideStack = new QStackedWidget(this);
    m_sideStack->setObjectName(QStringLiteral("point3dSideStack"));
    ui::bindSize(m_sideStack, ui::SizeKind::MinWidth, 240);
    m_sideSettings = new Point3dSidePanel(m_canvas, &m_data, this);
    m_sideAdvanced = new Point3dAdvancedPanel(this);
    m_sideStack->addWidget(m_sideSettings);
    m_sideStack->addWidget(m_sideAdvanced);
    m_sidePanel = m_sideStack;
    // 侧栏和画布之间用分割器：侧栏宽度可以拖着改
    QSplitter *split = new QSplitter(Qt::Horizontal, this);
    split->setChildrenCollapsible(false);
    split->setHandleWidth(ui::sz(4));
    split->addWidget(m_sidePanel);
    split->addWidget(m_canvas);
    split->setStretchFactor(0, 0);
    split->setStretchFactor(1, 1);
    {
        const int sideW = qBound(ui::sz(220), app::settings().value(
                                     QStringLiteral("point3d.side_width"), ui::sz(300)).toInt(),
                                 ui::sz(900));
        split->setSizes(QList<int>() << sideW << qMax(int(ui::sz(200)), width() - sideW));
    }
    connect(split, &QSplitter::splitterMoved, this, [this](int, int) {
        if (!m_restoring)
            app::setValue(QStringLiteral("point3d.side_width"), m_sidePanel->width());
    });
    body->addWidget(split, 1);
    root->addLayout(body, 1);

    // ---- 底部：状态文字 + 回放条（对齐地图窗口的状态栏）----
    m_statusBar = new QWidget(this);
    m_statusBar->setObjectName(QStringLiteral("point3dStatus"));
    m_statusBar->setAttribute(Qt::WA_StyledBackground, true);
    QVBoxLayout *statusLay = new QVBoxLayout(m_statusBar);
    statusLay->setContentsMargins(ui::sz(10), ui::sz(3), ui::sz(10), ui::sz(4));
    statusLay->setSpacing(ui::sz(3));
    {
        QHBoxLayout *infoRow = new QHBoxLayout;
        infoRow->setSpacing(ui::sz(8));
        m_status = new QLabel(m_statusBar);
        m_status->setText(QStringLiteral("未导入点迹数据"));
        m_status->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        m_progress = new QProgressBar(m_statusBar);
        m_progress->setRange(0, 100);
        m_progress->setTextVisible(false);
        m_progress->setFixedWidth(ui::sz(160));
        m_progress->setVisible(false);
        infoRow->addWidget(m_status, 1);
        infoRow->addWidget(m_progress);
        statusLay->addLayout(infoRow);

        QHBoxLayout *transport = new QHBoxLayout;
        transport->setSpacing(ui::sz(8));
        m_playBtn = new QPushButton(QStringLiteral("播放"), m_statusBar);
        m_playBtn->setToolTip(QStringLiteral("播放 / 暂停本窗口的回放（空格）。只回放本窗口的点迹与航迹"));
        m_playBtn->setFixedWidth(ui::sz(72));
        transport->addWidget(m_playBtn);
        m_seekSlider = new QSlider(Qt::Horizontal, m_statusBar);
        m_seekSlider->setRange(0, 0);
        m_seekSlider->setPageStep(1);
        m_seekSlider->setSingleStep(1);
        m_seekSlider->setToolTip(QStringLiteral("拖动跳转到某一帧（按帧吸附，不插值）"));
        transport->addWidget(m_seekSlider, 1);
        m_timeLabel = new QLabel(QStringLiteral("--"), m_statusBar);
        m_timeLabel->setMinimumWidth(ui::sz(190));
        transport->addWidget(m_timeLabel);
        transport->addWidget(new QLabel(QStringLiteral("倍速"), m_statusBar));
        m_speedCombo = new QComboBox(m_statusBar);
        m_speedCombo->setEditable(true);
        for (int s : { 1, 2, 5, 10, 20, 50, 100, 300, 500, 2000 })
            m_speedCombo->addItem(QString::number(s));
        m_speedCombo->setToolTip(QStringLiteral(
            "本窗口回放倍速：每帧停留 = 相邻帧时间差 / 倍速（1× 为数据真实节奏）"));
        m_speedCombo->setFixedWidth(ui::sz(100));
        transport->addWidget(m_speedCombo);
        m_syncClockBtn = new QPushButton(QStringLiteral("同步主时钟"), m_statusBar);
        m_syncClockBtn->setObjectName(QStringLiteral("point3dSyncClockBtn"));
        m_syncClockBtn->setCheckable(true);
        m_syncClockBtn->setChecked(false);
        m_syncClockBtn->setCursor(Qt::PointingHandCursor);
        m_syncClockBtn->setToolTip(QStringLiteral(
            "开启后本窗口帧号与主地图回放时间轴双向同步（默认关闭，保持独立逐帧回放）"));
        transport->addWidget(m_syncClockBtn);
        statusLay->addLayout(transport);
    }
    root->addWidget(m_statusBar);

    setThemedStyle(this, toolbarQss());

    // ---- 连接 ----
    connect(actImport, &QAction::triggered, this, &Point3dWindow::importDetections);
    m_importAction = actImport;
    connect(actPick, &QAction::triggered, this, &Point3dWindow::chooseTracksFromDb);
    connect(actExport, &QAction::triggered, this, &Point3dWindow::exportCanvasImage);
    connect(actClose, &QAction::triggered, this, &QWidget::close);

    // 顶部「设置」「高级」：点一下展开对应的左侧侧栏，再点一下收起
    connect(m_settingsBtn, &QPushButton::clicked, this, [this]() {
        const bool show = m_sidePanel->isHidden() || m_sideStack->currentIndex() != 0;
        setSidePanelPage(0, show);
    });
    connect(m_advancedBtn, &QPushButton::clicked, this, [this]() {
        const bool show = m_sidePanel->isHidden() || m_sideStack->currentIndex() != 1;
        setSidePanelPage(1, show);
    });
    connect(m_helpBtn, &QPushButton::clicked, this, &Point3dWindow::showHelp);

    // 设置页 / 高级页信号
    connect(m_backAllBtn, &QPushButton::clicked, this, &Point3dWindow::clearIsolation);
    connect(m_sideSettings, &Point3dSidePanel::viewModeChanged,
            this, &Point3dWindow::syncViewMenuChecks);
    connect(m_sideSettings, &Point3dSidePanel::statusChanged,
            this, &Point3dWindow::updateStatus);
    connect(m_sideSettings, &Point3dSidePanel::statusMessage,
            this, [this](const QString &text) { m_status->setText(text); });
    connect(m_sideSettings, &Point3dSidePanel::chooseTracksRequested,
            this, &Point3dWindow::chooseTracksFromDb);
    connect(m_sideSettings, &Point3dSidePanel::hiddenTracksChanged,
            this, [this](const QSet<QString> &keys) {
                m_hiddenTrackKeys = keys;
                m_canvas->setHiddenTrackKeys(m_hiddenTrackKeys);
                if (keys.isEmpty() && !m_canvas->isolatedBatches().isEmpty())
                    clearIsolation();
                updateStatus();
                emit dataChanged();
            });
    connect(m_sideSettings, &Point3dSidePanel::trackRowClicked,
            this, &Point3dWindow::toggleTrackHighlight);
    connect(m_sideSettings, &Point3dSidePanel::trackRowDoubleClicked,
            this, &Point3dWindow::toggleTrackIsolation);

    connect(m_sideAdvanced, &Point3dAdvancedPanel::continuityConfigChanged,
            this, &Point3dWindow::recomputeContinuityNow);
    // 面板的信号在 400ms 防抖结束后才发出；输入期间先让过时的工作退出。
    auto cancelEditedConfig = [this]() {
        if (!isRecomputingContinuity())
            return;
        const auto cfg = m_sideAdvanced->continuityConfig();
        if (cfg.frameGap != m_continuityConfig.frameGap || cfg.rangeScale != m_continuityConfig.rangeScale
                || cfg.dopplerScale != m_continuityConfig.dopplerScale
                || cfg.azimuthScale != m_continuityConfig.azimuthScale)
            cancelContinuity();
    };
    for (auto *spin : m_sideAdvanced->findChildren<QSpinBox *>())
        connect(spin, QOverload<int>::of(&QSpinBox::valueChanged), this, cancelEditedConfig);
    for (auto *spin : m_sideAdvanced->findChildren<QDoubleSpinBox *>())
        connect(spin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, cancelEditedConfig);
    connect(m_sideAdvanced, &Point3dAdvancedPanel::overlayParamsChanged, this, [this]() {
        reloadOverlaysFromKeys();
        updateStatus();
    });
    connect(m_sideAdvanced, &Point3dAdvancedPanel::strongThresholdChanged, this, [this](double v) {
        m_canvas->setStrongThreshold(v);
        updateStatus();
    });

    // 画布信号
    connect(m_canvas, &Point3dCanvas::hoverChanged, this, &Point3dWindow::updateStatus);
    connect(m_canvas, &Point3dCanvas::statsChanged, this, &Point3dWindow::updateStatus);
    connect(m_canvas, &Point3dCanvas::cameraChanged, this, &Point3dWindow::saveSettings);
    connect(m_canvas, &Point3dCanvas::trackFocusChanged, this,
            [this](int batchNo, TrackSource source, qint64 t0, qint64 t1) {
                if (batchNo > 0) {
                    emit trackFocusChanged(batchNo, source, t0, t1);
                } else if (m_pinnedBatch > 0) {
                    // 悬停移出但仍有单击锁定的高亮航迹：保持锁定高亮，不清除
                    m_canvas->setHighlightedBatch(m_pinnedBatch);
                } else {
                    emit trackFocusChanged(-1, TrackSource::Radar, 0, 0);
                }
            });
    // 左键单击某条航迹：高亮聚焦并联动地图（不再把用户锁进单条隔离）
    connect(m_canvas, &Point3dCanvas::trackClicked, this, &Point3dWindow::toggleTrackHighlight);
    // 左键双击某条航迹：进入 / 退出单条独显（并联动地图）
    connect(m_canvas, &Point3dCanvas::trackActivated, this, &Point3dWindow::toggleTrackIsolation);
    // 左键单击空白处：退出单独显示或取消锁定高亮
    connect(m_canvas, &Point3dCanvas::emptyClicked, this, [this]() {
        if (!m_canvas->isolatedBatches().isEmpty() || m_pinnedBatch >= 0)
            clearIsolation();
    });

    // 本窗口独立播放控制
    connect(m_playBtn, &QPushButton::clicked, this, &Point3dWindow::togglePlay);
    // 进度条：拖动暂停、松手恢复；每一格都是一帧
    connect(m_seekSlider, &QSlider::sliderPressed, this, [this]() {
        m_resumeAfterSeek = m_playing;
        setPlaying(false);
    });
    connect(m_seekSlider, &QSlider::sliderReleased, this, [this]() {
        if (m_resumeAfterSeek)
            setPlaying(true);
        m_resumeAfterSeek = false;
    });
    connect(m_seekSlider, &QSlider::valueChanged, this, [this](int v) {
        if (!m_syncing)
            seekToFrame(v);
    });
    connect(m_syncClockBtn, &QPushButton::toggled, this, &Point3dWindow::setSyncMasterClock);
    connect(m_speedCombo, &QComboBox::currentTextChanged, this, [this](const QString &text) {
        if (m_restoring)
            return;
        bool ok = false;
        const double v = text.toDouble(&ok);
        if (ok && v > 0.0)
            setSpeed(v);
    });

    // 回放心跳：每 16ms 检查当前帧是否该换下一帧（按帧间隔 / 倍速）
    m_playTimer = new QTimer(this);
    m_playTimer->setInterval(16);
    m_playTimer->setTimerType(Qt::PreciseTimer);
    connect(m_playTimer, &QTimer::timeout, this, &Point3dWindow::onPlayTick);

    // 快捷键：P / T / L / 空格（窗口内生效）
    auto bindKey = [this](Qt::Key key, const std::function<void()> &fn) {
        QShortcut *sc = new QShortcut(QKeySequence(key), this);
        sc->setContext(Qt::WidgetWithChildrenShortcut);
        connect(sc, &QShortcut::activated, this, fn);
    };
    bindKey(Qt::Key_P, [this]() { m_sideSettings->toggleDetections(); });
    bindKey(Qt::Key_T, [this]() { m_sideSettings->toggleTracks(); });
    bindKey(Qt::Key_L, [this]() { m_sideSettings->toggleLabels(); });
    bindKey(Qt::Key_Space, [this]() { togglePlay(); });
    bindKey(Qt::Key_Left, [this]() { seekToFrame(currentFrame() - 1); });
    bindKey(Qt::Key_Right, [this]() { seekToFrame(currentFrame() + 1); });
    bindKey(Qt::Key_Escape, [this]() { clearIsolation(); });

    // 没有点迹数据前先禁用播放控制（导入完成后 syncPlaybackUi 打开）
    m_playBtn->setEnabled(false);
    m_seekSlider->setEnabled(false);
    m_speedCombo->setEnabled(true);

    // ---- 恢复全局默认参数 ----
    // 左侧侧栏：恢复可见性 + 当前页（0=设置，1=高级）
    setSidePanelPage(setting("point3d.side_page", 0).toInt(),
                     setting("point3d.side_panel", true).toBool());
    m_sideSettings->restoreDefaults();
    syncViewMenuChecks(m_sideSettings->viewMode());

    // 强连续阈值（只用于状态统计）
    m_canvas->setStrongThreshold(setting("point3d.strong_threshold", 0.70).toDouble());

    // 本窗口回放的倍速（只影响本窗口）
    m_speed = qBound(0.01, setting("point3d.play_speed", 100.0).toDouble(), 1.0e6);
    m_speedCombo->setEditText(QString::number(m_speed, 'g', 6));

    const double camYaw = setting("point3d.camera_yaw", 42.0).toDouble();
    const double camPitch = setting("point3d.camera_pitch", 23.0).toDouble();
    const double camZoom = setting("point3d.camera_zoom", 1.0).toDouble();
    const double camPanX = setting("point3d.camera_pan_x", 0.0).toDouble();
    const double camPanY = setting("point3d.camera_pan_y", 0.0).toDouble();
    m_canvas->setCamera(camYaw, camPitch, camZoom, camPanX, camPanY);

    // 航迹选择属于单个窗口：只随窗口会话（point3d.windows）保存，不写全局默认，
    // 否则新开的窗口会莫名继承别的窗口选过的航迹。
    m_restoring = false;
    syncPlaybackUi();
    updatePlaybackUi();
    updateStatus();
}

// ---------------------------------------------------------------------------
//  点迹导入与数据生命周期
// ---------------------------------------------------------------------------
void Point3dWindow::importDetections()
{
    QString dir = setting("point3d.last_dir", QDir::homePath()).toString();
    const QString pattern = setting("point3d.file_pattern", QStringLiteral("detPoint_*.mat")).toString();
    const QString filter = QStringLiteral("MATLAB 数据 (%1);;所有文件 (*)").arg(pattern);
    const QStringList files = QFileDialog::getOpenFileNames(
        this, QStringLiteral("导入点迹数据"), dir, filter);
    if (files.isEmpty())
        return;
    app::setValue(QStringLiteral("point3d.last_dir"), QFileInfo(files.first()).absolutePath());
    loadDetectionFiles(files);
}

void Point3dWindow::loadDetectionFiles(const QStringList &paths)
{
    if (paths.isEmpty())
        return;
    // 导入成功才替换当前帧。先中断计算，保留原数据的最新请求供失败/取消后恢复。
    ++m_continuityVersion;
    if (m_continuityJob)
        m_continuityJob->requestInterruption();
    if (m_job) {
        m_job->requestCancel();
        m_job->wait();
        m_job->deleteLater();
        m_job = nullptr;
    }

    QStringList files;
    QSet<QString> seen;
    for (const QString &p : paths) {
        const QString c = QFileInfo(p).canonicalFilePath();
        const QString key = c.isEmpty() ? p : c;
        if (!seen.contains(key)) {
            seen.insert(key);
            files << key;
        }
    }
    if (files.isEmpty())
        return;

    Point3dImportOptions opt;
    opt.detVariable = setting("point3d.det_variable", QStringLiteral("DetPoint")).toString();
    opt.sysVariable = setting("point3d.syspara_variable", QStringLiteral("sysPara")).toString();
    opt.azimuthField = setting("point3d.azimuth_field", QStringLiteral("az")).toString();
    opt.maxFrames = setting("point3d.max_frames", 0).toInt();
    opt.continuity.frameGap = setting("point3d.continuity_frame_gap", 3).toInt();
    opt.continuity.rangeScale = setting("point3d.continuity_range_scale", 80.0).toDouble();
    opt.continuity.dopplerScale = setting("point3d.continuity_doppler_scale", 10.0).toDouble();
    opt.continuity.azimuthScale = setting("point3d.continuity_azimuth_scale", 6.0).toDouble();

    m_pendingFiles = files;
    m_job = new Point3dImportJob(files, opt, this);
    connect(m_job, &Point3dImportJob::progressChanged, this,
            [this](int pct) { setLoadingUi(true, pct); });
    connect(m_job, &Point3dImportJob::importDone, this, &Point3dWindow::onImportDone);
    setLoadingUi(true, 0);
    m_job->start();
}

void Point3dWindow::onImportDone()
{
    if (sender() != m_job)
        return;
    Point3dImportJob *job = m_job;
    m_job = nullptr;
    if (!job)
        return;
    job->wait();
    setLoadingUi(false, 100);

    if (job->cancelled()) {
        m_status->setText(QStringLiteral("导入已取消"));
        job->deleteLater();
        startPendingContinuity();
        return;
    }
    if (job->dataset().frames.isEmpty()) {
        const QString summary = job->errors().isEmpty()
            ? QStringLiteral("没有解析到有效点迹")
            : job->errors().first();
        m_status->setText(QStringLiteral("导入失败：%1").arg(summary));
        if (!app::testMode())
            QMessageBox::warning(this, QStringLiteral("导入失败"),
                                 job->errors().join(QLatin1Char('\n')));
        job->deleteLater();
        startPendingContinuity();
        return;
    }

    m_data = job->dataset();
    ++m_datasetRevision;
    cancelContinuity();
    setPlaying(false);
    m_canvas->setDataset(&m_data);
    m_pinnedBatch = -1;
    m_canvas->setHighlightedBatch(-1);
    m_files = m_pendingFiles;
    // 尚未手动挑过航迹时，自动从数据库加载时间窗重叠的雷达航迹
    autoLoadMatchingTracks();
    // 重新导入点迹后，已选数据库航迹需要按新帧重新映射 Z 值
    reloadOverlaysFromKeys();
    // 数据变了：各视图的区域区间按新量程夹紧/复位，再套用到画布
    m_sideSettings->revalidateRegions();
    m_sideSettings->loadRegionForCurrentView();
    m_sideSettings->loadAxisRangesForCurrentView();   // 自动量程跟随新数据刷新
    syncPlaybackUi();
    updatePlaybackUi();

    // 持久化文件清单
    QJsonArray arr;
    for (const QString &f : qAsConst(m_files))
        arr.append(f);
    app::setValue(QStringLiteral("point3d.files"),
                  QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact)));

    QString msg = QStringLiteral("已导入 %1 帧，%2 个点，耗时 %3 ms")
                      .arg(m_data.frames.size())
                      .arg([this]() {
                          int n = 0;
                          for (const DetPointFrame &f : qAsConst(m_data.frames))
                              n += f.points.size();
                          return n;
                      }())
                      .arg(job->elapsedMs());
    if (!job->errors().isEmpty())
        msg += QStringLiteral("；%1 个文件失败").arg(job->errors().size());
    m_status->setText(msg);
    job->deleteLater();
    startPendingContinuity();
    emit dataChanged();
}

void Point3dWindow::setLoadingUi(bool loading, int percent)
{
    m_progress->setVisible(loading);
    m_progress->setValue(qBound(0, percent, 100));
    if (m_importAction)
        m_importAction->setEnabled(!loading);
    if (loading)
        m_status->setText(QStringLiteral("正在解析点迹数据… %1%").arg(qBound(0, percent, 100)));
}

void Point3dWindow::updateStatus()
{
    if (m_job)
        return;
    if (isRecomputingContinuity()) {
        m_status->setText(QStringLiteral("连续性重算中…"));
        return;
    }
    if (m_continuityStartFailed) {
        m_status->setText(QStringLiteral("连续性重算线程启动失败，请重新调整参数重试"));
        return;
    }
    if (m_data.frames.isEmpty())
        return;                       // 保留导入完成/失败时的提示文字
    QString text = m_canvas->statusText();
    const QSet<int> isolated = m_canvas->isolatedBatches();
    if (!isolated.isEmpty())
        text += QStringLiteral(" | 单独显示 %1 条（Esc/点空白返回全部）").arg(isolated.size());
    if (m_skippedTracks > 0)
        text += QStringLiteral(" | %1 条航迹与点迹时间不匹配已忽略").arg(m_skippedTracks);
    if (m_sideSettings && m_sideSettings->regionAppliedForView(m_canvas->viewMode()))
        text += QStringLiteral(" | 区域筛选已应用");
    m_status->setText(text);
}

void Point3dWindow::setHighlightedBatch(int batchNo)
{
    m_canvas->setHighlightedBatch(batchNo);
    updateStatus();
}

int Point3dWindow::highlightedBatch() const
{
    return m_canvas->highlightedBatch();
}

void Point3dWindow::setCurrentFrame(int index)
{
    m_canvas->setCurrentFrame(index);
    syncPlaybackUi();
    updateStatus();
}

void Point3dWindow::cancelImport()
{
    if (m_job)
        m_job->requestCancel();
}

// 连续性参数改动后（防抖）按新参数重算当前数据，点的大小/透明度立刻跟着变
void Point3dWindow::recomputeContinuityNow(const ContinuityConfig &cfg)
{
    if (m_data.frames.isEmpty() && !m_job)
        return;
    cancelContinuity();
    m_continuityConfig = cfg;
    m_continuityDataRevision = m_datasetRevision;
    m_continuityPending = true;
    startPendingContinuity();
}

void Point3dWindow::cancelContinuity()
{
    ++m_continuityVersion;
    m_continuityPending = false;
    m_continuityStartFailed = false;
    if (m_continuityJob)
        m_continuityJob->requestInterruption();
}

void Point3dWindow::startPendingContinuity()
{
    if (!m_continuityPending || m_job || m_continuityJob)
        return;
    if (m_data.frames.isEmpty() || m_continuityDataRevision != m_datasetRevision) {
        m_continuityPending = false;
        return;
    }
    auto *job = new Point3dContinuityJob(m_data.frames, m_continuityConfig, this);
    m_continuityJob = job;
    const quint64 version = m_continuityVersion;
    QPointer<Point3dWindow> window(this);
    connect(job, &QThread::finished, this, [window, job, version]() {
        if (!window || window->m_continuityJob != job)
            return;
        job->wait();
        window->m_continuityJob = nullptr;
        const bool applied = version == window->m_continuityVersion
                          && window->m_continuityDataRevision == window->m_datasetRevision;
        if (applied) {
            window->m_continuityPending = false;
            window->m_data.frames.swap(job->frames);
            ++window->m_datasetRevision;
            window->m_canvas->update();
        }
        job->deleteLater();
        window->startPendingContinuity();
        window->updateStatus();
        if (applied) {
            emit window->continuityRecomputed();
            if (window)
                emit window->dataChanged();
        }
    }, Qt::QueuedConnection);
#ifdef RADARVIEW_WITH_SELFTEST
    if (m_failNextContinuityStart)
        m_failNextContinuityStart = false;
    else
#endif
        job->start();
    // Qt 5 的 start() 无返回值，创建失败也不发 finished。极小数据可能已正常算完。
    if (!job->isRunning() && !job->enteredRun.loadAcquire()) {
        m_continuityJob = nullptr;
        m_continuityPending = false;
        m_continuityStartFailed = true;
        delete job;
    }
    updateStatus();
}

// 顶部「设置」「高级」：展开对应页；再点同一个按钮或 show=false 时收起
void Point3dWindow::setSidePanelPage(int page, bool show)
{
    m_sideStack->setCurrentIndex(qBound(0, page, 1));
    m_sidePanel->setVisible(show);
    const bool visible = !m_sidePanel->isHidden();
    const bool settingsActive = visible && m_sideStack->currentIndex() == 0;
    m_settingsBtn->setChecked(settingsActive);
    m_advancedBtn->setChecked(visible && m_sideStack->currentIndex() == 1);
    m_sideSettings->setPanelActive(settingsActive);
    if (!m_restoring) {
        if (!visible)
            m_canvas->setRegionBox(Point3dRegion());
        else if (settingsActive) {
            m_sideSettings->loadRegionForCurrentView();
            m_sideSettings->loadAxisRangesForCurrentView();
        }
        app::setValue(QStringLiteral("point3d.side_panel"), visible);
        app::setValue(QStringLiteral("point3d.side_page"), m_sideStack->currentIndex());
    }
}

// 操作教程：非模态，方便一边看一边在画布上试；已打开时只前置
void Point3dWindow::showHelp()
{
    if (m_helpDialog) {
        m_helpDialog->show();
        m_helpDialog->raise();
        m_helpDialog->activateWindow();
        return;
    }
    QDialog *dlg = createPoint3dHelpDialog(this);
    m_helpDialog = dlg;
    connect(dlg, &QObject::destroyed, this, [this]() { m_helpDialog = nullptr; });
    dlg->show();
}

void Point3dWindow::exportCanvasImage()
{
    const QString dir = setting("point3d.last_dir", QDir::homePath()).toString();
    const QString def = QDir(dir).filePath(
        QStringLiteral("point3d_%1.png")
            .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss"))));
    QString path = QFileDialog::getSaveFileName(this, QStringLiteral("导出当前画面"), def,
                                                QStringLiteral("PNG 图片 (*.png)"));
    if (path.isEmpty())
        return;
    if (!path.endsWith(QLatin1String(".png"), Qt::CaseInsensitive))
        path += QStringLiteral(".png");
    if (m_canvas->grab().save(path)) {
        app::setValue(QStringLiteral("point3d.export_file"), path);
        m_status->setText(QStringLiteral("已导出画面：%1").arg(path));
    } else if (!app::testMode()) {
        QMessageBox::warning(this, QStringLiteral("导出失败"),
                             QStringLiteral("无法写入：%1").arg(path));
    }
}

void Point3dWindow::saveSettings()
{
    if (m_restoring)
        return;
    double yaw = 0, pitch = 0, zoom = 0, panX = 0, panY = 0;
    m_canvas->camera(&yaw, &pitch, &zoom, &panX, &panY);
    app::setValue(QStringLiteral("point3d.camera_yaw"), yaw);
    app::setValue(QStringLiteral("point3d.camera_pitch"), pitch);
    app::setValue(QStringLiteral("point3d.camera_zoom"), zoom);
    app::setValue(QStringLiteral("point3d.camera_pan_x"), panX);
    app::setValue(QStringLiteral("point3d.camera_pan_y"), panY);
    app::setValue(QStringLiteral("point3d.window_geometry"), saveGeometry());
}

void Point3dWindow::closeEvent(QCloseEvent *e)
{
    cancelContinuity();
    if (m_continuityJob) {
        m_continuityJob->wait();
        m_continuityJob->deleteLater();
        m_continuityJob = nullptr;
    }
    disconnect(m_sideAdvanced, &Point3dAdvancedPanel::continuityConfigChanged,
               this, &Point3dWindow::recomputeContinuityNow);
    if (m_job) {
        m_job->requestCancel();
        m_job->wait();
        m_job->deleteLater();
        m_job = nullptr;
    }
    saveSettings();
    m_sideSettings->flushAxisRanges();
    app::flushSettings();
    emit closed();
    QWidget::closeEvent(e);
}
