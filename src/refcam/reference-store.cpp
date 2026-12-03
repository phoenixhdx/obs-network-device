#include "refcam/reference-store.hpp"

#include "core/device-types.hpp"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QUuid>

namespace netdev {

namespace {

QString safeName(const QString &key)
{
    const QString s = sanitizeCameraKeyPart(key);
    return s.isEmpty() ? QStringLiteral("unknown") : s;
}

bool writeJson(const QString &path, const QJsonObject &obj)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    f.write(QJsonDocument(obj).toJson(QJsonDocument::Indented));
    return f.commit();
}

bool readJson(const QString &path, QJsonObject &out)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        return false;
    }
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return false;
    }
    out = doc.object();
    return true;
}

} // namespace

ReferenceStore::ReferenceStore(QString referenceDir, QString camerasDir)
    : m_refDir(std::move(referenceDir)), m_camerasDir(std::move(camerasDir))
{
}

QString ReferenceStore::newReferenceId()
{
    return QStringLiteral("ref_") + QUuid::createUuid().toString(QUuid::Id128).left(12);
}

QString ReferenceStore::defaultColor(int index)
{
    static const char *palette[] = {"#22d3ee", "#f59e0b", "#a78bfa", "#34d399", "#f472b6", "#60a5fa", "#facc15", "#fb7185", "#4ade80"};
    return QString::fromLatin1(palette[static_cast<size_t>(index < 0 ? 0 : index) % (sizeof(palette) / sizeof(palette[0]))]);
}

QVector<ReferenceCameraConfig> ReferenceStore::loadReferences() const
{
    QVector<ReferenceCameraConfig> out;
    QJsonObject root;
    if (!readJson(QDir(m_refDir).filePath(QStringLiteral("references.json")), root)) {
        return out;
    }
    for (const QJsonValue &v : root.value(QStringLiteral("references")).toArray()) {
        const QJsonObject o = v.toObject();
        ReferenceCameraConfig r;
        r.id = o.value(QStringLiteral("id")).toString();
        if (r.id.isEmpty()) {
            continue;
        }
        r.name = o.value(QStringLiteral("name")).toString();
        r.sourceUuid = o.value(QStringLiteral("sourceUuid")).toString();
        r.sourceName = o.value(QStringLiteral("sourceName")).toString();
        r.sourceKind = o.value(QStringLiteral("sourceKind")).toString();
        r.selectedPtz = o.value(QStringLiteral("selectedPtz")).toInt(0);
        r.avoidProgram = o.value(QStringLiteral("avoidProgram")).toBool(false);
        r.depthBlend = o.value(QStringLiteral("depthBlend")).toDouble(0.0);
        for (const QJsonValue &pv : o.value(QStringLiteral("ptzs")).toArray()) {
            const QJsonObject po = pv.toObject();
            ReferencePtzLink l;
            l.cameraKey = po.value(QStringLiteral("cameraKey")).toString();
            if (l.cameraKey.isEmpty()) {
                continue;
            }
            l.fallbackHostKey = po.value(QStringLiteral("fallbackHostKey")).toString();
            l.displayName = po.value(QStringLiteral("displayName")).toString();
            l.color = po.value(QStringLiteral("color")).toString();
            for (const QJsonValue &sv : po.value(QStringLiteral("extraSourceUuids")).toArray()) {
                l.extraSourceUuids << sv.toString();
            }
            r.ptzs.push_back(l);
        }
        out.push_back(r);
    }
    return out;
}

bool ReferenceStore::saveReferences(const QVector<ReferenceCameraConfig> &refs) const
{
    QJsonArray arr;
    for (const ReferenceCameraConfig &r : refs) {
        QJsonObject o;
        o.insert(QStringLiteral("id"), r.id);
        o.insert(QStringLiteral("name"), r.name);
        o.insert(QStringLiteral("sourceUuid"), r.sourceUuid);
        o.insert(QStringLiteral("sourceName"), r.sourceName);
        o.insert(QStringLiteral("sourceKind"), r.sourceKind);
        o.insert(QStringLiteral("selectedPtz"), r.selectedPtz);
        o.insert(QStringLiteral("avoidProgram"), r.avoidProgram);
        o.insert(QStringLiteral("depthBlend"), r.depthBlend);
        QJsonArray ptzs;
        for (const ReferencePtzLink &l : r.ptzs) {
            QJsonObject po;
            po.insert(QStringLiteral("cameraKey"), l.cameraKey);
            po.insert(QStringLiteral("fallbackHostKey"), l.fallbackHostKey);
            po.insert(QStringLiteral("displayName"), l.displayName);
            po.insert(QStringLiteral("color"), l.color);
            po.insert(QStringLiteral("extraSourceUuids"), QJsonArray::fromStringList(l.extraSourceUuids));
            ptzs.append(po);
        }
        o.insert(QStringLiteral("ptzs"), ptzs);
        arr.append(o);
    }
    QJsonObject root;
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("references"), arr);
    return writeJson(QDir(m_refDir).filePath(QStringLiteral("references.json")), root);
}

QString ReferenceStore::calibrationPath(const QString &referenceId, const QString &cameraKey) const
{
    return QDir(m_refDir).filePath(QStringLiteral("calibrations/%1/%2.json").arg(safeName(referenceId), safeName(cameraKey)));
}

QString ReferenceStore::fovPath(const QString &cameraKey) const
{
    return QDir(m_camerasDir).filePath(QStringLiteral("%1/fov-model.json").arg(safeName(cameraKey)));
}

