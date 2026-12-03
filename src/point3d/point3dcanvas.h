#ifndef POINT3DCANVAS_H
#define POINT3DCANVAS_H

#include <QColor>
#include <QLineF>
#include <QPair>
#include <QRectF>
#include <QSet>
#include <QVector>
#include <QWidget>

#include <limits>

#include "point3dtypes.h"

class QMouseEvent;
class QWheelEvent;

// 点迹三维画布：纯 QPainter 正交投影散点 + 航迹叠加 + 色标条 + 悬停提示。
// 数据由外部持有（setDataset 只保存指针），每次重绘实时取。
class Point3dCanvas : public QWidget
{
    Q_OBJECT
public:
    explicit Point3dCanvas(QWidget *parent = nullptr);

    void setDataset(const Point3dDataset *data);
    const Point3dDataset *dataset() const { return m_data; }
    // 数据集内容变化（如航迹叠加变化）后重算坐标范围，不重置当前帧
    void refreshLimits();

    void setCurrentFrame(int index);          // 0 基
    int currentFrame() const { return m_current; }

    void setWindowLength(int len);            // 0 = 全部
    int windowLength() const { return m_windowLength; }

    void setViewMode(Point3dViewMode mode);
    Point3dViewMode viewMode() const { return m_viewMode; }

    void setTrackSource(Point3dTrackSource source);
    Point3dTrackSource trackSource() const { return m_trackSource; }

    void setShowDetections(bool on);
    bool showDetections() const { return m_showDetections; }
    void setShowTracks(bool on);
    bool showTracks() const { return m_showTracks; }
    void setShowLabels(bool on);
    bool showLabels() const { return m_showLabels; }

    void setHighlightedBatch(int batchNo);    // -1 = 无高亮
    int highlightedBatch() const { return m_highlightedBatch; }

    // 只显示这些批次号的叠加航迹（地图单独显示/筛选联动）；空集合 = 全部显示
    void setIsolatedBatches(const QSet<int> &batches);
    QSet<int> isolatedBatches() const { return m_isolatedBatches; }

    // 侧栏勾选列表中取消勾选的航迹键（与临时独显解耦）
    void setHiddenTrackKeys(const QSet<QString> &keys);
    QSet<QString> hiddenTrackKeys() const { return m_hiddenTrackKeys; }

    void setTrackLineWidth(double w);
    double trackLineWidth() const { return m_trackLineWidth; }
    void setPointScale(double s);             // 点迹尺寸倍数
    double pointScale() const { return m_pointScale; }
    void setLabelScale(double s);             // 航迹数字标签字号倍数
    double labelScale() const { return m_labelScale; }
    void setHoverTextScale(double s);         // 悬停信息浮窗字号倍数
    double hoverTextScale() const { return m_hoverTextScale; }
    // 强连续阈值：只用于统计"强连续点"数量（对应 MATLAB StrongContinuityThreshold）
    void setStrongThreshold(double v);
    double strongThreshold() const { return m_strongThreshold; }
    int lastStrongCount() const { return m_lastStrongCount; }
    // 色标（SNR）映射范围：两个都是 NaN 表示按数据自动取 min/max
    void setSnrRange(double lo, double hi);
    double effectiveSnrMin() const;
    double effectiveSnrMax() const;

    // 区域筛选：valid 时按该长方体裁剪数据，并把它当作视图范围（放大到框内）
    void setRegionFilter(const Point3dRegion &r);
    Point3dRegion regionFilter() const { return m_region; }
    // 待应用的候选框：只画线框，不裁剪数据
    void setRegionBox(const Point3dRegion &r);
    Point3dRegion regionBox() const { return m_regionBox; }
    Point3dRegion regionExtent() const;       // 当前视图三个轴的数据量程

