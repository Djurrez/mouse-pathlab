"""Checks for mousepath.dll: python tests/test_mousepath.py (after build.ps1)."""
import os
import random
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "examples"))
from mousepath import Profile  # noqa: E402

KEYS = ("start.delayMs", "fitts.a", "fitts.b", "sub.primaryShare", "over.prob", "bend.amp")


def recordings(profile, n, rng):
    out = []
    for i in range(n):
        width = rng.choice((10, 24, 60))
        start = (rng.randrange(40, 760), rng.randrange(40, 560))
        target = start
        while abs(target[0] - start[0]) + abs(target[1] - start[1]) < 150:
            target = (rng.randrange(40, 760), rng.randrange(40, 560))
        out.append(([(*start, 0.0)] + profile.generate(start, target, width, seed=5000 + i), target, width))
    return out


rng = random.Random(3)
default = Profile()

# Rules every path must follow
for i in range(2000):
    start, target = [(rng.randrange(800), rng.randrange(600)) for _ in range(2)]
    if start == target:
        continue
    path = default.generate(start, target, rng.choice((5, 20, 100)), seed=i)
    assert path[-1][:2] == target, "last point must be the target"
    times = [0.0] + [t for _, _, t in path]
    assert all(b > a for a, b in zip(times, times[1:])), "times must increase"
assert default.generate((0, 0), (300, 200), seed=9) == default.generate((0, 0), (300, 200), seed=9)

# Someone with a very different style: the fit has to find them back
other = Profile()
for key, value in zip(KEYS, (220, 120, 210, 0.6, 0.6, 0.15)):
    other[key] = value
fitted = Profile()
report = fitted.fit(recordings(other, 150, rng))
print(f"mismatch {report.before:.2f} -> {report.after:.2f}")
for key in KEYS:
    print(f"  {key:18} default {default[key]:7.3f}  person {other[key]:7.3f}  fitted {fitted[key]:7.3f}")
assert report.after < report.before * 0.35
try:
    Profile().fit(recordings(other, 10, rng))
    raise AssertionError("10 recordings must be refused")
except ValueError:
    pass
print("OK")
