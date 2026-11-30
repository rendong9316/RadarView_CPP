#include "tracklayer.h"
#include "crs.h"
#include "track.h"
#include "geo.h"

#include <QOpenGLContext>
#include <QOpenGLShaderProgram>
#include <cstddef>
#include <QtMath>
#include <algorithm>
#include <cmath>
#include <limits>

// 航迹贴地：抬高 0，视差严格为零（航迹与底图完全重合）。
// 不被瓦片遮挡靠两件事：绘制时关掉深度测试 + 着色器里按地平线精确剔除背面。
// 不能靠"抬到 10km 压过深度"——那样近距离视差极大：20km 视高时屏上错位上百像素。
const double TrackLayer::kAltitudeM = 0.0;

namespace {

const int kQuadsPerBatch = 16384;            // 16384 * 4 = 65536 个顶点，正好用满 16 位索引
const int kMaxUploadAttempts = 2;
struct LineVertex {
    GLfloat p0[3], p1[3];
    GLshort endBlock[4], startBlock[4], cornerMs[2];
};
const int kDotStride = 5;                    // pos(3) corner(2)
const double kMaxPieceDeg = 0.5;             // 长线段按此角度细分，避免弦线钻进地面
const float kLineHalfWidthPx = 1.0f;         // 线宽 2px
const float kHoverHalfWidthPx = 2.5f;        // 悬停线宽 5px（与 RadarView HOVER_WIDTH 一致）
const float kHoverDotScale = 1.6f;           // 悬停端点放大倍数
const QVector4D kHoverColor(1.0f, 0.2f, 0.2f, 1.0f);   // #ff3333
const QVector4D kMutedColor(0.55f, 0.25f, 0.28f, 0.22f); // 门限沙盒弱化暗红灰

// 线段四边形：每个顶点都带两个端点，着色器在屏幕空间算法线并沿 side 方向展开
const char *const kLineVs = R"(
attribute vec3 a_p0;
attribute vec3 a_p1;
attribute vec4 a_endBlock;
attribute vec4 a_startBlock;
attribute vec2 a_cornerMs;
uniform mat4 u_mvp;
uniform vec2 u_viewport;        // 视口像素尺寸
uniform vec2 u_halfWidth;       // x: 线宽一半, y: 含抗锯齿余量
uniform vec4 u_window[3];          // 回放显示的时间窗口（按线段结束时刻）
uniform vec4 u_filter[3];          // 时间筛选：线段两端都要落在窗口内
uniform vec3 u_eye;             // 相机位置（场景单位），用于地平线背面剔除
varying float v_edge;
varying float v_hw;             // 线宽一半，经 varying 传给片元（uniform 两段精度不同时 ES2 链接会失败）
bool earlier(vec4 block, float ms, vec4 other, float otherMs)
{
    if (block.x != other.x) return block.x < other.x;
    if (block.y != other.y) return block.y < other.y;
    if (block.z != other.z) return block.z < other.z;
    if (block.w != other.w) return block.w < other.w;
    return ms < otherMs;
}
void main()
{
    vec2 ms = abs(a_cornerMs) - 1.0;
    v_hw = u_halfWidth.x;
    vec4 c0 = u_mvp * vec4(a_p0, 1.0);
    vec4 c1 = u_mvp * vec4(a_p1, 1.0);
    v_edge = 0.0;
    // 贴着地表画，深度测试已关，地球背面的遮挡改由这里判断：
    // dot(p, eye-p) > 0 即"相机在 p 点的切平面外侧"，对球面与地平线判据完全等价。
    // 两端任一在背面就整段剔除——半段留着会拉出细长的三角形。
    if (earlier(a_endBlock, ms.x, u_window[0], u_window[2].x)
            || earlier(u_window[1], u_window[2].y, a_endBlock, ms.x)
            || earlier(a_startBlock, ms.y, u_filter[0], u_filter[2].x)
            || earlier(u_filter[1], u_filter[2].y, a_endBlock, ms.x)
            || c0.w < 1e-6 || c1.w < 1e-6
            || dot(a_p0, u_eye - a_p0) < 0.0 || dot(a_p1, u_eye - a_p1) < 0.0) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);    // 移出裁剪空间
        return;
    }
    vec2 half_vp = 0.5 * u_viewport;
    vec2 d = (c1.xy / c1.w - c0.xy / c0.w) * half_vp;
    float len = length(d);
    vec2 n = len > 1e-5 ? vec2(-d.y, d.x) / len : vec2(0.0, 1.0);
    vec4 c = a_cornerMs.y > 0.0 ? c1 : c0;
    vec2 off = n * (sign(a_cornerMs.x) * u_halfWidth.y) / half_vp;
    gl_Position = vec4(c.xy + off * c.w, c.z, c.w);
    v_edge = sign(a_cornerMs.x) * u_halfWidth.y;
}
)";

const char *const kLineFs = R"(
#ifdef GL_ES
precision mediump float;
#endif
uniform vec4 u_color;
varying float v_edge;
varying float v_hw;
void main()
{
    float a = clamp(v_hw + 0.5 - abs(v_edge), 0.0, 1.0);
    gl_FragColor = vec4(u_color.rgb, u_color.a * a);
}
)";

// 端点圆点：四边形 + 片元里画圆和深色描边
const char *const kDotVs = R"(
attribute vec3 a_pos;
attribute vec2 a_corner;
uniform mat4 u_mvp;
uniform vec2 u_viewport;
uniform float u_radius;
uniform vec3 u_eye;             // 相机位置（场景单位），用于地平线背面剔除
varying vec2 v_uv;
varying float v_r;
void main()
{
    v_r = u_radius;
    vec4 c = u_mvp * vec4(a_pos, 1.0);
    v_uv = a_corner * (u_radius + 1.0);
    if (c.w < 1e-6 || dot(a_pos, u_eye - a_pos) < 0.0) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }
    gl_Position = vec4(c.xy + v_uv / (0.5 * u_viewport) * c.w, c.z, c.w);
}
)";

const char *const kDotFs = R"(
#ifdef GL_ES
precision mediump float;
#endif
uniform vec4 u_color;
varying vec2 v_uv;
varying float v_r;
void main()
{
    float r = length(v_uv);
    float a = clamp(v_r + 0.5 - r, 0.0, 1.0);
    if (a <= 0.0)
        discard;
    float ring = clamp(r - (v_r - 1.5), 0.0, 1.0);
    gl_FragColor = vec4(mix(u_color.rgb, vec3(0.0), ring * 0.85), a * u_color.a);
}
)";

// 64 位非负组内偏移按 12/14/14/14/10 位拆分。每项至多 16383，
// ES2 顶点 highp 的最低精度也能逐项比较，包含跨块进位和带角点符号的毫秒。
struct GroupTime {
    GLshort block[4], ms;
    QVector4D blockVector() const { return QVector4D(block[0], block[1], block[2], block[3]); }
};
const GroupTime kBeforeGroup = {{-1, 0, 0, 0}, 0};
const GroupTime kAfterGroup = {{4096, 0, 0, 0}, 0};

GroupTime relativeTime(qint64 ms, qint64 base)
{
    if (ms < base)
        return kBeforeGroup;
    const quint64 delta = quint64(ms) - quint64(base);
    return {{GLshort(delta >> 52), GLshort((delta >> 38) & 0x3fff),
             GLshort((delta >> 24) & 0x3fff), GLshort((delta >> 10) & 0x3fff)},
            GLshort(delta & 1023)};
}

void setWindow(QOpenGLShaderProgram *program, int location, const GroupTime &first, const GroupTime &last)
{
    const QVector4D values[] = {first.blockVector(), last.blockVector(), QVector4D(first.ms, last.ms, 0, 0)};
    program->setUniformValueArray(location, values, 3);
}

void pushQuad(QVector<LineVertex> &v, const QVector3D &a, const QVector3D &b,
              const GroupTime &end, const GroupTime &start)
{
    LineVertex vert = {{a.x(), a.y(), a.z()}, {b.x(), b.y(), b.z()}, {}, {}, {}};
    std::copy(end.block, end.block + 4, vert.endBlock);
    std::copy(start.block, start.block + 4, vert.startBlock);
    for (int k = 0; k < 4; ++k) {
        vert.cornerMs[0] = GLshort((k & 1) ? -(end.ms + 1) : end.ms + 1);
        vert.cornerMs[1] = GLshort(k >= 2 ? start.ms + 1 : -(start.ms + 1));
        v.append(vert);
    }
}

void pushDot(QVector<float> &v, const QVector3D &p)
{
    static const float corners[4][2] = { {-1, -1}, {1, -1}, {-1, 1}, {1, 1} };
    for (const auto &c : corners)
        v << p.x() << p.y() << p.z() << c[0] << c[1];
}

double wrapLon(double d)
{
    if (d > 180.0) return d - 360.0;
    if (d < -180.0) return d + 360.0;
    return d;
}