    // 三轴显示量程（MATLAB XLim/YLim/ZLim）：每个三轴视图各存一套，默认自动跟随数据/区域筛选。
    // 悬停刻度轴滚轮=只缩放该轴，拖动刻度=平移该轴，双击刻度=该轴恢复自动。
    Point3dAxisRange axisRange(Point3dViewMode mode, int axis) const;
    void setAxisRange(Point3dViewMode mode, int axis, const Point3dAxisRange &r);
    Point3dAxisRanges axisRanges(Point3dViewMode mode) const;
    void setAxisRanges(Point3dViewMode mode, const Point3dAxisRanges &r);
    void resetAxisRanges(Point3dViewMode mode);          // 三轴全部恢复自动
    QPair<double, double> effectiveAxisRange(int axis) const;  // 当前视图实际显示区间
    QLineF axisRulerSegment(int axis);                   // 刻度轴在屏幕上的线段（自检/交互）

    void setCamera(double yaw, double pitch, double zoom,
                   double panX = 0.0, double panY = 0.0);
    void camera(double *yaw, double *pitch, double *zoom,
                double *panX = nullptr, double *panY = nullptr) const;
    void resetCamera();

    int visiblePointCount() const { return m_lastVisibleCount; }
    int visibleFrameCount() const;
    int visibleTrackCount() const { return m_lastVisibleTracks; }   // 已绘制（点源过滤后）的叠加航迹数
    QPointF trackHead(int index) const;       // 已绘制航迹的头部屏幕坐标（自检/诊断用）
    int trackBatchNo(int index) const;        // 已绘制航迹的批次号
    QRectF plotRect() const;                  // 三维绘图区
    QRectF colorBarRect() const;              // 色标条（紧贴立方体右侧）
    QString statusText() const;               // 顶部统计文字

signals:
    void trackFocusChanged(int batchNo, TrackSource source, qint64 t0, qint64 t1);
    void trackActivated(int batchNo, TrackSource source, qint64 t0, qint64 t1);
    void trackClicked(int batchNo, TrackSource source, qint64 t0, qint64 t1);  // 左键单击某条航迹
    void emptyClicked();          // 左键单击空白区域（无拖拽）
    void cameraChanged();
    void axisRangesChanged();     // 三轴量程被滚轮/拖拽/双击/面板修改
    void hoverChanged();
    void statsChanged();          // 重绘后统计文字变化（供窗口状态栏刷新）

protected:
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void mouseReleaseEvent(QMouseEvent *) override;
    void mouseDoubleClickEvent(QMouseEvent *) override;
    void wheelEvent(QWheelEvent *) override;
    void leaveEvent(QEvent *) override;

private:
    struct ProjectedPoint {
        QPointF screen;
        float radius = 0.0f;
        int frame = 0;
        int point = 0;
        double depth = 0.0;
    };
    struct ProjectedTrack {
        int track = -1;
        int batchNo = 0;
        TrackSource source = TrackSource::Radar;
        qint64 t0 = 0, t1 = 0;
        QVector<QPointF> polyline;
        QPointF head;
        QRectF labelRect;
    };
    struct Limits {
        double xmin = 0.0, xmax = 1.0, ymin = 0.0, ymax = 1.0;
    };
    struct EffectiveLimits {
        double x0 = 0.0, x1 = 1.0, y0 = 0.0, y1 = 1.0, z0 = 0.0, z1 = 1.0;
    };
    struct RulerHit {
        int axis = -1;      // 0=X 1=Y 2=Z，-1=未命中
        double t = 0.0;     // 沿刻度轴的 0..1 位置
    };
    struct Camera {
        double yaw = 42.0, pitch = 23.0, zoom = 1.0;
    };
    struct Basis {
        double ex = 0.0, ey = 0.0, ez = 0.0;   // 相机方向
        double rx = 1.0, ry = 0.0, rz = 0.0;   // 屏幕右
        double ux = 0.0, uy = 1.0, uz = 0.0;   // 屏幕上
        double scale = 100.0, cx = 0.0, cy = 0.0;
    };

