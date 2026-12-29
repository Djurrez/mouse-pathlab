// Parameter table. One entry per parameter: enum name, key (JSON), group, label, default, min, max, help.
// "x D" means a fraction of the distance between start and target.
#pragma once

#define MP_PARAMS(X)                                                                                                            \
    X(BucketMs, "out.bucketMs", "Output", "Time step (ms)", 8, 1, 50, "Fixed time between two points (125 Hz = 8 ms).")         \
    X(MinPoints, "out.minPoints", "Output", "Min. points", 2, 1, 50, "Fewer points: the time step gets smaller.")               \
    X(MaxPoints, "out.maxPoints", "Output", "Max. points", 400, 10, 2000, "More points: the time step gets larger.")            \
    X(DelayMs, "start.delayMs", "Reaction", "Delay before moving (ms)", 110, 0, 800,                                            \
      "Time between the request and the first step (log-normal, rounded to the time step). 0 = immediately.")                   \
    X(DelaySigma, "start.delaySigma", "Reaction", "Delay spread (log)", 0.35, 0, 1, "")                                         \
    X(FittsA, "fitts.a", "Duration (Fitts)", "a (ms)", 300, 0, 600,                                                             \
      "Fixed time per movement: MT = a + b * log2(D/W + 1) (total, from the first step).")                                      \
    X(FittsB, "fitts.b", "Duration (Fitts)", "b (ms/bit)", 134, 20, 400, "Extra time per bit of difficulty.")                   \
    X(FittsNoise, "fitts.noise", "Duration (Fitts)", "Spread (log)", 0.18, 0, 0.6, "Log-normal spread of the duration.")        \
    X(FittsMin, "fitts.minMs", "Duration (Fitts)", "Min. duration (ms)", 70, 10, 500, "")                                       \
    X(FittsMax, "fitts.maxMs", "Duration (Fitts)", "Max. duration (ms)", 2500, 200, 6000, "")                                   \
    X(PeakAt, "vel.peakAt", "Velocity profile", "Peak at (fraction)", 0.42, 0.2, 0.6,                                           \
      "Where the velocity peaks; people speed up faster than they slow down (peak before 0.5).")                                \
    X(PrimaryShare, "sub.primaryShare", "Submovements", "Share of the primary swing", 0.38, 0.15, 1,                            \
      "Part of the total duration for the first swing; the rest is the slow approach (corrections).")                           \
    X(Reach, "sub.reach", "Submovements", "Primary reach", 0.94, 0.75, 1.05,                                                    \
      "Where the primary swing aims (x D); corrections follow.")                                                                \
    X(EndSigma, "sub.endSigma", "Submovements", "End error along the axis (x D)", 0.03, 0, 0.2, "")                             \
    X(LatSigma, "sub.latSigma", "Submovements", "End error sideways (x D)", 0.02, 0, 0.1, "")                                   \
    X(MaxCorrections, "sub.maxCorrections", "Submovements", "Max. corrections", 3, 0, 4, "")                                    \
    X(CorrectionPx, "sub.thresholdPx", "Submovements", "Correct from (px)", 2, 0, 40,                                           \
      "Remaining distance above which another correction follows (otherwise the cursor glides onto the target).")               \
    X(Overlap, "sub.overlap", "Submovements", "Overlap", 0.18, 0, 0.6,                                                          \
      "Part of a submovement during which the next one already starts (fraction of its duration).")                             \
    X(CorrectionScatter, "sub.scatter", "Submovements", "Correction scatter (x W)", 0.06, 0, 0.5,                               \
      "End error of an intermediate correction, as a fraction of the target width.")                                            \
    X(OvershootProb, "over.prob", "Overshoot", "Probability", 0.2, 0, 1, "Chance that the primary swing aims past the target.") \
    X(OvershootAmount, "over.amount", "Overshoot", "Amount (x D)", 0.035, 0, 0.3, "")                                           \
    X(OvershootMinD, "over.minDistance", "Overshoot", "From distance (px)", 40, 0, 1500, "")                                    \
    X(BendAmp, "bend.amp", "Sideways bend", "Size (x D)", 0.055, 0, 0.4, "Average bend of the primary swing.")                  \
    X(BendSigma, "bend.sigma", "Sideways bend", "Spread (x D)", 0.055, 0, 0.3, "")                                              \
    X(BendTwinProb, "bend.twinProb", "Sideways bend", "S-bend probability", 0.2, 0, 1, "Two bulges (one side, then the other).") \
    X(BendSide, "bend.side", "Sideways bend", "Preferred side", 0.55, 0, 1, "Chance that the bend goes to the preferred side.") \
    X(LaunchDeg, "launch.deg", "Launch", "Angle error (degrees)", 3, 0, 30, "Direction error in the first part.")               \
    X(LandSigma, "land.sigma", "Landing", "Landing noise (px)", 0.5, 0, 6, "Small 2D deviation just before the target.")        \
    X(DriftProb, "drift.prob", "Drift (Cauchy)", "Probability", 0.18, 0, 1, "Now and then a larger excursion halfway.")         \
    X(DriftScale, "drift.scale", "Drift (Cauchy)", "Scale (x D)", 0.015, 0, 0.1, "Cauchy distributed (heavy tail), limited to 0.25 x D.") \
    X(OuSigma, "ou.sigma", "Micro tremor (OU)", "Sigma (px)", 0.12, 0, 3, "Ornstein-Uhlenbeck noise on x and y.")               \
    X(OuTheta, "ou.theta", "Micro tremor (OU)", "Pull back (1/s)", 30, 1, 200, "How fast the noise returns to 0.")              \
    X(LfAmp, "lf.amp", "Slow tremor", "Amplitude (px)", 0.2, 0, 5, "Slow sway (physiological tremor).")                         \
    X(LfHz, "lf.hz", "Slow tremor", "Frequency (Hz)", 4, 0.5, 15, "")                                                           \
    X(Hyper, "hyper.sigma", "Variation per path", "Parameter spread", 0.15, 0, 0.6,                                             \
      "Duration, peak and bend vary per path by this log-normal factor.")                                                       \
    X(AimSigma, "aim.sigma", "Click point", "Spread (x half size)", 0.25, 0, 1,                                                 \
      "mp_aim_point: normally distributed around the center, limited to the target.")                                           \
    X(AimFloor, "aim.floorPx", "Click point", "Minimum spread (px)", 1.8, 0, 10,                                                \
      "Motor limit: never more precise than this, even on small targets.")

namespace mousepath {

enum Param {
#define MP_ENUM(name, key, group, label, def, lo, hi, help) name,
    MP_PARAMS(MP_ENUM)
#undef MP_ENUM
        ParamCount
};

struct ParamDef {
    const char* key;
    const char* group;
    const char* label;
    double def, min, max;
    const char* help;
};

extern const ParamDef kParams[ParamCount];

} // namespace mousepath

struct MpProfile {
    double values[mousepath::ParamCount];
    double operator[](mousepath::Param p) const { return values[p]; }
};