// 两点间的线段（经纬度线性插值，与回放插值一致），过长时细分；回调每一小段。
// gcj=true 时先把插值点转到 GCJ-02 再算 ECEF（高德底图的场景坐标系）。
// 细分在 WGS84 上做：转换函数是光滑的，0.5° 内的偏差远小于一个像素。
template <typename F>
void forEachPiece(double lon0, double lat0, double lon1, double lat1, F onPiece, bool gcj = false)
{
    auto mk = [gcj](double lo, double la) {
        if (gcj) {
            double glo = lo, gla = la;
            crs::wgs84ToGcj02(lo, la, &glo, &gla);
            return geo::ecefDeg(glo, gla, TrackLayer::kAltitudeM);
        }
        return geo::ecefDeg(lo, la, TrackLayer::kAltitudeM);
    };
    const double dlon = wrapLon(lon1 - lon0);
    const double dlat = lat1 - lat0;
    const double ang = std::max(std::fabs(dlat),
                                std::fabs(dlon) * std::cos((lat0 + lat1) * 0.5 * M_PI / 180.0));
    const int n = qBound(1, int(std::ceil(ang / kMaxPieceDeg)), 256);
    QVector3D prev = mk(lon0, lat0);
    for (int i = 1; i <= n; ++i) {
        const double f = double(i) / n;
        const QVector3D cur = mk(lon0 + dlon * f, lat0 + dlat * f);
        onPiece(prev, cur);   // 注意：不能叫 emit，Qt 把 emit 定义成了空宏
        prev = cur;
    }
}

// 回放时刻 t 时航迹所在位置（经纬度线性插值），只在点下标 [lo, hi] 内找；还没开始返回 false。
// *last 为已经过的最后一个点的下标
bool replayPosition(const QVector<TrackPoint> &pts, int lo, int hi, qint64 t, double *lon, double *lat, int *last)
{
    const auto first = pts.begin() + lo, end = pts.begin() + hi + 1;
    auto up = std::upper_bound(first, end, t,
                               [](qint64 v, const TrackPoint &p) { return v < p.t; });
    if (up == first)
        return false;
    const TrackPoint &a = *(up - 1);
    *last = int(up - pts.begin()) - 1;
    *lon = a.lon;
    *lat = a.lat;
    if (up != end) {
        const TrackPoint &b = *up;
        const double f = b.t > a.t ? double(t - a.t) / double(b.t - a.t) : 0.0;
        *lon = a.lon + wrapLon(b.lon - a.lon) * f;
        *lat = a.lat + (b.lat - a.lat) * f;
        if (*lon > 180.0) *lon -= 360.0;
        if (*lon < -180.0) *lon += 360.0;
    }
    return true;
}

} // namespace

TrackLayer::TrackLayer() = default;

TrackLayer::~TrackLayer()
{
    // GL 资源由 cleanup() 在上下文当前时释放
}

bool TrackLayer::initialize(QOpenGLFunctions *gl)
{
    m_gl = gl;
    auto build = [this](QOpenGLShaderProgram *&prog, const char *vs, const char *fs,
                        const QVector<QByteArray> &attrs) {
        prog = new QOpenGLShaderProgram;
        bool ok = prog->addShaderFromSourceCode(QOpenGLShader::Vertex, vs)
               && prog->addShaderFromSourceCode(QOpenGLShader::Fragment, fs);
        for (int i = 0; ok && i < attrs.size(); ++i)
            prog->bindAttributeLocation(attrs[i].constData(), i);
        ok = ok && prog->link();
        if (!ok) {
            m_log += prog->log();
            delete prog;
            prog = nullptr;
        }
        return ok;
    };
    if (!build(m_lineProg, kLineVs, kLineFs, { "a_p0", "a_p1", "a_endBlock", "a_startBlock", "a_cornerMs" })
            || !build(m_dotProg, kDotVs, kDotFs, { "a_pos", "a_corner" })) {
        qWarning("TrackLayer shader error: %s", qPrintable(m_log));
        return false;
    }
    m_uLineMvp = m_lineProg->uniformLocation("u_mvp");
    m_uLineViewport = m_lineProg->uniformLocation("u_viewport");
    m_uLineHalfWidth = m_lineProg->uniformLocation("u_halfWidth");
    m_uLineWindow = m_lineProg->uniformLocation("u_window[0]");
    m_uLineColor = m_lineProg->uniformLocation("u_color");
    m_uLineFilter = m_lineProg->uniformLocation("u_filter[0]");
    m_uLineEye = m_lineProg->uniformLocation("u_eye");
    m_uDotMvp = m_dotProg->uniformLocation("u_mvp");
    m_uDotViewport = m_dotProg->uniformLocation("u_viewport");
    m_uDotRadius = m_dotProg->uniformLocation("u_radius");
    m_uDotColor = m_dotProg->uniformLocation("u_color");
    m_uDotEye = m_dotProg->uniformLocation("u_eye");

    m_inputVersion = m_builtVersion = ~quint64(0);
    m_dynamicDirty = m_ptDotsDirty = m_groupsPending = true;
    m_indexFailures = m_dynamicFailures = 0;
    return true;
}

bool TrackLayer::ensureQuadIndices()
{
    if (m_quadIbo)
        return true;
    if (m_indexFailures >= kMaxUploadAttempts)
        return false;
    // 所有四边形共用一份索引：(0,1,2) (1,3,2)
    QVector<GLushort> idx;
    idx.reserve(kQuadsPerBatch * 6);
    for (int q = 0; q < kQuadsPerBatch; ++q) {
        const GLushort b = GLushort(q * 4);
        idx << b << GLushort(b + 1) << GLushort(b + 2) << GLushort(b + 1) << GLushort(b + 3) << GLushort(b + 2);
    }
    if (!uploadBuffer(m_quadIbo, GL_ELEMENT_ARRAY_BUFFER, idx.constData(), idx.size() * sizeof(GLushort), GL_STATIC_DRAW)) {
        ++m_indexFailures;
        m_uploadRetry = m_indexFailures < kMaxUploadAttempts;
        qWarning("TrackLayer index upload failed (%d/%d)", m_indexFailures, kMaxUploadAttempts);
        return false;
    }
    m_indexFailures = 0;
    m_gl->glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    return true;
}

void TrackLayer::cleanup()
{
    if (!m_gl)
        return;
    for (Group &group : m_groups)
        releaseBatches(group);
    m_groups.clear();
    m_pausedGroupWarning.clear();
    m_trackGroup.clear();
    m_trackKeys.clear();
    m_pick.clear();
    m_pickVersion = ~quint64(0);
    m_builtTracks.clear();
    m_segments = m_visibleTracks = m_ptDotsDrawn = 0;
    m_endpoints.clear();
    for (const DotTrack &dot : qAsConst(m_ptDots))
        deleteGeometryBuffer(dot.vbo);
    m_ptDots.clear();
    GLuint bufs[3] = { m_quadIbo, m_headVbo, m_dotVbo };
    m_gl->glDeleteBuffers(3, bufs);
    m_quadIbo = m_headVbo = m_dotVbo = 0;
    delete m_lineProg;
    delete m_dotProg;
    m_lineProg = m_dotProg = nullptr;
    m_gl = nullptr;
}

void TrackLayer::releaseBatches(Group &group)
{
    for (const Batch &batch : qAsConst(group.batches))
        deleteGeometryBuffer(batch.vbo);
    group.batches.clear();
}

// 绑定失败时不能继续 BufferData，否则可能覆盖先前绑定的有效缓冲。
bool TrackLayer::uploadBuffer(GLuint &buffer, GLenum target, const void *data, qintptr bytes, GLenum usage)
{
    QOpenGLContext *context = QOpenGLContext::currentContext();
    if (!context || !context->isValid())
        return false;
    if (!buffer)
        m_gl->glGenBuffers(1, &buffer);
    GLenum error = m_gl->glGetError();
    if (buffer && error == GL_NO_ERROR) {
        m_gl->glBindBuffer(target, buffer);
        error = m_gl->glGetError();
        if (error == GL_NO_ERROR && m_gl->glIsBuffer(buffer)) {
            m_gl->glBufferData(target, bytes, data, usage);
            error = m_gl->glGetError();
#ifdef RADARVIEW_WITH_SELFTEST
            const UploadForTest kind = target == GL_ELEMENT_ARRAY_BUFFER ? UploadForTest::Index
                                     : usage == GL_STREAM_DRAW ? UploadForTest::Dynamic : UploadForTest::Geometry;
            if (kind == m_injectedUpload && m_uploadsBeforeFailure >= 0 && error == GL_NO_ERROR) {
                if (m_uploadsBeforeFailure == 0)
                    error = GL_OUT_OF_MEMORY;
                else
                    --m_uploadsBeforeFailure;
            }
#endif
            if (error == GL_NO_ERROR && context->isValid())
                return true;
        }
    }
    if (error != GL_NO_ERROR)
        qWarning("TrackLayer buffer upload: GL error 0x%x (%lld bytes)", unsigned(error), qlonglong(bytes));
    if (buffer)
        m_gl->glDeleteBuffers(1, &buffer);
    buffer = 0;
    return false;
}

