# mouse-pathlab

Make a mouse movement model that moves like **you**. Record some clicks, press one button, and get a small JSON profile that
generates new paths in your style: your speed, your curves, your overshoots, your reaction time.

![PathLab](docs/screenshot.png)

## Make your own model (about 5 minutes)

1. Download the zip from [Releases](../../releases/latest), unpack it and start `pathlab.exe`. Nothing to install (Windows 10
   version 1903 or later, 64-bit). The exe is not signed, so Windows SmartScreen may warn: *More info* > *Run anyway*, or
   build it yourself (see below).
2. **Record.** Click *Start recording*. Click the orange start, move to the green target, click it. The target becomes the next
   start. Move the way you normally do. 20 recordings is the minimum, 100 or more works better.
3. **Fit.** Click *Fit model to my recordings* and wait 10 to 20 seconds. The table on the right compares the model with you.
4. **Save.** You now have `mousepath-profile.json`.

Recordings are stored in `mousepath-human.csv` next to the exe and are loaded again next time, so you can add more later and fit
again. Nothing is sent anywhere. A recording of how you move is personal, so think before you share that file.

Want to tweak? Every parameter is a slider under *All parameters*, with the effect visible right away. *Play* shows a path in
real time.

## Use the profile

`mousepath.dll` generates the paths. It only calculates: you get a list of points with times, and moving a cursor along them is up
to you. The same seed always gives the same path; use a new seed for every movement.

Python (`examples/mousepath.py`, no packages needed):

```python
from mousepath import Profile

me = Profile("mousepath-profile.json")
for x, y, t in me.generate(start=(100, 100), target=(700, 420), width=24, seed=42):
    print(x, y, t)   # t = ms after the start
```

C / C++ (`include/mousepath.h`, link with `mousepath.lib`):

```c
MpProfile* me = mp_profile_create();
mp_profile_load(me, "mousepath-profile.json");

MpRequest r = {0};
r.startX = 100; r.startY = 100;
r.targetX = 700; r.targetY = 420; r.targetWidth = 24;
r.seed = 42;

MpPoint points[2048];
int n = mp_generate(me, &r, points, 2048, NULL);
mp_profile_destroy(me);
```

It is a plain C interface, so C#, Java, Rust and others can call it too. `mp_aim_point` picks a click position inside a target,
`mp_fit` does the fitting without the app (`python mousepath.py --fit mousepath-human.csv my-profile.json`).

## How it works

- A path is a sum of **submovements**: a fast primary swing that lands near the target, sometimes past it, followed by
  corrections. Each one has a minimum-jerk velocity profile with an early peak.
- The duration follows **Fitts' law**: `a + b * log2(distance / width + 1)`.
- On top of that: a sideways bend, a launch error, occasional drift and a little tremor. The last point is always exactly the
  target.
- **Fitting** reads reaction time, Fitts' law and click spread directly from your recordings. A random search then adjusts the
  shape until generated and recorded paths have similar distributions of duration, peak speed, straightness, sideways deviation,
  overshoot and progress over time.

The number after fitting is the average difference between those distributions, in standard deviations: 0 means identical.

Limits: parameters can partly compensate for each other (for example overshoot and reach), so two fits can look alike with
different values. Tremor, time step and the number of corrections are not fitted. Recordings are straight point-to-click
movements; dragging and scrolling are not covered.

## Build

Visual Studio 2022 or later with *Desktop development with C++*:

```
powershell -ExecutionPolicy Bypass -File build.ps1
python tests/test_mousepath.py
```

| Folder | |
|---|---|
| `include`, `src` | the model: planning, measuring, fitting (no dependencies) |
| `app` | PathLab, the Windows app |
| `examples` | Python binding |
| `third_party/imgui` | [Dear ImGui](https://github.com/ocornut/imgui) 1.91.9 (MIT) |

## License

[MIT](LICENSE)
