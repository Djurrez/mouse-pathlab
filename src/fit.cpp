// Fitting a profile to recordings.
//  1. Direct estimates for what can be read off the recordings: reaction time, Fitts' law, click spread.
//  2. A random search over the shape parameters. Every candidate generates paths for the same start/target pairs as the
//     recordings (with fixed seeds); the score compares the distributions of a number of features. A small penalty keeps
//     parameters that the recordings say little about close to where they started.
#include <algorithm>
#include <cmath>
#include <iterator>
#include <random>
#include <vector>

#include "../include/mousepath.h"
#include "params.h"

using namespace mousepath;

namespace {

enum Feature { Onset, DurationEasy, DurationHard, Peak, PeakTime, Quarter, Half, Straight, Lateral, Over, FeatureCount };

// Smallest scale per feature, so that a very consistent person does not blow up the score
constexpr double kMinScale[FeatureCount] = {15, 0.08, 0.08, 0.1, 0.04, 0.05, 0.03, 0.01, 0.01, 0.01};

using Path = std::vector<MpPoint>;

struct Sample {
    double onset = 0, id = 0, mt = 0, peak = 0, peakTime = 0, quarter = 0, half = 0, straight = 0, lateral = 0, over = 0;
};

struct Trial {
    MpRequest request{};
    Sample sample;
};

bool describe(const Path& p, double width, Sample& s) {
    if (p.size() < 5) return false;
    const double dx = p.back().x - p[0].x, dy = p.back().y - p[0].y, distance = std::hypot(dx, dy);
    if (distance < 30) return false;
    const double ux = dx / distance, uy = dy / distance;
    const double begin = p[1].t;
    s.onset = begin - p[0].t;
    s.mt = p.back().t - begin;
    if (s.mt <= 0) return false;
    s.id = std::log2(distance / width + 1);
    double arc = 0;
    size_t j = 0;
    bool quarter = false, half = false;
    for (size_t i = 1; i < p.size(); i++) {
        arc += std::hypot(p[i].x - p[i - 1].x, p[i].y - p[i - 1].y);
        const double rx = p[i].x - p[0].x, ry = p[i].y - p[0].y;
        const double along = (rx * ux + ry * uy) / distance;
        s.over = std::max(s.over, along - 1);
        s.lateral = std::max(s.lateral, std::abs(rx * uy - ry * ux) / distance);
        // Speed over a window of at least 16 ms: single steps are too noisy
        while (j + 1 < i && p[i].t - p[j + 1].t >= 16) j++;
        const double dt = p[i].t - p[j].t;
        if (j > 0 && dt >= 16) {
            const double speed = std::hypot(p[i].x - p[j].x, p[i].y - p[j].y) / dt * 1000;
            if (speed > s.peak) {
                s.peak = speed;
                s.peakTime = ((p[i].t + p[j].t) / 2 - begin) / s.mt;
            }
        }
        // Part of the distance covered after a quarter and half of the time
        const double part = (p[i].t - begin) / s.mt;
        if (!quarter && part >= 0.25) { s.quarter = along; quarter = true; }
        if (!half && part >= 0.5) { s.half = along; half = true; }
    }
    s.straight = std::log(std::max(1.0, arc / distance));
    return s.peak > 0;
}

using Features = std::vector<double>[FeatureCount];

struct Line { double a = 0, b = 0, middle = 0; };

void collect(const Sample& s, const Line& line, Features& out) {
    const double expected = std::max(50.0, line.a + line.b * s.id);
    out[Onset].push_back(s.onset);
    out[s.id < line.middle ? DurationEasy : DurationHard].push_back(std::log(s.mt / expected));
    out[Peak].push_back(std::log(s.peak));
    out[PeakTime].push_back(s.peakTime);
    out[Quarter].push_back(s.quarter);
    out[Half].push_back(s.half);
    out[Straight].push_back(s.straight);
    out[Lateral].push_back(s.lateral);
    out[Over].push_back(s.over);
}

double quantile(const std::vector<double>& sorted, double q) {
    const double at = q * (sorted.size() - 1);
    const size_t i = static_cast<size_t>(at);
    return i + 1 < sorted.size() ? sorted[i] + (sorted[i + 1] - sorted[i]) * (at - i) : sorted.back();
}

double median(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    return quantile(v, 0.5);
}

struct Goal {
    std::vector<Trial> trials;
    Line line;
    Features human;
    double scale[FeatureCount]{};
    int perTrial = 1;