GLuint TrackLayer::uploadGeometry(const void *data, qintptr bytes)
{
    GLuint vbo = 0;
    if (!uploadBuffer(vbo, GL_ARRAY_BUFFER, data, bytes, GL_STATIC_DRAW))
        return 0;
    m_peakGeometryBuffers = qMax(m_peakGeometryBuffers, ++m_liveGeometryBuffers);
    return vbo;
}

QString TrackLayer::uploadWarning() const
{
    if (m_indexFailures >= kMaxUploadAttempts)
        return QStringLiteral("航迹暂停，按 F5 重试（索引上传失败）");
    if (m_dynamicFailures >= kMaxUploadAttempts) {
        const QString dynamic = QStringLiteral("端点和回放头部暂停，按 F5 重试");
        return m_pausedGroupWarning.isEmpty() ? dynamic : dynamic + QStringLiteral("。") + m_pausedGroupWarning;
    }
    return m_pausedGroupWarning;
}

void TrackLayer::retryFailedUploads()
{
    m_indexFailures = 0;
    if (m_dynamicFailures) {
        m_dynamicFailures = 0;
        m_dynamicDirty = true;
    }
    for (Group &group : m_groups) {
        if (group.uploadFailures) {
            group.uploadFailures = 0;
            m_groupsPending = true;
        }
    }
}

#ifdef RADARVIEW_WITH_SELFTEST
void TrackLayer::setForceUploadFailureForTest(bool on, int successfulUploads, UploadForTest kind)
{
    m_injectedUpload = kind;
    m_uploadsBeforeFailure = on ? qMax(0, successfulUploads) : -1;
}
#endif

void TrackLayer::deleteGeometryBuffer(GLuint vbo)
{
    if (vbo) {
        m_gl->glDeleteBuffers(1, &vbo);
        --m_liveGeometryBuffers;
    }
}

qint64 TrackLayer::groupBaseTime(const QString &key) const
{
    const int i = groupIndex(key);
    return i >= 0 ? m_groups.at(i).baseTime : 0;
}

static float endpointRadius(TrackSource source, double scale)
{
    return float((source == TrackSource::RadarRaw ? 3.5 : 6.0) * scale);
}

void TrackLayer::setDotScale(TrackSource source, double scale)
{
    m_dotScale[int(source)] = scale;
    for (Group &group : m_groups)
        if (group.source == source)
            group.radiusPx = endpointRadius(source, scale);
}

void TrackLayer::setFileColorOverride(const QString &key, const QColor &color)
{
    m_fileColor[key] = color;
    const int g = groupIndex(key);
    if (g >= 0)
        m_groups[g].color = color;
}

// WGS84 → 场景坐标。GCJ-02 只是加一个和经纬度有关的偏移，境外恒等。
QVector3D TrackLayer::scenePos(double lonDeg, double latDeg, double altM) const
{
    if (!m_sceneGcj)
        return geo::ecefDeg(lonDeg, latDeg, altM);
    double glo = lonDeg, gla = latDeg;
    crs::wgs84ToGcj02(lonDeg, latDeg, &glo, &gla);
    return geo::ecefDeg(glo, gla, altM);
}

void TrackLayer::setSceneGcj(bool on)
{
    if (m_sceneGcj == on)
        return;
    m_sceneGcj = on;
    m_pick.clear();
    m_pickVersion = ~quint64(0);
    m_ptDotsDirty = true;
    m_dynamicDirty = true;
    m_rangesDirty = true;
}

void TrackLayer::setRadarPointMode(RadarPointMode mode)
{
    if (m_radarMode == mode)
        return;
    m_radarMode = mode;
    m_pickVersion = ~quint64(0);
    m_rangeVersion = ~quint64(0);
    m_ptDotsDirty = true;
    m_dynamicDirty = true;
    m_rangesDirty = true;
}

void TrackLayer::setStore(const TrackStore *store)
{
    if (m_store == store)
        return;
    m_store = store;
    m_pick.clear();
    m_ptDotKeys.clear();
    m_rangeVersion = ~quint64(0);
    m_ptDotsDirty = true;
    m_inputVersion = m_builtVersion = ~quint64(0);
    m_pickVersion = ~quint64(0);
    m_dynamicDirty = true;
}

void TrackLayer::setGroupVisible(const QString &groupKey, bool visible)
{
    if (visible)
        m_hidden.remove(groupKey);
    else
        m_hidden.insert(groupKey, true);
    const int g = groupIndex(groupKey);
    if (g >= 0)
        m_groups[g].visible = visible;
    m_dynamicDirty = true;
}

bool TrackLayer::isGroupVisible(const QString &groupKey) const
{
    return !m_hidden.contains(groupKey);
}

void TrackLayer::setReplay(bool active, qint64 timeMs)
{
    if (active != m_replay || timeMs != m_replayTime)
        m_dynamicFailures = 0;
    m_replay = active;
    m_replayTime = timeMs;
    m_dynamicDirty = true;
}

void TrackLayer::setTrailSeconds(double seconds)
{
    m_trailSeconds = seconds;
    m_dynamicDirty = true;
}

void TrackLayer::setColorMode(TrackColorMode mode)
{
    if (m_colorMode == mode)
        return;
    m_colorMode = mode;
}

QColor TrackLayer::trackBatchColor(const Track &t)
{
    // 确定性黄金角 HSV 分色：避开纯红悬停高亮区（0°±16°），高辨识度且同一批号跨帧颜色稳定
    quint32 seed = 0;
    const int dash = t.id.lastIndexOf(QLatin1Char('-'));
    bool ok = false;
    if (dash >= 0) {
        const int batch = t.id.mid(dash + 1).toInt(&ok);
        if (ok && batch > 0)
            seed = quint32(batch);
    }
    if (!ok)
        seed = quint32(qHash(t.id));
    // 映射到 [20°, 340°] 共 320° 色相区间，避开纯红
    const double frac = std::fmod(double(seed) * 0.6180339887498949, 1.0);
    const int hue = 20 + int(std::floor(frac * 320.0));
    const int sat = 200 + int((seed * 37u) % 45u);
    const int val = 225 + int((seed * 23u) % 30u);
    return QColor::fromHsv(hue % 360, qBound(180, sat, 245), qBound(210, val, 255));
}

void TrackLayer::setHoveredTrack(int index)
{
    if (index == m_hoverTrack)
        return;
    m_hoverTrack = index;
    m_dynamicDirty = true;
}

void TrackLayer::setIsolatedTrack(int index)
{
    QSet<int> next;
    if (index >= 0)
        next.insert(index);
    setIsolatedTracks(next);
}

int TrackLayer::isolatedTrack() const
{
    return m_isoTracks.size() == 1 ? *m_isoTracks.constBegin() : -1;
}

void TrackLayer::setIsolatedTracks(const QSet<int> &indices)
{
    QSet<int> clean;
    for (int idx : indices)
        if (idx >= 0)
            clean.insert(idx);
    if (clean == m_isoTracks)
        return;
    m_isoTracks = clean;
    m_dynamicDirty = true;
    m_ptDotsDirty = true;
}

void TrackLayer::setMutedTracks(const QSet<int> &indices)
{
    QSet<int> clean;
    for (int idx : indices)
        if (idx >= 0)
            clean.insert(idx);
    if (clean == m_mutedTracks)
        return;
    m_mutedTracks = clean;
    m_rangesDirty = true;
    m_dynamicDirty = true;
}

void TrackLayer::setTrackMask(const QVector<bool> &mask)
{
    if (mask == m_mask)
        return;
    m_mask = mask;
    m_rangesDirty = true;
    m_dynamicDirty = true;
}

// 每组：全部显示且无 mute 航迹时直接画整批；否则把要正常显示的航迹片段按批次合并成尽量少的绘制调用
void TrackLayer::rebuildDrawRanges()
{
    m_rangesDirty = false;
    m_groupFull = QVector<bool>(m_groups.size(), true);
    m_groupPieces = QVector<QVector<Piece>>(m_groups.size());
    if (m_mask.isEmpty() && m_mutedTracks.isEmpty())
        return;
    for (int i = 0; i < m_trackGroup.size(); ++i) {
        const bool maskedOut = !m_mask.isEmpty() && (i >= m_mask.size() || !m_mask[i]);
        if (maskedOut || m_mutedTracks.contains(i))
            m_groupFull[m_trackGroup[i]] = false;
    }
    for (int i = 0; i < m_trackGroup.size(); ++i) {
        const int g = m_trackGroup[i];
        const bool maskedOut = !m_mask.isEmpty() && (i >= m_mask.size() || !m_mask[i]);
        if (!m_groups[g].ready || m_groupFull[g] || maskedOut || m_mutedTracks.contains(i))
            continue;
        QVector<Piece> &out = m_groupPieces[g];
        for (const Piece &p : trackPieces(i)) {
            if (!out.isEmpty() && out.last().batch == p.batch && out.last().first + out.last().count == p.first)
                out.last().count += p.count;
            else
                out.append(p);
        }
    }
}

int TrackLayer::groupIndex(const QString &key) const
{
    for (int i = 0; i < m_groups.size(); ++i)
        if (m_groups[i].key == key)
            return i;
    return -1;
}