bool ReferenceStore::saveCalibration(const refcam::PairCalibration &cal) const
{
    if (cal.referenceId.empty() || cal.ptzKey.empty()) {
        return false;
    }
    QJsonObject o;
    o.insert(QStringLiteral("version"), 1);
    o.insert(QStringLiteral("referenceId"), QString::fromStdString(cal.referenceId));
    o.insert(QStringLiteral("ptzKey"), QString::fromStdString(cal.ptzKey));
    o.insert(QStringLiteral("referenceName"), QString::fromStdString(cal.referenceName));
    o.insert(QStringLiteral("ptzName"), QString::fromStdString(cal.ptzName));
    o.insert(QStringLiteral("refWidth"), cal.refWidth);
    o.insert(QStringLiteral("refHeight"), cal.refHeight);
    o.insert(QStringLiteral("model"), QString::fromLatin1(refcam::modelKindName(cal.kind)));
    o.insert(QStringLiteral("updatedAt"), cal.updatedAtIso.empty()
                                              ? QDateTime::currentDateTimeUtc().toString(Qt::ISODate)
                                              : QString::fromStdString(cal.updatedAtIso));
    QJsonArray pts;
    for (const refcam::CalPoint &p : cal.points) {
        QJsonObject po;
        po.insert(QStringLiteral("u"), p.u);
        po.insert(QStringLiteral("v"), p.v);
        po.insert(QStringLiteral("pan"), p.pan);
        po.insert(QStringLiteral("tilt"), p.tilt);
        po.insert(QStringLiteral("zoom"), p.zoom);
        po.insert(QStringLiteral("layer"), p.layer);
        po.insert(QStringLiteral("enabled"), p.enabled);
        po.insert(QStringLiteral("automatic"), p.automatic);
        pts.append(po);
    }
    o.insert(QStringLiteral("points"), pts);
    return writeJson(calibrationPath(QString::fromStdString(cal.referenceId), QString::fromStdString(cal.ptzKey)), o);
}

bool ReferenceStore::loadCalibration(const QString &referenceId, const QString &cameraKey, const QString &fallbackKey,
                                     refcam::PairCalibration &out) const
{
    QJsonObject o;
    if (!readJson(calibrationPath(referenceId, cameraKey), o) &&
        (fallbackKey.isEmpty() || !readJson(calibrationPath(referenceId, fallbackKey), o))) {
        return false;
    }
    out = refcam::PairCalibration();
    out.referenceId = referenceId.toStdString();
    out.ptzKey = cameraKey.toStdString();
    out.referenceName = o.value(QStringLiteral("referenceName")).toString().toStdString();
    out.ptzName = o.value(QStringLiteral("ptzName")).toString().toStdString();
    out.refWidth = o.value(QStringLiteral("refWidth")).toInt();
    out.refHeight = o.value(QStringLiteral("refHeight")).toInt();
    out.kind = refcam::modelKindFromName(o.value(QStringLiteral("model")).toString().toStdString());
    out.updatedAtIso = o.value(QStringLiteral("updatedAt")).toString().toStdString();
    for (const QJsonValue &v : o.value(QStringLiteral("points")).toArray()) {
        const QJsonObject po = v.toObject();
        refcam::CalPoint p;
        p.u = po.value(QStringLiteral("u")).toDouble();
        p.v = po.value(QStringLiteral("v")).toDouble();
        p.pan = po.value(QStringLiteral("pan")).toDouble();
        p.tilt = po.value(QStringLiteral("tilt")).toDouble();
        p.zoom = po.value(QStringLiteral("zoom")).toDouble();
        p.layer = po.value(QStringLiteral("layer")).toInt(0) == 1 ? 1 : 0;
        p.enabled = po.value(QStringLiteral("enabled")).toBool(true);
        p.automatic = po.value(QStringLiteral("automatic")).toBool(true);
        out.points.push_back(p);
    }
    return true;
}

bool ReferenceStore::removeCalibration(const QString &referenceId, const QString &cameraKey) const
{
    return QFile::remove(calibrationPath(referenceId, cameraKey));
}

bool ReferenceStore::saveFovModel(const QString &cameraKey, const refcam::FovModel &model) const
{
    QJsonObject o;
    o.insert(QStringLiteral("version"), 1);
    o.insert(QStringLiteral("updatedAt"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    QJsonArray arr;
    for (const refcam::FovSample &s : model.samples()) {
        QJsonObject so;
        so.insert(QStringLiteral("zoom"), s.zoom);
        so.insert(QStringLiteral("panGain"), s.panGain);
        so.insert(QStringLiteral("tiltGain"), s.tiltGain);
        arr.append(so);
    }
    o.insert(QStringLiteral("samples"), arr);
    return writeJson(fovPath(cameraKey), o);
}

bool ReferenceStore::loadFovModel(const QString &cameraKey, const QString &fallbackKey, refcam::FovModel &out) const
{
    QJsonObject o;
    if (!readJson(fovPath(cameraKey), o) && (fallbackKey.isEmpty() || !readJson(fovPath(fallbackKey), o))) {
        return false;
    }
    std::vector<refcam::FovSample> samples;
    for (const QJsonValue &v : o.value(QStringLiteral("samples")).toArray()) {
        const QJsonObject so = v.toObject();
        samples.push_back(refcam::FovSample{so.value(QStringLiteral("zoom")).toDouble(),
                                            so.value(QStringLiteral("panGain")).toDouble(),
                                            so.value(QStringLiteral("tiltGain")).toDouble()});
    }
    out.setSamples(samples);
    return out.isValid();
}

} // namespace netdev
