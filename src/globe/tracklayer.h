#ifndef TRACKLAYER_H
#define TRACKLAYER_H

#include <QOpenGLFunctions>
#include <QMatrix4x4>
#include <QColor>
#include <QHash>
#include <QPointF>
#include <QSet>
#include <QSize>
#include <QSizeF>
#include <QString>
#include <QVector>
#include <QVector2D>
#include <QVector3D>
#include <QVector4D>
#include <functional>

#include "track.h"

class QOpenGLShaderProgram;
class TrackStore;

// 航迹图层：所有航迹平铺在固定高度，宽线在顶点着色器里按屏幕像素展开
// （ANGLE 不支持 glLineWidth > 1，所以不用 GL_LINES）。
// 静态线段按「导入文件」分组上传，每组一种颜色，组内按 65535 顶点切批（ES2 只有 16 位索引）。
// 回放时每个顶点带线段结束时刻，着色器按时间窗口裁剪；航迹头部插值段和端点由 CPU 每帧生成。
// 悬停的航迹再用红色宽线叠画一遍；单独显示时只画该航迹自己的一份批次。
class TrackLayer
{
public:
    static const double kAltitudeM;     // 所有航迹的显示高度

    TrackLayer();
    ~TrackLayer();

    // 需在 GL 上下文当前时调用
    bool initialize(QOpenGLFunctions *gl);
    void cleanup();
    void draw(const QMatrix4x4 &mvp, const QSize &viewportPx, float dpr);
    // 相机位置（场景单位）。航迹贴地绘制且关闭了深度测试，地球背面的遮挡
    // 由着色器按 dot(p, eye-p) > 0 剔除，每帧绘制前必须设一次。
    void setEye(const QVector3D &eye) { m_eye = eye; }

    // 场景坐标系是否是 GCJ-02（高德底图）。数据本身永远是 WGS84，
    // 这里只决定「生成顶点时要不要先加偏移」，切换底图时调用，会触发重建。
    void setSceneGcj(bool on);
    bool sceneGcj() const { return m_sceneGcj; }

    // 雷达航迹点列模式（平滑 / 关联 / 预测）：一次导入后即时切换，触发静态/动态/拾取缓存重建
    void setRadarPointMode(RadarPointMode mode);
    RadarPointMode radarPointMode() const { return m_radarMode; }

    // 数据与显示状态（任何时候都可调用，下次 draw 时生效）
    void setStore(const TrackStore *store);
    void setGroupVisible(const QString &groupKey, bool visible);
    bool isGroupVisible(const QString &groupKey) const;
    void setReplay(bool active, qint64 timeMs);
    void setTrailSeconds(double seconds);   // <= 0 表示显示全部历史
    bool isReplayActive() const { return m_replay; }
    qint64 replayTimeMs() const { return m_replayTime; }
    double trailSeconds() const { return m_trailSeconds; }

    // 绘制属性（SettingsPanel）：全局线宽（像素）与按数据源的端点圆球缩放
    void setLineWidthPx(float fullPx) { m_lineWidthPx = fullPx; }
    float lineFullWidthPx() const { return m_lineWidthPx; }
    void setDotScale(TrackSource s, double scale);
    double dotScale(TrackSource s) const { return m_dotScale.value(int(s), 1.0); }
    // 文件/数据源级颜色覆盖：地图右键「设置颜色」改的是该航迹所属文件（数据源）的全部航迹
    void setFileColorOverride(const QString &key, const QColor &color);

    // 航迹着色模式：默认按数据源文件统一配色（兼容 CLAUDE.md 约定），可切换为按航迹批号分色
    enum class TrackColorMode { ByFile = 0, ByTrack = 1 };
    void setColorMode(TrackColorMode mode);
    TrackColorMode colorMode() const { return m_colorMode; }
    static QColor trackBatchColor(const Track &t);