// 单独显示 / 多选隔离时只显示集合内的航迹（不管它所在的组是否隐藏），否则按组显隐
bool TrackLayer::trackShown(int index) const
{
    if (index < 0 || index >= m_trackGroup.size() || !m_groups[m_trackGroup[index]].ready)
        return false;
    if (!m_mask.isEmpty() && (index >= m_mask.size() || !m_mask[index]))
        return false;
    if (!m_isoTracks.isEmpty())
        return m_isoTracks.contains(index);
    return m_groups[m_trackGroup[index]].visible;
}

// Store 的版本包括文件改色。Qt 容器隐式共享，同一份航迹数组可直接沿用几何和拾取缓存。
void TrackLayer::syncStaticGroups()
{
    const QVector<Track> &tracks = m_store->tracks();
    const quint64 version = m_store->version();
    if (m_inputVersion != ~quint64(0) && tracks.isSharedWith(m_builtTracks)
            && m_builtRadarMode == m_radarMode && m_builtSceneGcj == m_sceneGcj) {
        for (Group &group : m_groups) {
            const Track &t = tracks.at(group.members.first());
            group.color = m_fileColor.value(group.key, m_store->fileColor(t.source, t.fileName));
        }
        if (m_rangeVersion == m_inputVersion)
            m_rangeVersion = version;
        if (m_pickVersion == m_inputVersion)
            m_pickVersion = version;
        m_groupsPending = true;
        m_inputVersion = version;
        return;
    }

    QVector<Group> previous;
    previous.swap(m_groups);
    QHash<QString, int> previousIndex, index;
    for (int g = 0; g < previous.size(); ++g)
        previousIndex.insert(previous.at(g).key, g);
    m_trackGroup.resize(tracks.size());
    m_trackSlot.resize(tracks.size());
    m_trackKeys.resize(tracks.size());
    m_dynamicDirty = true;
    m_ptDotsDirty = true;
    m_rangesDirty = true;
    if (m_hoverTrack >= tracks.size())
        m_hoverTrack = -1;
    for (auto it = m_isoTracks.begin(); it != m_isoTracks.end();) {
        if (*it < 0 || *it >= tracks.size())
            it = m_isoTracks.erase(it);
        else
            ++it;
    }
    for (auto it = m_mutedTracks.begin(); it != m_mutedTracks.end();) {
        if (*it < 0 || *it >= tracks.size())
            it = m_mutedTracks.erase(it);
        else
            ++it;
    }

    for (int i = 0; i < tracks.size(); ++i) {
        const Track &t = tracks[i];
        m_trackKeys[i] = t.key();
        const QString key = trackSourceName(t.source) + QStringLiteral("::") + t.fileName;
        int g = index.value(key, -1);
        if (g < 0) {
            Group grp;
            grp.key = key;
            grp.source = t.source;
            grp.baseTime = std::numeric_limits<qint64>::max();
            grp.color = m_fileColor.contains(key) ? m_fileColor.value(key)
                                                  : m_store->fileColor(t.source, t.fileName);
            grp.alpha = t.source == TrackSource::RadarRaw ? 0.75f : 0.88f;
            grp.radiusPx = endpointRadius(t.source, dotScale(t.source));
            grp.visible = !m_hidden.contains(key);
            g = m_groups.size();
            m_groups.append(grp);
            index.insert(key, g);
        }
        const auto &pts = trackPoints(t);
        if (!pts.isEmpty())
            m_groups[g].baseTime = qMin(m_groups.at(g).baseTime, pts.first().t);
        m_trackGroup[i] = g;
        m_trackSlot[i] = m_groups[g].members.size();
        m_groups[g].members.append(i);
    }

    for (Group &group : m_groups) {
        if (group.baseTime == std::numeric_limits<qint64>::max())
            group.baseTime = 0;
        const int oldIndex = previousIndex.value(group.key, -1);
        if (oldIndex >= 0 && m_builtSceneGcj == m_sceneGcj) {
            Group &old = previous[oldIndex];
            bool reuse = old.baseTime == group.baseTime && old.members.size() == group.members.size();
            for (int i = 0; reuse && i < group.members.size(); ++i) {
                const Track &oldTrack = m_builtTracks.at(old.members.at(i));
                reuse = oldTrack.pointsForMode(m_builtRadarMode).isSharedWith(trackPoints(tracks.at(group.members.at(i))));
            }
            if (reuse) {
                group.batches.swap(old.batches);
                group.pieces.swap(old.pieces);
            }
        }
    }
    for (Group &old : previous)
        releaseBatches(old);
    // 不等下次鼠标拾取：已删除或换点列的缓存立即放开旧坐标及共享点列。
    for (auto it = m_pick.begin(); it != m_pick.end();) {
        const int i = m_store->indexOf(it.key());
        if (i < 0 || !it->input.isSharedWith(trackPoints(tracks.at(i))))
            it = m_pick.erase(it);
        else
            ++it;
    }
    m_builtTracks = tracks;
    m_inputVersion = version;
    m_builtRadarMode = m_radarMode;
    m_builtSceneGcj = m_sceneGcj;
}

bool TrackLayer::rebuildGroup(Group &group)
{
    bool ok = true;
    group.pieces.resize(group.members.size());
    QVector<LineVertex> verts;
    int quads = 0;
    int curTrack = -1;
    int pieceFirst = 0;
    // 当前航迹在当前（尚未上传的）批次里的那一段
    auto closePiece = [&]() {
        if (curTrack >= 0 && quads > pieceFirst)
            group.pieces[curTrack].append(Piece{group.batches.size(), pieceFirst, quads - pieceFirst});
        pieceFirst = quads;
    };
    auto flush = [&]() {
        closePiece();
        if (!ok || quads == 0)
            return;
        Batch b;
        b.indexCount = quads * 6;
        b.vbo = uploadGeometry(verts.constData(), qintptr(verts.size()) * sizeof(LineVertex));
        if (!b.vbo) {
            ok = false;
            return;
        }
        group.batches.append(b);
        verts.clear();
        quads = 0;
        pieceFirst = 0;
    };
    verts.reserve(kQuadsPerBatch * 4);
    for (int slot = 0; ok && slot < group.members.size(); ++slot) {
        curTrack = slot;
        pieceFirst = quads;
        const QVector<TrackPoint> &pts = trackPoints(m_store->tracks().at(group.members.at(slot)));
        for (int j = 1; ok && j < pts.size(); ++j) {
            const TrackPoint &a = pts[j - 1], &b = pts[j];
            if (a.lat == b.lat && a.lon == b.lon)
                continue;   // 原地重复点：不生成退化线段（RadarView 的“鬼影”来源之一）
            // 细分出的每一小段都用终点时刻，回放时整段走完才出现，进行中的部分由头部段绘制；
            // 另带起点时刻，时间筛选时两端都在窗口内的线段才画（与 RadarView 裁剪点后连线一致）
            const GroupTime t = relativeTime(b.t, group.baseTime);
            const GroupTime t0 = relativeTime(a.t, group.baseTime);
            forEachPiece(a.lon, a.lat, b.lon, b.lat, [&](const QVector3D &p0, const QVector3D &p1) {
                pushQuad(verts, p0, p1, t, t0);
                if (++quads == kQuadsPerBatch)
                    flush();
            }, m_sceneGcj);
        }
        closePiece();
    }
    curTrack = -1;
    flush();
    return ok;
}

void TrackLayer::setTimeFilter(bool active, qint64 minMs, qint64 maxMs)
{
    if (active == m_filterOn && (!active || (minMs == m_filterMin && maxMs == m_filterMax)))
        return;
    m_filterOn = active;
    m_filterMin = minMs;
    m_filterMax = maxMs;
    m_rangeVersion = ~quint64(0);
    m_dynamicDirty = true;
    m_ptDotsDirty = true;
}

// 每条航迹在时间筛选窗口内的点下标范围 [lo, hi]；窗口内没有点时 lo > hi
void TrackLayer::ensureRanges() const
{
    if (!m_store || m_rangeVersion == m_store->version())
        return;
    m_rangeVersion = m_store->version();
    const QVector<Track> &tracks = m_store->tracks();
    m_lo = QVector<int>(tracks.size(), 0);
    m_hi = QVector<int>(tracks.size(), 0);
    for (int i = 0; i < tracks.size(); ++i) {
        const QVector<TrackPoint> &pts = trackPoints(tracks[i]);
        if (pts.isEmpty()) {
            m_hi[i] = -1;
            continue;
        }
        if (!m_filterOn) {
            m_hi[i] = pts.size() - 1;
            continue;
        }
        const auto lo = std::lower_bound(pts.begin(), pts.end(), m_filterMin,
                                         [](const TrackPoint &p, qint64 v) { return p.t < v; });
        const auto hi = std::upper_bound(pts.begin(), pts.end(), m_filterMax,
                                         [](qint64 v, const TrackPoint &p) { return v < p.t; });
        m_lo[i] = int(lo - pts.begin());
        m_hi[i] = int(hi - pts.begin()) - 1;
    }
}

