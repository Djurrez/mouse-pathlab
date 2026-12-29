"""Use mousepath.dll from Python (64-bit, no packages needed).

    python mousepath.py                                     generate a path with the default profile
    python mousepath.py mousepath-profile.json              ... with your own profile
    python mousepath.py --fit mousepath-human.csv out.json  fit a profile without the app
"""
import csv
import ctypes as C
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))


class Point(C.Structure):
    _fields_ = [("x", C.c_int32), ("y", C.c_int32), ("t", C.c_double)]


class Request(C.Structure):
    _fields_ = [(n, C.c_double) for n in ("startX", "startY", "targetX", "targetY", "targetWidth")] + [("useBounds", C.c_int)] \
        + [(n, C.c_double) for n in ("boundsX", "boundsY", "boundsW", "boundsH", "nowMs")] + [("seed", C.c_uint64)]


class Trace(C.Structure):
    _fields_ = [("points", C.POINTER(Point)), ("count", C.c_int)] + [(n, C.c_double) for n in ("targetX", "targetY", "targetWidth")]


class FitReport(C.Structure):
    _fields_ = [("used", C.c_int), ("skipped", C.c_int), ("before", C.c_double), ("after", C.c_double)]


PROGRESS = C.CFUNCTYPE(C.c_int, C.c_double, C.c_void_p)


def _load():
    for path in (os.path.join(HERE, "mousepath.dll"), os.path.join(HERE, "..", "mousepath.dll"),
                 os.path.join(HERE, "..", "build", "mousepath.dll")):
        if os.path.exists(path):
            return C.CDLL(os.path.abspath(path))
    raise FileNotFoundError("mousepath.dll not found next to this script, one folder up or in build/")


lib = _load()
lib.mp_profile_create.restype = C.c_void_p
lib.mp_profile_destroy.argtypes = [C.c_void_p]
lib.mp_profile_load.argtypes = lib.mp_profile_save.argtypes = [C.c_void_p, C.c_char_p]
lib.mp_profile_get.argtypes, lib.mp_profile_get.restype = [C.c_void_p, C.c_int], C.c_double
lib.mp_profile_set.argtypes = [C.c_void_p, C.c_int, C.c_double]
lib.mp_param_index.argtypes = [C.c_char_p]
lib.mp_generate.argtypes = [C.c_void_p, C.POINTER(Request), C.POINTER(Point), C.c_int, C.c_void_p]
lib.mp_fit.argtypes = [C.c_void_p, C.POINTER(Trace), C.c_int, C.c_uint64, C.c_int, PROGRESS, C.c_void_p, C.POINTER(FitReport)]


class Profile:
    def __init__(self, path=None):
        self._p = lib.mp_profile_create()
        if path and not lib.mp_profile_load(self._p, os.fsencode(path)):
            raise OSError(f"cannot read {path}")

    def __del__(self):
        if getattr(self, "_p", None):
            lib.mp_profile_destroy(self._p)

    def __getitem__(self, key):
        return lib.mp_profile_get(self._p, self._index(key))

    def __setitem__(self, key, value):
        lib.mp_profile_set(self._p, self._index(key), value)

    @staticmethod
    def _index(key):
        i = lib.mp_param_index(key.encode())
        if i < 0:
            raise KeyError(key)
        return i

    def save(self, path):
        if not lib.mp_profile_save(self._p, os.fsencode(path)):
            raise OSError(f"cannot write {path}")

    def generate(self, start, target, width=20, seed=1):
        """List of (x, y, t): t in ms after the start. Same seed = same path."""
        request = Request(startX=start[0], startY=start[1], targetX=target[0], targetY=target[1], targetWidth=width, seed=seed)
        buffer = (Point * 2048)()
        n = lib.mp_generate(self._p, C.byref(request), buffer, len(buffer), None)
        return [(p.x, p.y, p.t) for p in buffer[:max(n, 0)]]

    def fit(self, traces, seed=1, iterations=0, progress=None):
        """traces: list of (points, target, width); points = [(x, y, t), ...] with the start first and the click last."""
        keep, items = [], (Trace * len(traces))()
        for item, (points, target, width) in zip(items, traces):
            array = (Point * len(points))(*points)
            keep.append(array)
            item.points, item.count = C.cast(array, C.POINTER(Point)), len(points)
            item.targetX, item.targetY, item.targetWidth = target[0], target[1], width
        report = FitReport()
        callback = PROGRESS(lambda f, _: (progress(f) if progress else None, 1)[1])
        if lib.mp_fit(self._p, items, len(traces), seed, iterations, callback, None, C.byref(report)) != 1:
            raise ValueError(f"only {report.used} usable recordings, at least 20 needed")
        return report


def read_recordings(path):
    runs = {}
    with open(path, newline="") as f:
        rows = csv.reader(f)
        next(rows)  # header: run,human,seed,targetx,targety,width,i,x,y,t
        for r in rows:
            if r[1] == "1":
                runs.setdefault(r[0], ([], (float(r[3]), float(r[4])), float(r[5])))[0].append((int(r[7]), int(r[8]), float(r[9])))
    return list(runs.values())


if __name__ == "__main__":
    if len(sys.argv) == 4 and sys.argv[1] == "--fit":
        profile = Profile()
        report = profile.fit(read_recordings(sys.argv[2]), progress=lambda f: print(f"\r{f:4.0%}", end="", flush=True))
        profile.save(sys.argv[3])
        print(f"\r{report.used} recordings used, {report.skipped} skipped; mismatch {report.before:.2f} -> {report.after:.2f}")
    else:
        for x, y, t in Profile(sys.argv[1] if len(sys.argv) > 1 else None).generate((100, 100), (700, 420), width=24, seed=42):
            print(f"{t:7.1f} ms  {x:4d}, {y:4d}")
