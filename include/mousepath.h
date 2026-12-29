/* mousepath: plan, measure and fit human-like mouse movements. Pure computation (no windows, no input injection, no threads)
 * behind a plain C interface, so it can be used from C, C++, Python, C#, Java, ...
 *
 * Model: a path is a sum of submovements (a primary swing with an endpoint error, sometimes an overshoot, then corrections).
 * Each submovement has a minimum-jerk velocity profile with an early peak. The total duration follows Fitts' law
 * (a + b * log2(D/W + 1)). On top of that: sideways bend, launch error, occasional drift (Cauchy), micro tremor
 * (Ornstein-Uhlenbeck) and slow tremor. Noise fades out towards the end, so the last point is exactly the target.
 * All parameters live in one table (mp_param_*), so a UI can list them automatically.
 */
#ifndef MOUSEPATH_H
#define MOUSEPATH_H

#include <stdint.h>

#if defined(MOUSEPATH_STATIC) || !defined(_WIN32)
#define MP_API
#elif defined(MOUSEPATH_BUILD)
#define MP_API __declspec(dllexport)
#else
#define MP_API __declspec(dllimport)
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define MP_VERSION 1

typedef struct MpProfile MpProfile; /* opaque: the value of every parameter */

typedef struct {
    int32_t x, y; /* pixels */
    double t;     /* ms (absolute: request.nowMs + time since the start) */
} MpPoint;

typedef struct {
    double startX, startY;   /* current cursor position ("anchor", not part of the output) */
    double targetX, targetY; /* end point; the last point is exactly here */
    double targetWidth;      /* target width in px (Fitts); <= 0 means 20 */
    int useBounds;           /* 1 = keep all points inside the bounds */
    double boundsX, boundsY, boundsW, boundsH;
    double nowMs;      /* time of the anchor; output times are > nowMs */
    uint64_t seed;     /* same seed + profile + request = same path */
} MpRequest;

typedef enum {
    MP_OK = 0,
    MP_AT_TARGET = 1,       /* start == target: no points */
    MP_TINY = 2,            /* distance < 2 px: only the target */
    MP_BOUNDS_FALLBACK = 3, /* target outside the bounds: moved inside */
    MP_ERROR = -1
} MpStatus;

typedef struct {
    int status;           /* MpStatus */
    int pointCount;
    double durationMs;
    int submovements;     /* primary + corrections */
    int overshoot;        /* 1 = the primary swing was planned past the target */
} MpInfo;

typedef struct {
    int pointCount;
    double durationMs;
    double arcPx;          /* length of the path */
    double chordPx;        /* straight distance start-target */
    double straightness;   /* arc / chord (1 = straight) */
    double avgSpeed;       /* px/s */
    double peakSpeed;      /* px/s */
    double peakAt;         /* time of the peak as a fraction of the duration */
    double lateralDevPx;   /* largest distance to the straight line */
    int overshoot;         /* 1 = the path went past the target (along the axis, > 2 px) */
} MpMetrics;

/* Parameter table */
MP_API int mp_param_count(void);
MP_API const char* mp_param_key(int index);   /* e.g. "fitts.b" */
MP_API const char* mp_param_group(int index); /* e.g. "Duration (Fitts)" */
MP_API const char* mp_param_label(int index);
MP_API const char* mp_param_help(int index);
MP_API double mp_param_min(int index);
MP_API double mp_param_max(int index);
MP_API double mp_param_default(int index);
MP_API int mp_param_index(const char* key); /* -1 = unknown */

/* Profiles */
MP_API MpProfile* mp_profile_create(void); /* with default values */
MP_API MpProfile* mp_profile_clone(const MpProfile* profile);
MP_API void mp_profile_destroy(MpProfile* profile);
MP_API void mp_profile_reset(MpProfile* profile);
MP_API double mp_profile_get(const MpProfile* profile, int index);
MP_API void mp_profile_set(MpProfile* profile, int index, double value); /* clamped to [min, max] */
MP_API int mp_profile_load(MpProfile* profile, const char* path);       /* 1 = ok; unknown keys are ignored */
MP_API int mp_profile_save(const MpProfile* profile, const char* path); /* 1 = ok */

/* Plan a path: writes at most `capacity` points and returns the number of points (or -1). `info` may be NULL. */
MP_API int mp_generate(const MpProfile* profile, const MpRequest* request, MpPoint* out, int capacity, MpInfo* info);

/* Pick a click point inside a rectangular target (biased towards the center) */
MP_API void mp_aim_point(const MpProfile* profile, double x, double y, double w, double h, uint64_t seed, double* outX, double* outY);

/* Measure: `points` includes the start point (anchor) as its first point */
MP_API void mp_measure(const MpPoint* points, int count, double targetX, double targetY, MpMetrics* metrics);

/* Put a recording on a fixed time step (last position per step, unchanged positions dropped), so that recordings of a
 * 1000 Hz mouse can be compared with generated paths. `out` needs room for `count` points; returns the number written. */
MP_API int mp_resample(const MpPoint* points, int count, double stepMs, MpPoint* out);

/* Fit: adjust a profile so that generated paths resemble recorded ones */
typedef struct {
    const MpPoint* points; /* anchor (the click on the start) first, the click on the target last */
    int count;
    double targetX, targetY, targetWidth; /* center and width of the target */
} MpTrace;

typedef struct {
    int used, skipped;    /* recordings; skipped = too short, too slow or clicked far from the target */
    double before, after; /* mismatch with the recordings (0 = identical distributions), on seeds the search did not see */
} MpFitReport;

#define MP_FIT_MIN_TRACES 20

/* Called regularly with 0..1; return 0 to cancel. */
typedef int (*MpProgress)(double fraction, void* user);

/* Starts from the values in `profile` and overwrites them. iterations <= 0 = default. `progress` and `report` may be NULL.
 * Returns 1 = fitted, 0 = fewer than MP_FIT_MIN_TRACES usable recordings, -1 = cancelled (profile unchanged in both). */
MP_API int mp_fit(MpProfile* profile, const MpTrace* traces, int count, uint64_t seed, int iterations, MpProgress progress,
                  void* user, MpFitReport* report);

#ifdef __cplusplus
}
#endif

#endif