void TrackLayer::setPointDotTracks(const QVector<int> &indices)
{
    QVector<QString> keys;
    if (m_store) {
        keys.reserve(indices.size());
        for (int i : indices)
            if (i >= 0 && i < m_store->size())
                keys.append(m_store->tracks().at(i).key());
    }
    if (keys == m_ptDotKeys)
        return;
    m_ptDotKeys = keys;
    m_ptDotsDirty = true;
}

QColor TrackLayer::pointDotColor(int track) const
{
    for (const DotTrack &dot : m_ptDots)
        if (dot.vbo && dot.track == track && m_groups[m_trackGroup[track]].ready)
            return trackColor(track);
    return QColor();
}

// 点迹：要显示点迹的航迹，把（时间窗口内的）每个原始点各画成一个小圆点
void TrackLayer::syncPointDots()
{
    m_ptDotsDirty = false;
    QVector<DotTrack> previous;
    previous.swap(m_ptDots);
    QHash<QString, int> oldIndex;
    for (int i = 0; i < previous.size(); ++i)
        oldIndex.insert(previous.at(i).key, i);
    m_groupsPending = true;
    for (Group &group : m_groups) {
        group.dotSlots.clear();
        group.uploadFailures = 0;
    }
    m_dynamicFailures = 0;
    ensureRanges();
    const QVector<Track> &tracks = m_store->tracks();
    for (const QString &key : qAsConst(m_ptDotKeys)) {
        const int ti = m_store->indexOf(key);
        if (ti < 0 || m_lo[ti] > m_hi[ti])
            continue;
        DotTrack dot;
        dot.key = key;
        dot.track = ti;
        dot.firstPoint = m_lo[ti];
        dot.count = m_hi[ti] - m_lo[ti] + 1;
        dot.input = trackPoints(tracks.at(ti));
        const int old = oldIndex.value(key, -1);
        if (old >= 0) {
            DotTrack &cached = previous[old];
            if (cached.vbo && m_sceneGcj == m_ptDotsGcj && cached.input.isSharedWith(dot.input)
                    && cached.firstPoint == dot.firstPoint && cached.count == dot.count) {
                dot = cached;
                dot.track = ti;
                cached.vbo = 0;
            }
        }
        m_groups[m_trackGroup[ti]].dotSlots.append(m_ptDots.size());
        m_ptDots.append(dot);
    }
    // 先归还所有移除/失效的 VBO，再分配替换项，避免新旧点列同时占用显存。
    for (const DotTrack &dot : qAsConst(previous))
        deleteGeometryBuffer(dot.vbo);
    m_ptDotsGcj = m_sceneGcj;
}

bool TrackLayer::uploadPointDot(DotTrack &dot)
{
    QVector<float> verts;
    for (int k = dot.firstPoint; k < dot.firstPoint + dot.count; ++k) {
        const TrackPoint &pt = dot.input.at(k);
        const QVector3D pos = scenePos(pt.lon, pt.lat, kAltitudeM);
        pushDot(verts, pos);
        dot.t.append(pt.t);
        dot.pos.append(pos);
    }
    dot.vbo = uploadGeometry(verts.constData(), qintptr(verts.size()) * sizeof(float));
    return dot.vbo != 0;
}

// 逐组提交：任何新缓冲上传失败，整组本次申请全部回滚，已复用的缓冲保留待恢复。
void TrackLayer::uploadPendingGroups()
{
    m_groupsPending = false;
    m_segments = 0;
    QStringList pausedGroups;
    bool allReady = true;
    for (Group &group : m_groups) {
        const bool wasReady = group.ready;
        const bool needsLines = group.pieces.isEmpty();
        group.ready = group.uploadFailures < kMaxUploadAttempts;
        QVector<int> newDots;
        if (group.ready) {
            group.ready = !needsLines || rebuildGroup(group);
            for (int slot : qAsConst(group.dotSlots)) {
                if (!group.ready)
                    break;
                if (!m_ptDots.at(slot).vbo) {
                    newDots.append(slot);
                    group.ready = uploadPointDot(m_ptDots[slot]);
                }
            }
            if (group.ready) {
                group.uploadFailures = 0;
                if (needsLines) {
                    ++m_groupRebuilds[group.key];
                    ++m_staticRebuilds;
                }
                m_ptDotUploads += newDots.size();
            } else {
                if (needsLines) {
                    releaseBatches(group);
                    group.pieces.clear();
                }
                for (int slot : newDots) {
                    DotTrack &dot = m_ptDots[slot];
                    deleteGeometryBuffer(dot.vbo);
                    dot.vbo = 0;
                    dot.t.clear();
                    dot.pos.clear();
                }
                ++group.uploadFailures;
                qWarning("TrackLayer group %s upload failed (%d/%d)", qPrintable(group.key),
                         group.uploadFailures, kMaxUploadAttempts);
                if (group.uploadFailures < kMaxUploadAttempts)
                    m_groupsPending = m_uploadRetry = true;
            }
        }
        if (group.ready != wasReady)
            m_dynamicDirty = m_rangesDirty = true;
        if (group.ready) {
            for (const Batch &batch : qAsConst(group.batches))
                m_segments += batch.indexCount / 6;
        } else {
            if (group.uploadFailures >= kMaxUploadAttempts)
                pausedGroups.append(group.key);
            allReady = false;
        }
    }
    m_pausedGroupWarning = pausedGroups.isEmpty() ? QString()
        : QStringLiteral("%1 个文件组暂停，按 F5 重试（%2）").arg(pausedGroups.size()).arg(pausedGroups.join(QStringLiteral("、")));
    if (allReady)
        m_builtVersion = m_inputVersion;
}

// 回放时只显示已经经过的点
int TrackLayer::dotShownCount(const DotTrack &d) const
{
    if (!m_replay)
        return d.count;
    return int(std::upper_bound(d.t.begin(), d.t.end(), m_replayTime) - d.t.begin());
}

// 每帧（回放中）或显示状态变化时重建：头部插值段 + 端点
void TrackLayer::rebuildDynamic()
{
    m_dynamicDirty = false;
    ensureRanges();
    const QVector<Track> &tracks = m_store->tracks();
    QVector<LineVertex> heads;
    QVector<float> dots;
    m_headRanges = QVector<GroupRange>(m_groups.size());
    m_dotRanges = QVector<GroupRange>(m_groups.size());
    m_dotTracks.clear();
    m_headSpans.clear();
    m_hoverHead = GroupRange();
    m_hoverDot = -1;
    m_visibleTracks = 0;
    m_endpoints.clear();

    for (int g = 0; g < m_groups.size(); ++g) {
        m_headRanges[g].first = heads.size() / 4;
        m_dotRanges[g].first = dots.size() / (4 * kDotStride);
        const Group &group = m_groups.at(g);
        const GroupTime nowRel = relativeTime(m_replayTime, group.baseTime);
        for (int i : group.members) {
            if (!trackShown(i) || m_lo[i] > m_hi[i])
                continue;
            const QVector<TrackPoint> &pts = trackPoints(tracks[i]);
            if (pts.isEmpty())
                continue;
            double lon = 0.0, lat = 0.0;
            int last = 0;
            if (!m_replay) {
                lon = pts[m_hi[i]].lon;
                lat = pts[m_hi[i]].lat;
            } else if (!replayPosition(pts, m_lo[i], m_hi[i], m_replayTime, &lon, &lat, &last)) {
                continue;   // 还没开始
            } else {
                const int headFirst = heads.size() / 4;
                const TrackPoint &a = pts[last];
                const GroupTime t0 = relativeTime(a.t, group.baseTime);
                if (lon != a.lon || lat != a.lat)
                    forEachPiece(a.lon, a.lat, lon, lat, [&](const QVector3D &p0, const QVector3D &p1) {
                        pushQuad(heads, p0, p1, nowRel, t0);
                    }, m_sceneGcj);
                const int headCount = heads.size() / 4 - headFirst;
                if (headCount > 0)
                    m_headSpans.append(TrackHeadSpan{i, headFirst, headCount});
                if (i == m_hoverTrack)
                    m_hoverHead = GroupRange{headFirst, headCount};
            }
            if (i == m_hoverTrack)
                m_hoverDot = dots.size() / (4 * kDotStride);
            pushDot(dots, scenePos(lon, lat, kAltitudeM));
            m_dotTracks.append(i);
            m_endpoints.append(EndPoint(i, lon, lat));
            ++m_visibleTracks;
        }
        m_headRanges[g].count = heads.size() / 4 - m_headRanges[g].first;
        m_dotRanges[g].count = dots.size() / (4 * kDotStride) - m_dotRanges[g].first;
    }

    bool ok = heads.isEmpty() || uploadBuffer(m_headVbo, GL_ARRAY_BUFFER, heads.constData(),
                                             qintptr(heads.size()) * sizeof(LineVertex), GL_STREAM_DRAW);
    ok = ok && (dots.isEmpty() || uploadBuffer(m_dotVbo, GL_ARRAY_BUFFER, dots.constData(),
                                               qintptr(dots.size()) * sizeof(float), GL_STREAM_DRAW));
    if (!ok) {
        m_headRanges.clear();
        m_dotRanges.clear();
        m_headSpans.clear();
        m_dotTracks.clear();
        m_endpoints.clear();
        m_hoverHead = GroupRange();
        m_hoverDot = -1;
        m_visibleTracks = 0;
        ++m_dynamicFailures;
        m_uploadRetry |= m_dynamicFailures < kMaxUploadAttempts;
        qWarning("TrackLayer dynamic upload failed (%d/%d)", m_dynamicFailures, kMaxUploadAttempts);
    } else {
        m_dynamicFailures = 0;
    }
    m_gl->glBindBuffer(GL_ARRAY_BUFFER, 0);
}

