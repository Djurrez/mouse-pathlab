// Planning and measuring mouse paths (see mousepath.h for the model).
#include <algorithm>
#include <cmath>
#include <random>
#include <vector>

#include "../include/mousepath.h"
#include "params.h"

using namespace mousepath;

namespace {

constexpr double kPi = 3.14159265358979323846;

struct Vec {
    double x = 0, y = 0;
    Vec operator+(Vec o) const { return {x + o.x, y + o.y}; }
    Vec operator-(Vec o) const { return {x - o.x, y - o.y}; }
    Vec operator*(double s) const { return {x * s, y * s}; }
    double length() const { return std::hypot(x, y); }
    Vec normalized() const {
        const double l = length();
        return l > 1e-9 ? Vec{x / l, y / l} : Vec{1, 0};
    }
    Vec perpendicular() const { return {-y, x}; }
};

class Random {
public:
    explicit Random(uint64_t seed) : engine_(seed ? seed : 0x9e3779b97f4a7c15ull) {}
    double uniform(double lo = 0, double hi = 1) { return std::uniform_real_distribution<double>(lo, hi)(engine_); }
    double normal(double sigma = 1) { return sigma > 0 ? std::normal_distribution<double>(0, sigma)(engine_) : 0; }
    double lognormal(double sigma) { return std::exp(normal(sigma)); }
    bool chance(double p) { return uniform() < p; }
    double cauchy(double scale) { return scale * std::tan(kPi * (uniform() - 0.5)); }

private:
    std::mt19937_64 engine_;
};

// Minimum-jerk position (0..1) for normalized time x (0..1); velocity peak at x = 0.5
double minimumJerk(double x) {
    return x * x * x * (10 - 15 * x + 6 * x * x);
}

// One sideways bulge (0 at the edges, 1 in the middle, flat at the edges)
double bump(double x) {
    return 16 * x * x * (1 - x) * (1 - x);
}

// S-bend: first one side, then the other; normalized to a maximum of 1
double twinBump(double x) {
    return x * (1 - x) * (1 - 2 * x) / 0.0962250448649376;
}

// Launch error: peak around 1/3 of the movement, normalized to 1; starts with velocity 0
double launchShape(double x) {
    return x * x * std::pow(1 - x, 3) / 0.03456;
}

double smoothstep(double edge0, double edge1, double x) {
    const double t = std::clamp((x - edge0) / (edge1 - edge0), 0.0, 1.0);
    return t * t * (3 - 2 * t);
}

struct Submovement {
    Vec from, to;       // planned begin and end position
    double t0 = 0, duration = 1;
    double gamma = 1;   // time warp: puts the velocity peak at peakAt
    double bend = 0;    // sideways bend in px (signed)
    bool twin = false;
    double launch = 0;  // launch error in px (signed)

    // Progress along the movement (0..1); `x` = plain normalized time (for the sideways shapes: those must start
    // smoothly, and the time warp is steep at the start)
    double progress(double t, double& x) const {
        x = std::clamp((t - t0) / duration, 0.0, 1.0);
        return minimumJerk(std::pow(x, gamma));
    }
};

struct Plan {
    Vec start, target;
    std::vector<Submovement> moves;
    double total = 0;
    bool drift = false;
    double driftAmount = 0, driftCenter = 0, driftWidth = 1;
    Vec driftDirection;
    Vec landing;
    bool overshoot = false;