    // 交互：参数为 TrackStore::tracks() 的下标，-1 表示无
    void setHoveredTrack(int index);
    int hoveredTrack() const { return m_hoverTrack; }
    void setIsolatedTrack(int index);       // 单独显示该航迹（不受分组显隐影响）
    int isolatedTrack() const;
    void setIsolatedTracks(const QSet<int> &indices);   // 多选隔离对比（空=全部，大小1等价单条隔离）
    const QSet<int> &isolatedTracks() const { return m_isoTracks; }
    // 门限沙盒弱化显示：被 mute 的疑假航迹以低透明度暗灰红线绘制；空集合走原高效路径零性能开销
    void setMutedTracks(const QSet<int> &indices);
    const QSet<int> &mutedTracks() const { return m_mutedTracks; }
    // 显示集合（RadarView displayTracks）：mask[i] 为 false 的航迹不画也不拾取；空表示全部
    void setTrackMask(const QVector<bool> &mask);
    bool isTrackShown(int index) const { return trackShown(index); }
    // 只看显示集合和单独显示（不看状态栏的数据源显隐），即 RadarView displayTracks
    bool isTrackShownIgnoringGroups(int index) const;
    // 时间筛选：只画窗口内的点和两端都在窗口内的线段（RadarView useTrackFilter 第 3 步）
    void setTimeFilter(bool active, qint64 minMs, qint64 maxMs);
    // 显示所有对应点迹的航迹（下标）
    void setPointDotTracks(const QVector<int> &indices);
    void setPointDotPx(float px) { m_ptDotPx = px; }
    float pointDotPx() const { return m_ptDotPx; }
    int pointDotCount() const;                         // 上一帧画出的点迹数
    // 屏幕上离 pos 最近的点迹（阈值 max(点径 + 30, 60) px），返回 true 并给出航迹下标和点下标
    // 只在 track 这条航迹的点迹里找（与 RadarView 一致：先拾取到航迹，再找它的点迹）
    bool pickPointDot(const QMatrix4x4 &mvp, const QVector3D &eye, const QSizeF &viewport,
                      const QPointF &pos, int track, int *pointIndex) const;
    bool hasPointDots(int track) const;
    QColor pointDotColor(int track) const;   // 已构建的点迹颜色

    // 上一帧各显示航迹的端点位置（回放时为插值位置），供标签绘制
    struct EndPoint {
        int track;
        double lon, lat;
        EndPoint(int t = -1, double lo = 0.0, double la = 0.0) : track(t), lon(lo), lat(la) {}
    };
    const QVector<EndPoint> &endpoints() const { return m_endpoints; }
    QColor trackColor(int index) const;

    // 屏幕拾取：返回离 pos 不超过 tolPx 的最近可见航迹，没有返回 -1。
    // viewport 与 pos 同为逻辑像素；只在 CPU 上计算，不需要 GL 上下文
    int pick(const QMatrix4x4 &mvp, const QVector3D &eye, const QSizeF &viewport,
             const QPointF &pos, float tolPx) const;