void TrackLayer::draw(const QMatrix4x4 &mvp, const QSize &viewportPx, float dpr)
{
    m_hoverDrawn = false;
    if (!isReady() || !m_store)
        return;
    m_uploadRetry = false;
    const bool inputsChanged = m_store->version() != m_inputVersion || m_builtSceneGcj != m_sceneGcj
                            || m_builtRadarMode != m_radarMode;
    if (inputsChanged)
        syncStaticGroups();
    if ((inputsChanged || mvp != m_lastMvp || viewportPx != m_lastViewport) && (m_indexFailures || m_dynamicFailures)) {
        m_indexFailures = 0;
        m_dynamicFailures = 0;
        m_dynamicDirty = true;
    }
    m_lastMvp = mvp;
    m_lastViewport = viewportPx;
    if (!ensureQuadIndices())
        return;
    if (m_ptDotsDirty)
        syncPointDots();
    if (m_groupsPending)
        uploadPendingGroups();
    if (m_dynamicFailures < kMaxUploadAttempts && (m_dynamicDirty || m_dynamicFailures || (m_replay && !m_groups.isEmpty())))
        rebuildDynamic();
    if (m_rangesDirty)
        rebuildDrawRanges();
    if (m_groups.isEmpty()) {
        m_ptDotsDrawn = 0;
        return;
    }

    QOpenGLFunctions *gl = m_gl;
    const QVector2D vp(float(qMax(1, viewportPx.width())), float(qMax(1, viewportPx.height())));
    const float hw = m_lineWidthPx * 0.5f * dpr;
    const float hoverHw = kHoverHalfWidthPx * dpr;
    const bool hover = trackShown(m_hoverTrack);

    gl->glEnable(GL_BLEND);
    gl->glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    gl->glDepthMask(GL_FALSE);
    // 航迹贴地（抬高 0），与瓦片同深度必然 z-fighting，所以整个航迹关掉深度测试；
    // 地球背面的遮挡改在顶点着色器里按地平线判据剔除（见 kLineVs/kDotVs 的 u_eye）。
    gl->glDisable(GL_DEPTH_TEST);
    gl->glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_quadIbo);

    // ---- 线：静态批次 + 回放头部段 ----
    m_lineProg->bind();
    m_lineProg->setUniformValue(m_uLineMvp, mvp);
    m_lineProg->setUniformValue(m_uLineViewport, vp);
    m_lineProg->setUniformValue(m_uLineEye, m_eye);
    m_lineProg->setUniformValue(m_uLineHalfWidth, QVector2D(hw, hw + 1.0f));
    setWindow(m_lineProg, m_uLineWindow, kBeforeGroup, kAfterGroup);
    setWindow(m_lineProg, m_uLineFilter, kBeforeGroup, kAfterGroup);
    // 文件可能在不同时间导入；裁剪窗口始终相对于该 VBO 上传时的时间原点。
    int timeGroup = -1;
    bool drawingHead = false;
    auto setTimeWindow = [&](int g, bool head) {
        if ((!m_replay && !m_filterOn) || (g == timeGroup && head == drawingHead))
            return;
        const qint64 base = m_groups.at(g).baseTime;
        if (m_filterOn && timeGroup != g)
            setWindow(m_lineProg, m_uLineFilter, relativeTime(m_filterMin, base), relativeTime(m_filterMax, base));
        if (m_replay) {
            const GroupTime start = m_trailSeconds > 0.0
                    ? relativeTime(m_replayTime - qint64(m_trailSeconds * 1000.0), base) : kBeforeGroup;
            setWindow(m_lineProg, m_uLineWindow, head ? kBeforeGroup : start,
                      head ? kAfterGroup : relativeTime(m_replayTime, base));
        }
        timeGroup = g;
        drawingHead = head;
    };
    for (int a = 0; a < 5; ++a)
        gl->glEnableVertexAttribArray(GLuint(a));

    auto setLineAttribs = [gl](qintptr byteOffset) {
        const GLsizei stride = sizeof(LineVertex);
        gl->glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void *>(byteOffset));
        gl->glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void *>(byteOffset + offsetof(LineVertex, p1)));
        gl->glVertexAttribPointer(2, 4, GL_SHORT, GL_FALSE, stride, reinterpret_cast<const void *>(byteOffset + offsetof(LineVertex, endBlock)));
        gl->glVertexAttribPointer(3, 4, GL_SHORT, GL_FALSE, stride, reinterpret_cast<const void *>(byteOffset + offsetof(LineVertex, startBlock)));
        gl->glVertexAttribPointer(4, 2, GL_SHORT, GL_FALSE, stride, reinterpret_cast<const void *>(byteOffset + offsetof(LineVertex, cornerMs)));
    };
    auto groupColor = [this](int g) {
        const Group &grp = m_groups[g];
        return QVector4D(float(grp.color.redF()), float(grp.color.greenF()), float(grp.color.blueF()), grp.alpha);
    };
    auto trackColorVec = [this](int ti) {
        const QColor c = trackColor(ti);
        const float alpha = (ti >= 0 && ti < m_trackGroup.size()) ? m_groups[m_trackGroup[ti]].alpha : 0.88f;
        return QVector4D(float(c.redF()), float(c.greenF()), float(c.blueF()), alpha);
    };
    // 某条航迹的静态线段：属性指针移到它在批次里的起点，共用同一份索引
    auto drawTrackPieces = [&](int ti) {
        const int g = m_trackGroup.at(ti);
        setTimeWindow(g, false);
        for (const Piece &p : trackPieces(ti)) {
            gl->glBindBuffer(GL_ARRAY_BUFFER, m_groups.at(g).batches.at(p.batch).vbo);
            setLineAttribs(qintptr(p.first) * 4 * qintptr(sizeof(LineVertex)));
            gl->glDrawElements(GL_TRIANGLES, p.count * 6, GL_UNSIGNED_SHORT, nullptr);
        }
    };
    const float mutedHw = qMax(0.75f * dpr, hw * 0.7f);
    if (!m_isoTracks.isEmpty()) {
        if (!m_mutedTracks.isEmpty()) {
            m_lineProg->setUniformValue(m_uLineHalfWidth, QVector2D(mutedHw, mutedHw + 1.0f));
            m_lineProg->setUniformValue(m_uLineColor, kMutedColor);
            for (int ti : qAsConst(m_isoTracks)) {
                if (!trackShown(ti) || !m_mutedTracks.contains(ti))
                    continue;
                drawTrackPieces(ti);
            }
            m_lineProg->setUniformValue(m_uLineHalfWidth, QVector2D(hw, hw + 1.0f));
        }
        for (int ti : qAsConst(m_isoTracks)) {
            if (!trackShown(ti) || m_mutedTracks.contains(ti))
                continue;
            m_lineProg->setUniformValue(m_uLineColor, trackColorVec(ti));
            drawTrackPieces(ti);
        }
    } else if (m_colorMode == TrackColorMode::ByTrack) {
        if (!m_mutedTracks.isEmpty()) {
            m_lineProg->setUniformValue(m_uLineHalfWidth, QVector2D(mutedHw, mutedHw + 1.0f));
            m_lineProg->setUniformValue(m_uLineColor, kMutedColor);
            for (int ti : qAsConst(m_mutedTracks)) {
                if (!trackShown(ti) || trackPieces(ti).isEmpty())
                    continue;
                drawTrackPieces(ti);
            }
            m_lineProg->setUniformValue(m_uLineHalfWidth, QVector2D(hw, hw + 1.0f));
        }
        for (int ti = 0; ti < m_trackGroup.size(); ++ti) {
            if (!trackShown(ti) || trackPieces(ti).isEmpty() || m_mutedTracks.contains(ti))
                continue;
            m_lineProg->setUniformValue(m_uLineColor, trackColorVec(ti));
            drawTrackPieces(ti);
        }
    } else {
        if (!m_mutedTracks.isEmpty()) {
            m_lineProg->setUniformValue(m_uLineHalfWidth, QVector2D(mutedHw, mutedHw + 1.0f));
            m_lineProg->setUniformValue(m_uLineColor, kMutedColor);
            for (int ti : qAsConst(m_mutedTracks)) {
                if (!trackShown(ti) || trackPieces(ti).isEmpty())
                    continue;
                drawTrackPieces(ti);
            }
            m_lineProg->setUniformValue(m_uLineHalfWidth, QVector2D(hw, hw + 1.0f));
        }
        for (int g = 0; g < m_groups.size(); ++g) {
            const Group &group = m_groups.at(g);
            if (!group.ready || !group.visible || !m_groupFull[g])
                continue;
            setTimeWindow(g, false);
            m_lineProg->setUniformValue(m_uLineColor, groupColor(g));
            for (const Batch &batch : group.batches) {
                gl->glBindBuffer(GL_ARRAY_BUFFER, batch.vbo);
                setLineAttribs(0);
                gl->glDrawElements(GL_TRIANGLES, batch.indexCount, GL_UNSIGNED_SHORT, nullptr);
            }
        }
        for (int g = 0; g < m_groups.size(); ++g) {
            if (!m_groups[g].visible || m_groupFull[g] || m_groupPieces[g].isEmpty())
                continue;
            m_lineProg->setUniformValue(m_uLineColor, groupColor(g));
            setTimeWindow(g, false);
            for (const Piece &p : qAsConst(m_groupPieces[g])) {
                gl->glBindBuffer(GL_ARRAY_BUFFER, m_groups.at(g).batches.at(p.batch).vbo);
                setLineAttribs(qintptr(p.first) * 4 * qintptr(sizeof(LineVertex)));
                gl->glDrawElements(GL_TRIANGLES, p.count * 6, GL_UNSIGNED_SHORT, nullptr);
            }
        }
    }
    // 动态缓冲按组连续存放（只含要显示的航迹）；超过一批的部分移动属性指针偏移继续画
    auto drawRange = [&](const GroupRange &r, int stride, const std::function<void(qintptr)> &setAttribs) {
        for (int done = 0; done < r.count; done += kQuadsPerBatch) {
            const int n = qMin(kQuadsPerBatch, r.count - done);
            setAttribs(qintptr(r.first + done) * 4 * stride);
            gl->glDrawElements(GL_TRIANGLES, n * 6, GL_UNSIGNED_SHORT, nullptr);
        }
    };
    auto drawRanges = [&](GLuint vbo, const QVector<GroupRange> &ranges, int stride,
                          const std::function<void(qintptr)> &setAttribs,
                          const std::function<void(int)> &setGroup) {
        gl->glBindBuffer(GL_ARRAY_BUFFER, vbo);
        for (int g = 0; g < ranges.size(); ++g) {
            if (ranges[g].count == 0)
                continue;
            setGroup(g);
            drawRange(ranges[g], stride, setAttribs);
        }
    };
    if (m_replay) {
        if (m_colorMode == TrackColorMode::ByTrack || !m_mutedTracks.isEmpty()) {
            gl->glBindBuffer(GL_ARRAY_BUFFER, m_headVbo);
            for (const TrackHeadSpan &sp : qAsConst(m_headSpans)) {
                setTimeWindow(m_trackGroup.at(sp.track), true);
                const bool muted = m_mutedTracks.contains(sp.track);
                const float useHw = muted ? mutedHw : hw;
                m_lineProg->setUniformValue(m_uLineHalfWidth, QVector2D(useHw, useHw + 1.0f));
                m_lineProg->setUniformValue(m_uLineColor, muted ? kMutedColor : trackColorVec(sp.track));
                drawRange(GroupRange{sp.first, sp.count}, sizeof(LineVertex), setLineAttribs);
            }
            m_lineProg->setUniformValue(m_uLineHalfWidth, QVector2D(hw, hw + 1.0f));
        } else {
            drawRanges(m_headVbo, m_headRanges, sizeof(LineVertex), setLineAttribs,
                       [&](int g) {
                           setTimeWindow(g, true);
                           m_lineProg->setUniformValue(m_uLineColor, groupColor(g));
                       });
        }
    }
    // 悬停：同一条航迹用红色宽线再画一遍，压在其他航迹上面
    if (hover) {
        m_lineProg->setUniformValue(m_uLineHalfWidth, QVector2D(hoverHw, hoverHw + 1.0f));
        m_lineProg->setUniformValue(m_uLineColor, kHoverColor);
        drawTrackPieces(m_hoverTrack);
        if (m_replay && m_hoverHead.count > 0) {
            setTimeWindow(m_trackGroup.at(m_hoverTrack), true);
            gl->glBindBuffer(GL_ARRAY_BUFFER, m_headVbo);
            drawRange(m_hoverHead, sizeof(LineVertex), setLineAttribs);
        }
        m_hoverDrawn = true;
    }
    for (int a = 0; a < 5; ++a)
        gl->glDisableVertexAttribArray(GLuint(a));
    m_lineProg->release();

    // ---- 端点 ----
    m_dotProg->bind();
    m_dotProg->setUniformValue(m_uDotMvp, mvp);
    m_dotProg->setUniformValue(m_uDotViewport, vp);
    m_dotProg->setUniformValue(m_uDotEye, m_eye);
    gl->glEnableVertexAttribArray(0);
    gl->glEnableVertexAttribArray(1);
    auto setDotAttribs = [gl](qintptr off) {
        const GLsizei stride = kDotStride * sizeof(float);
        gl->glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void *>(off));
        gl->glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void *>(off + 3 * sizeof(float)));
    };
    if (m_colorMode == TrackColorMode::ByTrack || !m_mutedTracks.isEmpty()) {
        gl->glBindBuffer(GL_ARRAY_BUFFER, m_dotVbo);
        for (int dIdx = 0; dIdx < m_dotTracks.size(); ++dIdx) {
            const int ti = m_dotTracks[dIdx];
            const bool muted = m_mutedTracks.contains(ti);
            if (muted) {
                m_dotProg->setUniformValue(m_uDotColor, QVector4D(kMutedColor.toVector3D(), 0.28f));
                m_dotProg->setUniformValue(m_uDotRadius, m_groups[m_trackGroup[ti]].radiusPx * 0.65f * dpr);
            } else {
                const QColor c = trackColor(ti);
                m_dotProg->setUniformValue(m_uDotColor, QVector4D(float(c.redF()), float(c.greenF()), float(c.blueF()), 1.0f));
                m_dotProg->setUniformValue(m_uDotRadius, m_groups[m_trackGroup[ti]].radiusPx * dpr);
            }
            drawRange(GroupRange{dIdx, 1}, kDotStride * sizeof(float), setDotAttribs);
        }
    } else {
        drawRanges(m_dotVbo, m_dotRanges, kDotStride * sizeof(float), setDotAttribs,
                   [&](int g) {
                       m_dotProg->setUniformValue(m_uDotColor, QVector4D(groupColor(g).toVector3D(), 1.0f));
                       m_dotProg->setUniformValue(m_uDotRadius, m_groups[g].radiusPx * dpr);
                   });
    }
    if (hover && m_hoverDot >= 0) {
        m_dotProg->setUniformValue(m_uDotColor, kHoverColor);
        m_dotProg->setUniformValue(m_uDotRadius, m_groups[m_trackGroup[m_hoverTrack]].radiusPx * kHoverDotScale * dpr);
        drawRange(GroupRange{m_hoverDot, 1}, kDotStride * sizeof(float), setDotAttribs);
    }
    // 点迹：直径 m_ptDotPx（RadarView pixelSize 是直径），黑色描边
    m_ptDotsDrawn = 0;
    if (!m_ptDots.isEmpty()) {
        m_dotProg->setUniformValue(m_uDotRadius, m_ptDotPx * 0.5f * dpr + 1.0f);
        for (const DotTrack &d : qAsConst(m_ptDots)) {
            if (!trackShown(d.track))
                continue;
            const int n = dotShownCount(d);
            if (n <= 0)
                continue;
            gl->glBindBuffer(GL_ARRAY_BUFFER, d.vbo);
            const QColor color = trackColor(d.track);
            m_dotProg->setUniformValue(m_uDotColor, QVector4D(float(color.redF()), float(color.greenF()),
                                                              float(color.blueF()), 1.0f));
            drawRange(GroupRange{0, n}, kDotStride * sizeof(float), setDotAttribs);
            m_ptDotsDrawn += n;
        }
    }
    gl->glDisableVertexAttribArray(0);
    gl->glDisableVertexAttribArray(1);
    m_dotProg->release();

    gl->glBindBuffer(GL_ARRAY_BUFFER, 0);
    gl->glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    gl->glDepthMask(GL_TRUE);
    gl->glEnable(GL_DEPTH_TEST);        // 恢复，后续帧的瓦片还要用
    gl->glDisable(GL_BLEND);
}