    // Average distance between the quantiles of recorded and generated features, in standard deviations of the recordings
    double mismatch(const MpProfile& profile, uint64_t seed) const {
        Features model;
        Path path;
        std::vector<MpPoint> buffer(2048);
        for (size_t i = 0; i < trials.size(); i++) {
            for (int k = 0; k < perTrial; k++) {
                MpRequest r = trials[i].request;
                r.seed = seed + i * 104729ull + k * 7919ull;
                const int n = mp_generate(&profile, &r, buffer.data(), static_cast<int>(buffer.size()), nullptr);
                path.assign(1, {static_cast<int32_t>(r.startX), static_cast<int32_t>(r.startY), 0});
                path.insert(path.end(), buffer.begin(), buffer.begin() + std::max(n, 0));
                Sample s;
                if (describe(path, r.targetWidth, s)) collect(s, line, model);
            }
        }
        double sum = 0;
        int used = 0;
        for (int f = 0; f < FeatureCount; f++) {
            if (human[f].empty()) continue;
            used++;
            if (model[f].empty()) { sum += 5; continue; }
            std::sort(model[f].begin(), model[f].end());
            double d = 0;
            for (int q = 1; q < 20; q++) d += std::abs(quantile(human[f], q / 20.0) - quantile(model[f], q / 20.0));
            sum += d / 19 / scale[f];
        }
        return sum / used;
    }
};

// Least squares: mt = a + b * id. Falls back to the current slope when the difficulty hardly varies.
Line fittsLine(const std::vector<Trial>& trials, double fallbackB) {
    double mx = 0, my = 0, xx = 0, xy = 0;
    std::vector<double> ids;
    for (const Trial& t : trials) { mx += t.sample.id; my += t.sample.mt; ids.push_back(t.sample.id); }
    mx /= trials.size();
    my /= trials.size();
    for (const Trial& t : trials) {
        xx += (t.sample.id - mx) * (t.sample.id - mx);
        xy += (t.sample.id - mx) * (t.sample.mt - my);
    }
    Line line;
    line.b = xx / trials.size() > 0.1 ? std::clamp(xy / xx, 20.0, 400.0) : fallbackB;
    line.a = my - line.b * mx;
    line.middle = median(ids);
    return line;
}

} // namespace