    QString shaderLog() const { return m_log; }
    bool isReady() const { return m_lineProg && m_dotProg; }
    int segmentCount() const { return m_segments; }   // 已上传的静态线段数
    bool needsUploadRetry() const { return m_uploadRetry; }
    QString uploadWarning() const;
    void retryFailedUploads();
#ifdef RADARVIEW_WITH_SELFTEST
    enum class UploadForTest { Geometry, Index, Dynamic };
    void setForceUploadFailureForTest(bool on, int successfulUploads = 0, UploadForTest kind = UploadForTest::Geometry);
#endif
    quint64 builtVersion() const { return m_builtVersion; }
    quint64 staticRebuildCount() const { return m_staticRebuilds; } // 累计重建的文件组数
    quint64 groupRebuildCount(const QString &key) const { return m_groupRebuilds.value(key); }
    quint64 pointDotUploadCount() const { return m_ptDotUploads; }
    qint64 groupBaseTime(const QString &key) const;
    quint64 pickRebuildCount() const { return m_pickRebuilds; }
    int cachedPickTrackCount() const { return m_pick.size(); }
    int liveGeometryBuffers() const { return m_liveGeometryBuffers; }
    int peakGeometryBuffers() const { return m_peakGeometryBuffers; }
    int visibleTrackCount() const { return m_visibleTracks; }   // 上一帧显示端点的航迹数
    bool hoverDrawn() const { return m_hoverDrawn; }  // 上一帧是否画了悬停高亮

private:
    struct Batch { GLuint vbo = 0; int indexCount = 0; };
    // C++11 里带默认成员初始值的结构体不是聚合体，不能花括号初始化，所以显式写构造函数
    struct GroupRange {   // 动态缓冲中某段四边形的范围
        int first, count;
        GroupRange(int f = 0, int c = 0) : first(f), count(c) {}
    };
    struct Piece {        // 某条航迹在静态批次中的一段
        int batch, first, count;
        Piece(int b = 0, int f = 0, int c = 0) : batch(b), first(f), count(c) {}
    };
    struct Group {
        QString key;
        TrackSource source = TrackSource::Adsb;
        QColor color;
        float alpha = 0.88f;
        float radiusPx = 6.0f;
        bool visible = true;
        bool ready = false;
        int uploadFailures = 0;
        QVector<int> dotSlots;         // 此组要发布的点迹，含等待上传项
        QVector<int> members;          // 组内顺序与 pieces 一一对应
        QVector<QVector<Piece>> pieces;
        QVector<Batch> batches;        // Piece::batch 是组内下标
        qint64 baseTime = 0;           // 该组当前点列的最早时刻（空组为 0）
    };
    // 拾取缓存：与静态线段相同的折线顶点（含细分点）、每个顶点所属线段的结束时刻、包围盒
    struct PickTrack {
        QVector<TrackPoint> input;     // 隐式共享，换点列时仅重投影变化的航迹
        QVector<QVector3D> pos;
        QVector<qint64> t;
        QVector<qint64> t0;     // 所在线段的开始时刻（时间筛选用）
        QVector3D bmin, bmax;
    };

    // WGS84 经纬度 + 高度 → 场景坐标（按需做 GCJ 偏移）。
    // 所有顶点/拾取缓存/端点都必须走这里，否则坐标系一换就会出现半套偏移。
    QVector3D scenePos(double lonDeg, double latDeg, double altM) const;
    const QVector<TrackPoint> &trackPoints(const Track &t) const { return t.pointsForMode(m_radarMode); }

    void syncStaticGroups();
    void uploadPendingGroups();
    bool rebuildGroup(Group &group);
    void releaseBatches(Group &group);
    bool uploadBuffer(GLuint &buffer, GLenum target, const void *data, qintptr bytes, GLenum usage);
    GLuint uploadGeometry(const void *data, qintptr bytes);
    bool ensureQuadIndices();
    void deleteGeometryBuffer(GLuint vbo);
    const QVector<Piece> &trackPieces(int i) const { return m_groups[m_trackGroup[i]].pieces[m_trackSlot[i]]; }
    void rebuildDynamic();
    int groupIndex(const QString &key) const;
    bool trackShown(int index) const;
    void ensurePickCache() const;

    QOpenGLFunctions *m_gl = nullptr;
    QOpenGLShaderProgram *m_lineProg = nullptr;
    QOpenGLShaderProgram *m_dotProg = nullptr;
    QString m_log;
    int m_uLineMvp = -1, m_uLineViewport = -1, m_uLineHalfWidth = -1, m_uLineWindow = -1, m_uLineColor = -1;
    int m_uDotMvp = -1, m_uDotViewport = -1, m_uDotRadius = -1, m_uDotColor = -1;
    int m_uLineEye = -1, m_uDotEye = -1;
    QVector3D m_eye;                     // 相机位置（场景单位），供着色器剔除地球背面

    bool m_sceneGcj = false;
    RadarPointMode m_radarMode = RadarPointMode::Smooth;
    const TrackStore *m_store = nullptr;
    bool m_uploadRetry = false, m_groupsPending = true;
    QMatrix4x4 m_lastMvp;
    QSize m_lastViewport;
#ifdef RADARVIEW_WITH_SELFTEST
    UploadForTest m_injectedUpload = UploadForTest::Geometry;
    int m_uploadsBeforeFailure = -1;
#endif
    int m_indexFailures = 0, m_dynamicFailures = 0;
    QString m_pausedGroupWarning;
    quint64 m_inputVersion = ~quint64(0);
    quint64 m_builtVersion = ~quint64(0);
    bool m_builtSceneGcj = false;
    RadarPointMode m_builtRadarMode = RadarPointMode::Smooth;
    QVector<Track> m_builtTracks;        // Qt 隐式共享快照，识别 Store 的纯颜色版本变化
    QVector<Group> m_groups;
    QHash<QString, bool> m_hidden;       // 被用户隐藏的组（重建后保持）
    QVector<int> m_trackGroup;           // 每条航迹所属组
    QVector<int> m_trackSlot;            // 每条航迹在组内的位置
    QVector<QString> m_trackKeys;        // 当前下标到稳定的 Track::key 的映射
    int m_segments = 0;
    int m_liveGeometryBuffers = 0, m_peakGeometryBuffers = 0;
    quint64 m_staticRebuilds = 0;
    QHash<QString, quint64> m_groupRebuilds;