// ---------------------------------------------------------------
//  拾取（纯 CPU）
// ---------------------------------------------------------------
// 与静态线段完全相同的折线（含细分点），每个顶点记下它所在线段的结束时刻
void TrackLayer::ensurePickCache() const
{
    if (m_pickVersion == m_store->version())
        return;
    m_pickVersion = m_store->version();
    const QVector<Track> &tracks = m_store->tracks();
    for (int i = 0; i < tracks.size(); ++i) {
        const QVector<TrackPoint> &pts = trackPoints(tracks[i]);
        PickTrack &pk = m_pick[m_trackKeys.at(i)];
        if (pk.input.isSharedWith(pts))
            continue;
        pk = PickTrack();
        pk.input = pts;
        if (pts.isEmpty())
            continue;
        ++m_pickRebuilds;
        pk.pos.reserve(pts.size());
        pk.t.reserve(pts.size());
        pk.pos.append(scenePos(pts[0].lon, pts[0].lat, kAltitudeM));
        pk.t.append(pts[0].t);
        pk.t0.append(pts[0].t);
        for (int j = 1; j < pts.size(); ++j) {
            const TrackPoint &a = pts[j - 1], &b = pts[j];
            if (a.lat == b.lat && a.lon == b.lon)
                continue;
            forEachPiece(a.lon, a.lat, b.lon, b.lat, [&](const QVector3D &, const QVector3D &p1) {
                pk.pos.append(p1);
                pk.t.append(b.t);
                pk.t0.append(a.t);
            }, m_sceneGcj);
        }
        QVector3D lo = pk.pos[0], hi = pk.pos[0];
        for (const QVector3D &p : qAsConst(pk.pos)) {
            lo = QVector3D(qMin(lo.x(), p.x()), qMin(lo.y(), p.y()), qMin(lo.z(), p.z()));
            hi = QVector3D(qMax(hi.x(), p.x()), qMax(hi.y(), p.y()), qMax(hi.z(), p.z()));
        }
        pk.bmin = lo;
        pk.bmax = hi;
    }
}