extern "C" {

int mp_resample(const MpPoint* points, int count, double stepMs, MpPoint* out) {
    if (!points || !out || count <= 0) return 0;
    out[0] = points[0];
    if (stepMs <= 0) {
        std::copy(points, points + count, out);
        return count;
    }
    int n = 1;
    for (int i = 1; i < count; i++) {
        const double step = std::ceil((points[i].t - points[0].t) / stepMs - 1e-6);
        const bool lastInStep = i + 1 == count || std::ceil((points[i + 1].t - points[0].t) / stepMs - 1e-6) > step;
        if (!lastInStep || (points[i].x == out[n - 1].x && points[i].y == out[n - 1].y)) continue;
        out[n++] = {points[i].x, points[i].y, points[0].t + std::max(1.0, step) * stepMs};
    }
    return n;
}

int mp_fit(MpProfile* profile, const MpTrace* traces, int count, uint64_t seed, int iterations, MpProgress progress, void* user,
           MpFitReport* report) {
    MpFitReport local{};
    MpFitReport& result = report ? *report : local;
    result = {};
    if (!profile || !traces) return 0;
    if (iterations <= 0) iterations = 1500;
    std::mt19937_64 rng(seed ? seed : 1);

    Goal goal;
    std::vector<double> offsets, halves; // click offset per axis and half the target width
    for (int i = 0; i < count; i++) {
        const MpTrace& t = traces[i];
        Trial trial;
        const double width = t.targetWidth > 0 ? t.targetWidth : 20;
        if (t.points && t.count >= 5) {
            Path path(t.count);
            path.resize(mp_resample(t.points, t.count, (*profile)[BucketMs], path.data()));
            const MpPoint& end = path.back();
            const double missX = end.x - t.targetX, missY = end.y - t.targetY;
            if (describe(path, width, trial.sample) && std::hypot(missX, missY) <= width / 2 + 12 && trial.sample.mt < 4000 &&
                trial.sample.onset < 1500) {
                trial.request.startX = path[0].x;
                trial.request.startY = path[0].y;
                trial.request.targetX = end.x;
                trial.request.targetY = end.y;
                trial.request.targetWidth = width;
                goal.trials.push_back(trial);
                for (double miss : {missX, missY}) { offsets.push_back(miss); halves.push_back(width / 2); }
                continue;
            }
        }
        result.skipped++;
    }
    result.used = static_cast<int>(goal.trials.size());
    if (result.used < MP_FIT_MIN_TRACES) return 0;

    // A few hundred paths per candidate is enough; more recordings than that: a random part
    std::shuffle(goal.trials.begin(), goal.trials.end(), rng);
    if (goal.trials.size() > 400) goal.trials.resize(400);
    goal.perTrial = std::max(1, 400 / static_cast<int>(goal.trials.size()));
    goal.line = fittsLine(goal.trials, (*profile)[FittsB]);
    for (const Trial& t : goal.trials) collect(t.sample, goal.line, goal.human);
    for (int f = 0; f < FeatureCount; f++) {
        auto& v = goal.human[f];
        if (v.empty()) continue;
        std::sort(v.begin(), v.end());
        // Robust standard deviation (middle 68 %)
        goal.scale[f] = std::max(kMinScale[f], (quantile(v, 0.84) - quantile(v, 0.16)) / 2);
    }

    const MpProfile original = *profile;
    MpProfile best = original;
    auto set = [&](MpProfile& p, Param i, double v) { p.values[i] = std::clamp(v, kParams[i].min, kParams[i].max); };

    // Direct estimates
    const auto& onset = goal.human[Onset];
    // The first visible step comes a little after the start of the movement
    set(best, DelayMs, std::max(1.0, quantile(onset, 0.5) - 1.5 * best[BucketMs]));
    set(best, DelaySigma, std::log(std::max(1.0, quantile(onset, 0.84)) / std::max(1.0, quantile(onset, 0.16))) / 2);
    set(best, FittsA, goal.line.a);
    set(best, FittsB, goal.line.b);
    // Click point: offset^2 = (sigma * W/2)^2 + floor^2, by least squares
    {
        const double n = static_cast<double>(offsets.size());
        double mx = 0, my = 0, xx = 0, xy = 0;
        for (size_t i = 0; i < offsets.size(); i++) { mx += halves[i] * halves[i] / n; my += offsets[i] * offsets[i] / n; }
        for (size_t i = 0; i < offsets.size(); i++) {
            const double x = halves[i] * halves[i] - mx;
            xx += x * x;
            xy += x * (offsets[i] * offsets[i] - my);
        }
        if (xx > 1) {
            const double slope = std::clamp(xy / xx, 0.0, my / mx);
            set(best, AimSigma, std::sqrt(slope));
            set(best, AimFloor, std::sqrt(std::max(0.0, my - slope * mx)));
        }
    }

    // Random search
    const Param search[] = {DelayMs, DelaySigma, FittsA, FittsB, FittsNoise, PeakAt, PrimaryShare, Reach, EndSigma, LatSigma,
                            Overlap, OvershootProb, OvershootAmount, BendAmp, BendSigma, BendTwinProb, LaunchDeg, DriftProb, Hyper};
    const MpProfile prior = best;
    auto cost = [&](const MpProfile& p) {
        double penalty = 0;
        for (Param i : search) {
            const double d = (p[i] - prior[i]) / (kParams[i].max - kParams[i].min);
            penalty += d * d;
        }
        return goal.mismatch(p, seed) + 0.05 * penalty;
    };
    double bestCost = cost(best);
    std::normal_distribution<double> normal;
    std::uniform_int_distribution<size_t> pick(0, std::size(search) - 1);
    for (int i = 0; i < iterations; i++) {
        if (progress && i % 10 == 0 && !progress(static_cast<double>(i) / iterations, user)) return -1;
        const double size = 0.15 * std::pow(0.1, static_cast<double>(i) / iterations);
        MpProfile next = best;
        for (int k = 1 + static_cast<int>(rng() % 3); k > 0; k--) {
            const Param q = search[pick(rng)];
            set(next, q, next[q] + normal(rng) * size * (kParams[q].max - kParams[q].min));
        }
        const double c = cost(next);
        if (c < bestCost) { best = next; bestCost = c; }
    }
    if (progress) progress(1, user);

    // Report on seeds the search did not use
    for (uint64_t k = 1; k <= 5; k++) {
        result.before += goal.mismatch(original, seed + k * 1000000007ull) / 5;
        result.after += goal.mismatch(best, seed + k * 1000000007ull) / 5;
    }
    *profile = best;
    return 1;
}

} // extern "C"