    Vec positionAt(double t) const {
        Vec p = start;
        for (const Submovement& m : moves) {
            double x = 0;
            const Vec d = m.to - m.from;
            p = p + d * m.progress(t, x);
            if (x > 0 && x < 1) {
                const Vec n = d.normalized().perpendicular();
                const double side = m.twin ? 0.6 * twinBump(x) : bump(x);
                p = p + n * (m.bend * side + m.launch * launchShape(x));
            }
        }
        if (drift) {
            const double z = (t - driftCenter) / driftWidth;
            p = p + driftDirection * (driftAmount * std::exp(-0.5 * z * z) * smoothstep(total, total * 0.8, t));
        }
        // Landing: small 2D deviation that is exactly 0 again at the end
        const double l = std::clamp((t - 0.75 * total) / (0.25 * total), 0.0, 1.0);
        p = p + landing * std::sin(kPi * l);
        return p;
    }
};

double fittsDuration(const MpProfile& p, Random& rng, double distance, double width, double factor) {
    const double id = std::log2(distance / width + 1);
    const double ms = (p[FittsA] + p[FittsB] * id) * rng.lognormal(p[FittsNoise]) * factor;
    return std::clamp(ms, p[FittsMin], p[FittsMax]);
}

double gammaFor(double peakAt) {
    return std::log(0.5) / std::log(std::clamp(peakAt, 0.05, 0.95));
}

Plan makePlan(const MpProfile& p, Random& rng, Vec start, Vec target, double width) {
    Plan plan;
    plan.start = start;
    plan.target = target;
    const Vec axis = target - start;
    const double distance = axis.length();
    const Vec u = axis.normalized();
    const Vec n = u.perpendicular();

    // Parameters that vary per path
    const double hyper = p[Hyper];
    const double durationFactor = rng.lognormal(hyper * 0.5);
    const double peakAt = std::clamp(p[PeakAt] * rng.lognormal(hyper * 0.3), 0.2, 0.6);
    const double bendFactor = rng.lognormal(hyper);

    // Primary swing: aims at reach x D with an end error; sometimes past the target on purpose
    // The wider the target, the less the swing falls short on purpose (Reach was measured on 24 px targets)
    const double reach = 1 - (1 - p[Reach]) * std::min(1.0, 24.0 / std::max(1.0, width));
    double along = distance * reach + rng.normal(p[EndSigma] * distance);
    if (distance >= p[OvershootMinD] && rng.chance(p[OvershootProb])) {
        along = distance * (1 + p[OvershootAmount] * rng.lognormal(0.3)) + rng.normal(p[EndSigma] * distance * 0.3);
        plan.overshoot = true;
    }
    const double lateral = rng.normal(p[LatSigma] * distance);
    Submovement primary;
    primary.from = start;
    primary.to = start + u * along + n * lateral;
    // Total duration follows Fitts; the first swing gets a part of it (fast), the corrections the rest (slow approach)
    const double totalDuration = fittsDuration(p, rng, distance, width, durationFactor);
    const double share = std::clamp(p[PrimaryShare] * rng.lognormal(hyper * 2.5), 0.15, 0.9);
    primary.duration = std::max(40.0, totalDuration * share);
    primary.gamma = gammaFor(peakAt);
    const double side = rng.chance(p[BendSide]) ? 1.0 : -1.0;
    primary.bend = (side * p[BendAmp] * bendFactor + rng.normal(p[BendSigma])) * distance;
    primary.twin = rng.chance(p[BendTwinProb]);
    primary.launch = std::tan(rng.normal(p[LaunchDeg]) * kPi / 180) * distance * 0.35;
    plan.moves.push_back(primary);

    // Corrections towards the target. The first one always happens (the slow approach); more only above the threshold.
    // Durations are Fitts weights first and are then scaled so that everything ends at the total duration.
    // Exception: when the first swing lands well inside a wide target, people often do not correct to the exact point;
    // the swing simply slows down. Always correcting would make the cursor crawl over the last 30-40 px.
    const int maxCorrections = std::max(1, static_cast<int>(p[MaxCorrections]));
    const double overlap = p[Overlap];
    bool landedInside = false;
    for (int k = 0; k < maxCorrections; k++) {
        const Submovement& previous = plan.moves.back();
        const Vec error = target - previous.to;
        // (People still correct regularly, so this only applies to half of the cases)
        if (k == 0 && width >= 24 && error.length() < width * 0.4 && rng.chance(0.5)) {
            landedInside = true;
            break;
        }
        if (error.length() <= (k == 0 ? 1.0 : p[CorrectionPx])) {
            break;
        }
        Submovement c;
        c.from = previous.to;
        const bool last = k == maxCorrections - 1 || error.length() < width * 0.5;
        c.to = last ? target : target + Vec{rng.normal(p[CorrectionScatter] * width), rng.normal(p[CorrectionScatter] * width)};
        c.duration = fittsDuration(p, rng, error.length(), width, 1.0);
        c.gamma = gammaFor(std::clamp(peakAt + 0.05, 0.2, 0.6));
        c.bend = rng.normal(p[BendSigma] * 0.5) * error.length();
        plan.moves.push_back(c);
        if (last) {
            break;
        }
    }
    // What is left (below the threshold) is absorbed by the last movement, so the path ends exactly on the target
    plan.moves.back().to = target;
    if (plan.moves.size() == 1) {
        // Slowed-down swing: a bit longer than the swing itself (it now covers the rest), not the full Fitts duration
        plan.moves[0].duration = landedInside ? std::min(totalDuration, plan.moves[0].duration * 1.3 + 40) : totalDuration;
    } else {
        // end = primary*(1-overlap) + s * (sum of the intermediate corrections*(1-overlap) + last) = total duration
        double weight = 0;
        for (size_t k = 1; k < plan.moves.size(); k++) {
            weight += plan.moves[k].duration * (k + 1 < plan.moves.size() ? 1 - overlap : 1.0);
        }
        double remaining = std::max(40.0, totalDuration - plan.moves[0].duration * (1 - overlap));
        // Wide target: a quick correction, no long crawling approach (that belongs to precision targets)
        if (width >= 24) remaining = std::min(remaining, std::max(200.0, plan.moves[0].duration * 1.0));
        const double scale = remaining / weight;
        for (size_t k = 1; k < plan.moves.size(); k++) {
            plan.moves[k].duration *= scale;
            plan.moves[k].t0 = plan.moves[k - 1].t0 + plan.moves[k - 1].duration * (1 - overlap);
        }
    }

    for (const Submovement& m : plan.moves) {
        plan.total = std::max(plan.total, m.t0 + m.duration);
    }
    if (rng.chance(p[DriftProb])) {
        plan.drift = true;
        plan.driftAmount = std::clamp(rng.cauchy(p[DriftScale] * distance), -0.25 * distance, 0.25 * distance);
        plan.driftCenter = plan.total * rng.uniform(0.3, 0.6);
        plan.driftWidth = plan.total * 0.12;
        plan.driftDirection = n;
    }
    plan.landing = {rng.normal(p[LandSigma]), rng.normal(p[LandSigma])};
    return plan;
}

} // namespace