int TrackLayer::pick(const QMatrix4x4 &mvp, const QVector3D &eye, const QSizeF &viewport,
                     const QPointF &pos, float tolPx) const
{
    // 图层还没按最新数据重建过（尚未绘制）时不拾取，避免下标与分组对不上
    if (!m_quadIbo || !m_store || m_inputVersion != m_store->version() || m_groups.isEmpty())
        return -1;
    ensurePickCache();
    ensureRanges();
    const QVector<Track> &tracks = m_store->tracks();
    const float w = float(qMax(1.0, viewport.width())), h = float(qMax(1.0, viewport.height()));
    const QVector2D mouse(float(pos.x()), float(pos.y()));

    const QVector4D r0 = mvp.row(0), r1 = mvp.row(1), r2 = mvp.row(2), r3 = mvp.row(3);
    QVector4D planes[6] = { r3 + r0, r3 - r0, r3 + r1, r3 - r1, r3 + r2, r3 - r2 };
    for (QVector4D &p : planes)
        p /= p.toVector3D().length();

    qint64 winLo = std::numeric_limits<qint64>::min(), winHi = std::numeric_limits<qint64>::max();
    if (m_replay) {
        winHi = m_replayTime;
        if (m_trailSeconds > 0.0)
            winLo = m_replayTime - qint64(m_trailSeconds * 1000.0);
    }

    // 屏幕坐标；在地球背面（被椭球挡住）或相机后方返回 false
    auto project = [&](const QVector3D &p, QVector2D *s) {
        if (QVector3D::dotProduct(p, eye - p) < 0.0f)
            return false;
        const QVector4D c = mvp * QVector4D(p, 1.0f);
        if (c.w() < 1e-6f)
            return false;
        *s = QVector2D((c.x() / c.w() + 1.0f) * 0.5f * w, (1.0f - c.y() / c.w()) * 0.5f * h);
        return true;
    };
    auto segDist = [&mouse](const QVector2D &a, const QVector2D &b) {
        const QVector2D ab = b - a;
        const float l2 = QVector2D::dotProduct(ab, ab);
        const float f = l2 > 0.0f ? qBound(0.0f, QVector2D::dotProduct(mouse - a, ab) / l2, 1.0f) : 0.0f;
        return (a + ab * f - mouse).length();
    };

    int best = -1;
    float bestScore = tolPx;
    for (int i = 0; i < tracks.size(); ++i) {
        if (!trackShown(i))
            continue;
        const PickTrack &pk = m_pick.constFind(m_trackKeys.at(i)).value();
        if (pk.pos.isEmpty())
            continue;
        const QVector3D c = (pk.bmin + pk.bmax) * 0.5f;
        const float rad = (pk.bmax - pk.bmin).length() * 0.5f + 1e-4f;
        bool outside = false;
        for (const QVector4D &p : planes)
            if (QVector3D::dotProduct(p.toVector3D(), c) + p.w() < -rad) {
                outside = true;
                break;
            }
        if (outside)
            continue;

        // 线段：回放时只算已经走过（且在拖尾窗口内）的部分，与着色器裁剪一致
        QVector2D prev;
        bool prevOk = project(pk.pos[0], &prev);
        for (int k = 1; k < pk.pos.size(); ++k) {
            if (pk.t[k] > winHi)
                break;
            QVector2D cur;
            const bool curOk = project(pk.pos[k], &cur);
            const bool inFilter = !m_filterOn || (pk.t0[k] >= m_filterMin && pk.t[k] <= m_filterMax);
            if (prevOk && curOk && pk.t[k] >= winLo && inFilter) {
                const float d = segDist(prev, cur);
                if (d < bestScore) {
                    bestScore = d;
                    best = i;
                }
            }
            prev = cur;
            prevOk = curOk;
        }

        // 动态上传按帧发布。失败时端点表已清空，静态线段仍可单独命中。
        if (m_endpoints.isEmpty())
            continue;
        // 端点（回放时为插值位置）和回放头部段；端点按圆点半径算命中
        const QVector<TrackPoint> &pts = trackPoints(tracks[i]);
        if (pts.isEmpty() || m_lo[i] > m_hi[i])
            continue;
        double lon = pts[m_hi[i]].lon, lat = pts[m_hi[i]].lat;
        int last = m_hi[i];
        if (m_replay && !replayPosition(pts, m_lo[i], m_hi[i], m_replayTime, &lon, &lat, &last))
            continue;
        QVector2D dot;
        if (!project(scenePos(lon, lat, kAltitudeM), &dot))
            continue;
        const float radius = m_groups[m_trackGroup[i]].radiusPx;
        const float dd = qMax(0.0f, (dot - mouse).length() - qMax(0.0f, radius - tolPx));
        if (dd < bestScore) {
            bestScore = dd;
            best = i;
        }
        QVector2D a;
        if (m_replay && project(scenePos(pts[last].lon, pts[last].lat, kAltitudeM), &a)) {
            const float d = segDist(a, dot);
            if (d < bestScore) {
                bestScore = d;
                best = i;
            }
        }
    }
    return best;
}

bool TrackLayer::isTrackShownIgnoringGroups(int index) const
{
    if (!m_store || index < 0 || index >= m_store->size())
        return false;
    if (!m_mask.isEmpty() && (index >= m_mask.size() || !m_mask[index]))
        return false;
    return m_isoTracks.isEmpty() || m_isoTracks.contains(index);
}

int TrackLayer::pointDotCount() const
{
    return m_ptDotsDrawn;
}

QColor TrackLayer::trackColor(int index) const
{
    if (!m_store || index < 0 || index >= m_store->size())
        return QColor(Qt::white);
    if (m_colorMode == TrackColorMode::ByTrack)
        return trackBatchColor(m_store->tracks()[index]);
    if (index >= m_trackGroup.size())
        return QColor(Qt::white);
    return m_groups[m_trackGroup[index]].color;
}

// RadarView pointDotRenderer.ts checkPointDotHit：屏幕距离阈值 max(点径 + 30, 60)
bool TrackLayer::hasPointDots(int track) const
{
    return m_store && track >= 0 && track < m_store->size() && m_ptDotKeys.contains(m_store->tracks().at(track).key());
}

bool TrackLayer::pickPointDot(const QMatrix4x4 &mvp, const QVector3D &eye, const QSizeF &viewport,
                              const QPointF &pos, int track, int *pointIndex) const
{
    if (!m_quadIbo || !m_store || m_ptDotsDirty || m_inputVersion != m_store->version())
        return false;
    const float w = float(qMax(1.0, viewport.width())), h = float(qMax(1.0, viewport.height()));
    const float threshold = qMax(m_ptDotPx + 30.0f, 60.0f);
    float best = threshold * threshold;
    bool found = false;
    for (const DotTrack &d : m_ptDots) {
        if (d.track != track || !trackShown(d.track))
            continue;
        const int n = dotShownCount(d);
        for (int k = 0; k < n; ++k) {
            const QVector3D &p = d.pos[k];
            if (QVector3D::dotProduct(p, eye - p) < 0.0f)
                continue;
            const QVector4D c = mvp * QVector4D(p, 1.0f);
            if (c.w() < 1e-6f)
                continue;
            const float sx = (c.x() / c.w() + 1.0f) * 0.5f * w, sy = (1.0f - c.y() / c.w()) * 0.5f * h;
            const float dx = sx - float(pos.x()), dy = sy - float(pos.y());
            const float d2 = dx * dx + dy * dy;
            if (d2 < best) {
                best = d2;
                *pointIndex = d.firstPoint + k;
                found = true;
            }
        }
    }
    return found;
}