    void rebuildLimits();
    void updateBasis(const QRectF &plot);
    void baseAxisRange(int axis, double *lo, double *hi) const;
    void baseZRange(double *lo, double *hi) const;
    void refreshEffectiveLimits();
    void applyManualAxisRange(int axis, double lo, double hi);
    void zoomAxisAt(int axis, double t, double factor);
    void zoomAllAxes(double factor);
    RulerHit rulerAt(const QPointF &pos);
    double axisTAt(int axis, const QPointF &pos) const;
    void zRange(double *lo, double *hi) const;
    double normalizedX(double x) const;
    double normalizedY(double y) const;
    double normalizedZ(double z, double zlo, double zhi) const;
    QPointF project(double nx, double ny, double nz, double *depth = nullptr) const;
    void drawGridAndAxes(QPainter &p, const QRectF &plot, double zlo, double zhi);
    void drawAxisTicks(QPainter &p, double zlo, double zhi);
    void drawDetections(QPainter &p, double zlo, double zhi);
    void drawTracks(QPainter &p, double zlo, double zhi);
    void drawHover(QPainter &p);
    void drawRegionBox(QPainter &p, double zlo, double zhi);
    void drawColorBar(QPainter &p, const QRectF &plot);
    void drawTitle(QPainter &p, const QRectF &plot, double zlo, double zhi);
    int hitTrack(const QPointF &pos) const;

    const Point3dDataset *m_data = nullptr;
    int m_current = 0;
    int m_windowLength = 0;           // 0 = 全部
    Point3dViewMode m_viewMode = Point3dViewMode::RVF;
    Point3dTrackSource m_trackSource = Point3dTrackSource::Auto;
    bool m_showDetections = true;
    bool m_showTracks = true;
    bool m_showLabels = true;
    int m_highlightedBatch = -1;
    QSet<int> m_isolatedBatches;
    QSet<QString> m_hiddenTrackKeys;
    double m_trackLineWidth = 2.0;
    double m_pointScale = 1.0;
    double m_labelScale = 1.0;
    double m_hoverTextScale = 1.0;
    double m_strongThreshold = 0.70;
    int m_lastStrongCount = 0;
    double m_snrLo = std::numeric_limits<double>::quiet_NaN();
    double m_snrHi = std::numeric_limits<double>::quiet_NaN();
    Point3dRegion m_region;       // 已应用的区域筛选（裁剪 + 当作视图范围）
    Point3dRegion m_regionBox;    // 待应用的候选框（只画）
    Point3dAxisRanges m_axisRanges[3];   // 三个视图各自的 X/Y/Z 显示量程
    EffectiveLimits m_eff;        // 本次绘制实际使用的显示量程（auto + 手动合成）

    int m_rulerDrag = -1;         // 正在拖动刻度缩放的是哪个轴
    double m_rulerDragStartT = 0.0;
    Point3dAxisRanges m_rulerDragStart;   // 拖动开始时的量程（用于增量平移）

    Camera m_cam;
    double m_panX = 0.0, m_panY = 0.0;   // 平移偏移（屏幕像素，叠加到投影中心）
    Basis m_basis;
    Limits m_limits[3];

    bool m_dragging = false;
    Qt::MouseButton m_dragButton = Qt::NoButton;   // 左键=旋转，右键=平移
    QPoint m_lastMouse;
    QPoint m_pressPos;
    bool m_movedSincePress = false;
    int m_pressTrack = -1;            // 按下时命中的航迹（松开判定为单击用）
    int m_hoverPoint = -1;            // m_projected 下标
    int m_hoverTrack = -1;            // m_tracks 下标
    int m_lastVisibleCount = 0;
    int m_lastVisibleTracks = 0;

    QVector<ProjectedPoint> m_projected;
    QVector<ProjectedTrack> m_tracks;
    QString m_lastStatusText;
};

#endif // POINT3DCANVAS_H