    GLuint m_quadIbo = 0;                // 所有四边形共用的索引缓冲
    // 动态部分：头部插值段（线）+ 端点（点）
    GLuint m_headVbo = 0, m_dotVbo = 0;
    QVector<GroupRange> m_headRanges, m_dotRanges;
    bool m_dynamicDirty = true;
    int m_visibleTracks = 0;

    bool m_replay = false;
    qint64 m_replayTime = 0;
    float m_lineWidthPx = 3.0f;   // 全局线宽（SettingsPanel）
    double m_trailSeconds = 0.0;
    QHash<int, double> m_dotScale;   // 按数据源下标的端点圆球缩放（默认 1.0）
    QHash<QString, QColor> m_fileColor;  // 导入时框选的颜色 + 右键「设置颜色」覆盖，优先于文件默认色

    void ensureRanges() const;
    void syncPointDots();

    // 时间筛选
    bool m_filterOn = false;
    qint64 m_filterMin = 0, m_filterMax = 0;
    mutable QVector<int> m_lo, m_hi;              // 每条航迹窗口内的点下标范围
    mutable quint64 m_rangeVersion = ~quint64(0);

    // 点迹
    struct DotTrack {
        QString key;
        int track = -1, firstPoint = 0, count = 0;
        GLuint vbo = 0;
        QVector<TrackPoint> input;
        QVector<qint64> t;
        QVector<QVector3D> pos;
    };
    bool uploadPointDot(DotTrack &dot);
    int dotShownCount(const DotTrack &d) const;
    QVector<QString> m_ptDotKeys;
    QVector<DotTrack> m_ptDots;
    quint64 m_ptDotUploads = 0;
    bool m_ptDotsGcj = false;
    bool m_ptDotsDirty = true;
    float m_ptDotPx = 7.0f;
    int m_ptDotsDrawn = 0;
    QVector<EndPoint> m_endpoints;
    int m_uLineFilter = -1;

    // 显示集合不是整组时，按组记下要画的连续片段（相邻航迹的片段合并成一次绘制）
    QVector<bool> m_mask;
    QVector<bool> m_groupFull;
    QVector<QVector<Piece>> m_groupPieces;
    bool m_rangesDirty = true;
    void rebuildDrawRanges();

    // 悬停 / 单独显示 / 多选隔离：直接复用静态批次里该航迹的那几段，不另外上传
    int m_hoverTrack = -1;
    QSet<int> m_isoTracks;
    QSet<int> m_mutedTracks;
    TrackColorMode m_colorMode = TrackColorMode::ByFile;
    GroupRange m_hoverHead;                  // 悬停航迹在动态缓冲中的头部段
    int m_hoverDot = -1;                     // 悬停航迹在动态缓冲中的端点序号
    QVector<int> m_dotTracks;                // m_dotVbo 中每个端点对应的航迹下标（按批号分色用）
    struct TrackHeadSpan {
        int track, first, count;
        TrackHeadSpan(int t = -1, int f = 0, int c = 0) : track(t), first(f), count(c) {}
    };
    QVector<TrackHeadSpan> m_headSpans;      // m_headVbo 中每条航迹对应的头部段范围
    bool m_hoverDrawn = false;

    mutable QHash<QString, PickTrack> m_pick;
    mutable quint64 m_pickRebuilds = 0;
    mutable quint64 m_pickVersion = ~quint64(0);
};

#endif // TRACKLAYER_H