extern "C" {

int mp_generate(const MpProfile* profile, const MpRequest* request, MpPoint* out, int capacity, MpInfo* info) {
    MpInfo local{};
    MpInfo& result = info ? *info : local;
    result = {};
    if (!profile || !request || (!out && capacity > 0)) {
        result.status = MP_ERROR;
        return -1;
    }
    const MpProfile& p = *profile;
    Random rng(request->seed);
    const Vec start{request->startX, request->startY};
    Vec target{request->targetX, request->targetY};
    const double width = request->targetWidth > 0 ? request->targetWidth : 20;
    result.status = MP_OK;

    auto inBounds = [&](double& x, double& y) {
        if (!request->useBounds) {
            return true;
        }
        const double cx = std::clamp(x, request->boundsX, request->boundsX + request->boundsW - 1);
        const double cy = std::clamp(y, request->boundsY, request->boundsY + request->boundsH - 1);
        const bool inside = cx == x && cy == y;
        x = cx;
        y = cy;
        return inside;
    };
    if (!inBounds(target.x, target.y)) {
        result.status = MP_BOUNDS_FALLBACK;
    }
    const int targetX = static_cast<int>(std::lround(target.x));
    const int targetY = static_cast<int>(std::lround(target.y));
    const double distance = (target - start).length();
    if (std::lround(start.x) == targetX && std::lround(start.y) == targetY) {
        result.status = MP_AT_TARGET;
        return 0;
    }
    if (distance < 2) {
        result.status = MP_TINY;
        if (capacity > 0) {
            out[0] = {targetX, targetY, request->nowMs + p[BucketMs]};
        }
        result.pointCount = capacity > 0 ? 1 : 0;
        result.durationMs = p[BucketMs];
        result.submovements = 1;
        return result.pointCount;
    }

    const Plan plan = makePlan(p, rng, start, target, width);

    // Time step: fixed, but within [minPoints, maxPoints]; the total duration becomes a multiple of the time step
    double bucket = p[BucketMs];
    int steps = static_cast<int>(std::ceil(plan.total / bucket));
    if (steps > p[MaxPoints]) {
        steps = static_cast<int>(p[MaxPoints]);
        bucket = plan.total / steps;
    } else if (steps < p[MinPoints]) {
        steps = static_cast<int>(p[MinPoints]);
        bucket = plan.total / steps;
    }
    const double total = steps * bucket;
    // Delay between request and first step (reaction), rounded to the time step so all times stay on the grid
    const double delay = p[DelayMs] > 0 ? std::round(p[DelayMs] * rng.lognormal(p[DelaySigma]) / bucket) * bucket : 0;
    const double t0 = request->nowMs + delay;

    // Noise: an OU process per axis and a slow sway; fades out at the start and the end
    const double dt = bucket / 1000.0;
    const double theta = p[OuTheta], sigma = p[OuSigma];
    const double ouStep = sigma * std::sqrt(1 - std::exp(-2 * theta * dt));
    const double ouKeep = std::exp(-theta * dt);
    double ouX = rng.normal(sigma), ouY = rng.normal(sigma);
    const double phaseX = rng.uniform(0, 2 * kPi), phaseY = rng.uniform(0, 2 * kPi);
    const double hz = p[LfHz] * rng.lognormal(0.2);

    std::vector<MpPoint> points;
    points.reserve(steps + 1);
    int lastX = static_cast<int>(std::lround(start.x)), lastY = static_cast<int>(std::lround(start.y));
    for (int i = 1; i <= steps; i++) {
        const double t = i * bucket;
        Vec pos = plan.positionAt(std::min(t, plan.total));
        ouX = ouX * ouKeep + rng.normal(ouStep);
        ouY = ouY * ouKeep + rng.normal(ouStep);
        const double envelope = smoothstep(0, total * 0.1, t) * smoothstep(total, total * 0.85, t);
        const double seconds = t / 1000.0;
        pos.x += envelope * (ouX + p[LfAmp] * std::sin(2 * kPi * hz * seconds + phaseX));
        pos.y += envelope * (ouY + p[LfAmp] * std::sin(2 * kPi * hz * seconds + phaseY));
        if (i == steps) {
            pos = target; // last point is exactly the target
        }
        inBounds(pos.x, pos.y);
        const int x = static_cast<int>(std::lround(pos.x)), y = static_cast<int>(std::lround(pos.y));
        // A mouse only reports changes: equal consecutive points are dropped
        if (x == lastX && y == lastY) {
            continue;
        }
        points.push_back({x, y, t0 + t});
        lastX = x;
        lastY = y;
    }
    // If the path already ended on the target, that is the last point; otherwise add it
    if (points.empty() || points.back().x != targetX || points.back().y != targetY) {
        points.push_back({targetX, targetY, t0 + total});
    }

    int count = static_cast<int>(points.size());
    if (capacity <= 0) {
        // Only the summary (info) was requested, no points
        result.pointCount = 0;
        result.durationMs = points.back().t - request->nowMs;
        result.submovements = static_cast<int>(plan.moves.size());
        result.overshoot = plan.overshoot ? 1 : 0;
        return 0;
    }
    if (count > capacity) {
        // Not enough room: keep the beginning and the target as the last point
        points[capacity - 1] = points.back();
        count = capacity;
    }
    std::copy(points.begin(), points.begin() + count, out);
    result.pointCount = count;
    result.durationMs = points[count - 1].t - request->nowMs;
    result.submovements = static_cast<int>(plan.moves.size());
    result.overshoot = plan.overshoot ? 1 : 0;
    return count;
}

void mp_aim_point(const MpProfile* profile, double x, double y, double w, double h, uint64_t seed, double* outX, double* outY) {
    Random rng(seed);
    const double s = profile ? (*profile)[AimSigma] : 0.25;
    const double floor = profile ? (*profile)[AimFloor] : 1.8;
    // The spread scales with the size of the target, but is never smaller than the motor limit
    const double cx = x + w / 2 + rng.normal(std::hypot(s * w / 2, floor));
    const double cy = y + h / 2 + rng.normal(std::hypot(s * h / 2, floor));
    *outX = std::clamp(cx, x, x + std::max(0.0, w - 1));
    *outY = std::clamp(cy, y, y + std::max(0.0, h - 1));
}

void mp_measure(const MpPoint* points, int count, double targetX, double targetY, MpMetrics* m) {
    *m = {};
    if (!points || count < 2) {
        m->pointCount = count > 0 ? count - 1 : 0;
        return;
    }
    const Vec start{static_cast<double>(points[0].x), static_cast<double>(points[0].y)};
    const Vec target{targetX, targetY};
    const Vec axis = target - start;
    const double chord = axis.length();
    const Vec u = axis.normalized();
    m->pointCount = count - 1; // the anchor does not count
    m->durationMs = points[count - 1].t - points[0].t;
    m->chordPx = chord;
    for (int i = 1; i < count; i++) {
        const Vec a{static_cast<double>(points[i - 1].x), static_cast<double>(points[i - 1].y)};
        const Vec b{static_cast<double>(points[i].x), static_cast<double>(points[i].y)};
        const double step = (b - a).length();
        m->arcPx += step;
        const double dt = points[i].t - points[i - 1].t;
        if (dt > 0) {
            const double speed = step / dt * 1000;
            if (speed > m->peakSpeed) {
                m->peakSpeed = speed;
                m->peakAt = m->durationMs > 0 ? ((points[i].t + points[i - 1].t) / 2 - points[0].t) / m->durationMs : 0;
            }
        }
        const Vec rel = b - start;
        const double lateral = std::abs(rel.x * u.y - rel.y * u.x);
        m->lateralDevPx = std::max(m->lateralDevPx, lateral);
        if (rel.x * u.x + rel.y * u.y > chord + 2) {
            m->overshoot = 1;
        }
    }
    m->straightness = chord > 0 ? m->arcPx / chord : 0;
    m->avgSpeed = m->durationMs > 0 ? m->arcPx / m->durationMs * 1000 : 0;
}

} // extern "C"
