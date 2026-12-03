#pragma once

#include "refcam/fov-model.hpp"
#include "refcam/refcam-types.hpp"

#include <string>
#include <vector>

namespace netdev::refcam {

enum class ModelKind {
    Auto = 0,  // pick the candidate with the lowest leave-one-out error
    Affine,    // 3 terms
    Poly2,     // 6 terms
    Poly3,     // 10 terms
    ThinPlate, // smoothing thin-plate spline (+ affine part)
};

const char *modelKindName(ModelKind kind);
ModelKind modelKindFromName(const std::string &name);

// Smooth scalar function f(x, y) fitted by least squares (polynomials) or a regularized
// thin-plate spline. Inputs are normalized internally (centered, isotropic scale).
class ScalarField {
public:
    bool fit(const std::vector<Vec2> &xy, const std::vector<double> &values, ModelKind kind, double lambda);
    double eval(double x, double y) const;
    bool isValid() const { return m_valid; }

private:
    ModelKind m_kind = ModelKind::Affine;
    bool m_valid = false;
    double m_mx = 0.0, m_my = 0.0, m_scale = 1.0;
    std::vector<Vec2> m_centers;  // TPS centers (normalized)
    std::vector<double> m_weights; // TPS kernel weights
    std::vector<double> m_coef;    // polynomial / affine coefficients
};

struct FitOptions {
    ModelKind kind = ModelKind::Auto;
    // PTZ field of view (ONVIF units) used to express errors as a fraction of the view.
    double panScale = 1.0;
    double tiltScale = 1.0;
    // A point is rejected when its leave-one-out error exceeds this fraction of the FOV
    // AND 3.5x the median leave-one-out error.
    double outlierThreshold = 0.05;
    bool rejectOutliers = true;
};

struct PointReport {
    int index = -1;            // index into the calibration's point list
    double residual = 0.0;     // |model - point| (fraction of FOV)
    double looResidual = 0.0;  // leave-one-out prediction error (fraction of FOV)
    bool inlier = true;
};

struct FitReport {
    bool ok = false;
    ModelKind kind = ModelKind::Affine;
    double lambda = 0.0;
    double rms = 0.0;    // in-sample RMS error (fraction of FOV)
    double looRms = 0.0; // leave-one-out RMS (honest estimate of click accuracy at this depth)
    int inliers = 0;
    int used = 0;
    std::vector<PointReport> points;
    std::string message;
};

// (u, v) -> (pan, tilt) for a single depth layer, with its numerical inverse.
class DirectionalMap {
public:
    FitReport fit(const std::vector<CalPoint> &points, const std::vector<int> &indices, const FitOptions &opts);
    bool isValid() const { return m_valid; }
    bool forward(double u, double v, double &pan, double &tilt) const;
    bool inverse(double pan, double tilt, double &u, double &v) const;

private:
    bool fitFields(const std::vector<Vec2> &uv, const std::vector<Vec2> &pt, ModelKind kind, double lambda);

    bool m_valid = false;
    ScalarField m_pan, m_tilt; // forward
    ScalarField m_u, m_v;      // inverse initial guess
};

struct PairCalibration {
    std::string referenceId;
    std::string ptzKey;
    std::string referenceName;
    std::string ptzName;
    int refWidth = 0;
    int refHeight = 0;
    ModelKind kind = ModelKind::Auto;
    std::string updatedAtIso;
    std::vector<CalPoint> points;
};

struct Coverage {
    int cellsCovered = 0;
    int cellsTotal = 0;
    double hullArea = 0.0; // convex hull area of the points (fraction of the image)
};

Coverage computeCoverage(const std::vector<CalPoint> &points, int grid = 4);

// True when a partial calibration is spread enough (>= 4 points, convex hull >= 4% of the
// image) to predict where the PTZ should look for the next target.
bool canPredictFromPartial(const std::vector<CalPoint> &points);

// Full reference -> PTZ mapping (one or two depth layers).
class RefPtzMapping {
public:
    // Fits every layer that has enough points. `fov` (optional) normalizes the errors.
    bool fit(const PairCalibration &cal, const FovModel *fov, const FitOptions &base = FitOptions());
    bool isValid() const { return m_layers[0].isValid() || m_layers[1].isValid(); }
    bool hasLayer(int layer) const { return layer >= 0 && layer < 2 && m_layers[layer].isValid(); }
    bool hasTwoLayers() const { return hasLayer(0) && hasLayer(1); }
    const FitReport &report(int layer) const { return m_reports[layer < 0 || layer > 1 ? 0 : layer]; }

    // depthBlend: 0 = main layer, 1 = second layer (ignored with a single layer).
    bool refToPtz(double u, double v, double depthBlend, double &pan, double &tilt) const;
    bool ptzToRef(double pan, double tilt, double depthBlend, double &u, double &v) const;

    // Outline of the PTZ view (rectangle in pan/tilt space at the pose's zoom) projected
    // into the reference image. `perEdge` points per side (>= 1).
    std::vector<Vec2> aimPolygon(const PtzPose &pose, const FovModel &fov, double depthBlend, int perEdge = 4) const;

    // Box (two opposite corners, normalized) -> pan/tilt of its center and the zoom at
    // which it fills the PTZ view. Without a FOV model, zoom is left at `currentZoom` and
    // the function returns false for `zoomValid`.
    bool boxToPtz(const Vec2 &a, const Vec2 &b, const FovModel *fov, double depthBlend, double currentZoom,
                  double zoomMin, double zoomMax, PtzPose &out, bool &zoomValid) const;

private:
    DirectionalMap m_layers[2];
    FitReport m_reports[2];
};

} // namespace netdev::refcam
