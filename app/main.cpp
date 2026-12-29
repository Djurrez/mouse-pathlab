// pathlab.exe: make your own mouse model. Record your movements, fit the model to them, compare and save the profile.
//   Left:   1. record, 2. fit, 3. save; below that a preview and all parameters (automatically from the parameter table).
//   Middle: canvas with all paths. Click = new target, right click = new start.
//   Right:  measurements of the selected path, summary of model versus recordings, checks.

#include <Windows.h>
#include <d3d11.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"
#include "mousepath.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace {

//#region Window and D3D11

HWND g_hwnd = nullptr;
ID3D11Device* g_device = nullptr;
ID3D11DeviceContext* g_context = nullptr;
IDXGISwapChain* g_swapChain = nullptr;
ID3D11RenderTargetView* g_target = nullptr;
UINT g_resizeW = 0, g_resizeH = 0;

double nowMs() {
    static LARGE_INTEGER frequency = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return f;
    }();
    LARGE_INTEGER counter;
    QueryPerformanceCounter(&counter);
    return counter.QuadPart * 1000.0 / frequency.QuadPart;
}

// Real mouse messages with a timestamp (for recording)
struct RawEvent {
    UINT msg;
    int x, y;
    double t;
};
std::mutex g_rawMutex;
std::vector<RawEvent> g_raw;

void createTarget() {
    ID3D11Texture2D* back = nullptr;
    g_swapChain->GetBuffer(0, IID_PPV_ARGS(&back));
    g_device->CreateRenderTargetView(back, nullptr, &g_target);
    back->Release();
}

LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_MOUSEMOVE || msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN) {
        std::lock_guard lock(g_rawMutex);
        g_raw.push_back({msg, static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam)), nowMs()});
    }
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wParam, lParam)) {
        return 1;
    }
    switch (msg) {
    case WM_SIZE:
        if (wParam != SIZE_MINIMIZED) {
            g_resizeW = LOWORD(lParam);
            g_resizeH = HIWORD(lParam);
        }
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

//#endregion

//#region Runs, measuring and checks

struct Run {
    std::vector<MpPoint> points; // first point = anchor (start)
    double targetX = 0, targetY = 0, width = 20;
    MpInfo info{};
    MpMetrics metrics{};
    bool human = false;
    uint64_t seed = 0;
    std::vector<int> violations; // per check
};

struct Check {
    const char* name;
};
const Check kChecks[] = {
    {"Last point is exactly the target"},
    {"Times increase and follow the anchor"},
    {"Time step is a multiple of out.bucketMs"},
    {"Number of points <= out.maxPoints"},
    {"Consecutive points differ"},
    {"Points inside the bounds"},
    {"Anchor is not in the output"},
    {"Status matches the input"},
};
constexpr int kCheckCount = static_cast<int>(sizeof(kChecks) / sizeof(kChecks[0]));

struct Settings {
    double startX = 140, startY = 120, targetX = 640, targetY = 460, width = 24;
    bool useBounds = true;
    double boundsX = 0, boundsY = 0, boundsW = 800, boundsH = 600;
    int batchSize = 200;
    uint64_t seed = 1;
    bool autoSeed = true;
    bool batchOverlay = true;
    bool clicksChain = true;
    bool regenerateOnChange = true;
};

std::vector<int> check(const Run& run, const MpProfile* profile, const Settings& s) {
    std::vector<int> v(kCheckCount, 0);
    const auto& p = run.points;
    const double bucket = mp_profile_get(profile, mp_param_index("out.bucketMs"));
    const int maxPoints = static_cast<int>(mp_profile_get(profile, mp_param_index("out.maxPoints")));
    const bool adapted = run.info.durationMs / bucket > maxPoints + 0.5;
    if (p.size() < 2) {
        v[7] += run.info.status == MP_AT_TARGET ? 0 : 1;
        return v;
    }
    const MpPoint& last = p.back();
    v[0] = (last.x != std::lround(run.targetX) || last.y != std::lround(run.targetY)) ? 1 : 0;
    for (size_t i = 1; i < p.size(); i++) {
        const double dt = p[i].t - p[i - 1].t;
        v[1] += dt <= 0 ? 1 : 0;
        const double steps = dt / bucket;
        v[2] += !adapted && std::abs(steps - std::round(steps)) > 1e-6 ? 1 : 0;
        v[4] += (p[i].x == p[i - 1].x && p[i].y == p[i - 1].y) ? 1 : 0;
        if (s.useBounds) {
            v[5] += (p[i].x < s.boundsX || p[i].y < s.boundsY || p[i].x >= s.boundsX + s.boundsW || p[i].y >= s.boundsY + s.boundsH) ? 1 : 0;
        }
    }
    v[3] = static_cast<int>(p.size()) - 1 > maxPoints ? 1 : 0;
    v[6] = p[1].t <= p[0].t ? 1 : 0;
    const bool targetInside = !s.useBounds || (s.targetX >= s.boundsX && s.targetY >= s.boundsY &&
                                               s.targetX <= s.boundsX + s.boundsW - 1 && s.targetY <= s.boundsY + s.boundsH - 1);
    v[7] = (run.info.status == MP_BOUNDS_FALLBACK) == targetInside ? 1 : 0;
    return v;
}

Run generate(const MpProfile* profile, const Settings& s, uint64_t seed) {
    MpRequest r{};
    r.startX = s.startX;
    r.startY = s.startY;
    r.targetX = s.targetX;
    r.targetY = s.targetY;
    r.targetWidth = s.width;
    r.useBounds = s.useBounds;
    r.boundsX = s.boundsX;
    r.boundsY = s.boundsY;
    r.boundsW = s.boundsW;
    r.boundsH = s.boundsH;
    r.nowMs = 0;
    r.seed = seed;
    std::vector<MpPoint> buffer(4096);
    Run run;
    run.seed = seed;
    run.width = s.width;
    const int count = mp_generate(profile, &r, buffer.data(), static_cast<int>(buffer.size()), &run.info);
    run.points.push_back({static_cast<int32_t>(std::lround(s.startX)), static_cast<int32_t>(std::lround(s.startY)), 0});
    run.points.insert(run.points.end(), buffer.begin(), buffer.begin() + std::max(count, 0));
    // Target as the library used it: moved inside the bounds if needed
    run.targetX = s.useBounds ? std::clamp(s.targetX, s.boundsX, s.boundsX + s.boundsW - 1) : s.targetX;
    run.targetY = s.useBounds ? std::clamp(s.targetY, s.boundsY, s.boundsY + s.boundsH - 1) : s.targetY;
    mp_measure(run.points.data(), static_cast<int>(run.points.size()), run.targetX, run.targetY, &run.metrics);
    run.violations = check(run, profile, s);
    return run;
}

struct Stat {
    double mean = 0, sd = 0, min = 0, max = 0;
    int n = 0;
};

template <typename F>
Stat stat(const std::vector<Run>& runs, bool human, F value) {
    Stat s;
    std::vector<double> values;
    for (const Run& r : runs) {
        if (r.human == human && r.points.size() > 1) {
            values.push_back(value(r));
        }
    }
    s.n = static_cast<int>(values.size());
    if (values.empty()) {
        return s;
    }
    s.min = *std::min_element(values.begin(), values.end());
    s.max = *std::max_element(values.begin(), values.end());
    for (double v : values) s.mean += v;
    s.mean /= values.size();
    for (double v : values) s.sd += (v - s.mean) * (v - s.mean);
    s.sd = std::sqrt(s.sd / values.size());
    return s;
}

//#endregion

//#region App state

MpProfile* g_profile = nullptr;
Settings g_s;
std::vector<Run> g_runs;
int g_selected = 0;
std::string g_status = "Ready.";
char g_profilePath[260] = "";
char g_csvPath[260] = "";
uint64_t g_seedCounter = 0;

// Canvas: world -> screen
ImVec2 g_canvasOrigin;
float g_canvasScale = 1;
ImVec2 g_canvasMin, g_canvasMax;

// Playback
bool g_playing = false;
double g_playStart = 0;

// Recording
enum class Rec { Off, WaitStart, Moving } g_rec = Rec::Off;
Run g_recording;
bool g_recVary = true; // other target size for every recording
std::mt19937 g_recRng{std::random_device{}()};

ImVec2 toScreen(double x, double y) {
    return {g_canvasOrigin.x + static_cast<float>(x) * g_canvasScale, g_canvasOrigin.y + static_cast<float>(y) * g_canvasScale};
}

void toWorld(float sx, float sy, double& x, double& y) {
    x = (sx - g_canvasOrigin.x) / g_canvasScale;
    y = (sy - g_canvasOrigin.y) / g_canvasScale;
}

// Milliseconds since 1601: unique number for a recording
unsigned long long fileTimeMs() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return ((static_cast<unsigned long long>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime) / 10000;
}

// Measure a recording on the time step of the model, so that a 1000 Hz mouse is comparable with generated paths
void measureHuman(Run& r) {
    std::vector<MpPoint> p(r.points.size());
    const int n = mp_resample(r.points.data(), static_cast<int>(r.points.size()), mp_profile_get(g_profile, mp_param_index("out.bucketMs")), p.data());
    mp_measure(p.data(), n, r.targetX, r.targetY, &r.metrics);
    r.info.status = MP_OK;
    r.info.pointCount = r.metrics.pointCount;
    r.info.durationMs = r.metrics.durationMs;
    r.violations.assign(kCheckCount, 0);
}

int humanCount() {
    return static_cast<int>(std::count_if(g_runs.begin(), g_runs.end(), [](const Run& r) { return r.human; }));
}

uint64_t nextSeed() {
    return g_s.autoSeed ? g_s.seed + (g_seedCounter++) * 7919 : g_s.seed;
}

// Last base seed: regenerating after a change uses the same seeds, so only the effect of the change is visible
uint64_t g_lastBase = 1;
bool g_lastWasBatch = true;

void keepHumanRuns() {
    std::vector<Run> humans;
    for (Run& r : g_runs) {
        if (r.human) humans.push_back(std::move(r));
    }
    g_runs = std::move(humans);
}

// The model on the same start, target and width as every recording: only then are the averages comparable
std::vector<Run> g_paired;

void pairWithRecordings() {
    g_paired.clear();
    for (const Run& h : g_runs) {
        if (!h.human || h.points.empty()) continue;
        Settings s = g_s;
        s.useBounds = false;
        s.startX = h.points[0].x;
        s.startY = h.points[0].y;
        s.targetX = h.points.back().x;
        s.targetY = h.points.back().y;
        s.width = h.width;
        for (int k = 0; k < 3; k++) g_paired.push_back(generate(g_profile, s, 1 + g_paired.size() * 104729ull));
    }
}

void generatePath(uint64_t seed) {
    keepHumanRuns();
    g_runs.insert(g_runs.begin(), generate(g_profile, g_s, seed));
    g_lastBase = seed;
    g_lastWasBatch = false;
    g_selected = 0;
    pairWithRecordings();
    g_status = "1 path generated.";
}

void generateBatch(uint64_t base) {
    keepHumanRuns();
    std::vector<Run> batch;
    for (int i = 0; i < g_s.batchSize; i++) {
        batch.push_back(generate(g_profile, g_s, base + i * 104729ull));
    }
    g_runs.insert(g_runs.begin(), batch.begin(), batch.end());
    g_lastBase = base;
    g_lastWasBatch = true;
    g_selected = std::min(g_selected, g_s.batchSize - 1);
    pairWithRecordings();
    g_status = std::to_string(g_s.batchSize) + " paths generated.";
}

void regenerate() {
    const int selected = g_selected;
    g_lastWasBatch ? generateBatch(g_lastBase) : generatePath(g_lastBase);
    g_selected = std::min(selected, static_cast<int>(g_runs.size()) - 1);
}

// CSV: one line per point; t in ms from the anchor of the run
constexpr char kCsvHeader[] = "run,human,seed,targetx,targety,width,i,x,y,t\n";

void writeRun(FILE* f, size_t index, const Run& r) {
    const double t0 = r.points.empty() ? 0 : r.points[0].t;
    for (size_t i = 0; i < r.points.size(); i++) {
        const MpPoint& p = r.points[i];
        fprintf(f, "%zu,%d,%llu,%.1f,%.1f,%.1f,%zu,%d,%d,%.3f\n", index, r.human ? 1 : 0, static_cast<unsigned long long>(r.seed),
                r.targetX, r.targetY, r.width, i, p.x, p.y, p.t - t0);
    }
}

void saveCsv() {
    FILE* f = nullptr;
    if (fopen_s(&f, g_csvPath, "w") != 0 || !f) {
        g_status = "Saving the CSV failed.";
        return;
    }
    fputs(kCsvHeader, f);
    for (size_t r = 0; r < g_runs.size(); r++) {
        writeRun(f, r, g_runs[r]);
    }
    fclose(f);
    g_status = "CSV saved: " + std::string(g_csvPath);
}

// Recordings are added to mousepath-human.csv right after each click and are read again at startup
char g_humanPath[260] = "";

void appendHuman(const Run& r) {
    const bool exists = GetFileAttributesA(g_humanPath) != INVALID_FILE_ATTRIBUTES;
    FILE* f = nullptr;
    if (fopen_s(&f, g_humanPath, "a") != 0 || !f) {
        g_status = "Could not write the recording!";
        return;
    }
    if (!exists) {
        fputs(kCsvHeader, f);
    }
    // Number = time of the recording (unique, also across sessions)
    writeRun(f, static_cast<size_t>(fileTimeMs()), r);
    fclose(f);
}

void loadHuman() {
    FILE* f = nullptr;
    if (fopen_s(&f, g_humanPath, "r") != 0 || !f) {
        return;
    }
    char line[256];
    fgets(line, sizeof(line), f); // header
    std::map<unsigned long long, Run> runs;
    while (fgets(line, sizeof(line), f)) {
        unsigned long long run, seed;
        int human, i, x, y;
        double tx, ty, w, t;
        if (sscanf_s(line, "%llu,%d,%llu,%lf,%lf,%lf,%d,%d,%d,%lf", &run, &human, &seed, &tx, &ty, &w, &i, &x, &y, &t) == 10) {
            Run& r = runs[run];
            r.human = true;
            r.targetX = tx;
            r.targetY = ty;
            r.width = w;
            r.points.push_back({x, y, t});
        }
    }
    fclose(f);
    for (auto& [_, r] : runs) {
        measureHuman(r);
        g_runs.push_back(std::move(r));
    }
    if (!runs.empty()) {
        pairWithRecordings();
        g_status = std::to_string(runs.size()) + " earlier recordings loaded.";
    }
}

//#endregion

//#region Recording (real mouse)

void randomTarget() {
    if (g_recVary) {
        const double widths[] = {10, 16, 24, 40, 70};
        g_s.width = widths[g_recRng() % 5];
    }
    std::uniform_real_distribution<double> x(g_s.boundsX + 40, g_s.boundsX + g_s.boundsW - 40);
    std::uniform_real_distribution<double> y(g_s.boundsY + 40, g_s.boundsY + g_s.boundsH - 40);
    for (int i = 0; i < 20; i++) {
        g_s.targetX = x(g_recRng);
        g_s.targetY = y(g_recRng);
        if (std::hypot(g_s.targetX - g_s.startX, g_s.targetY - g_s.startY) > 120) break;
    }
}

void processRaw() {
    std::vector<RawEvent> events;
    {
        std::lock_guard lock(g_rawMutex);
        events.swap(g_raw);
    }
    if (g_rec == Rec::Off) {
        return;
    }
    for (const RawEvent& e : events) {
        const bool inCanvas = e.x >= g_canvasMin.x && e.y >= g_canvasMin.y && e.x < g_canvasMax.x && e.y < g_canvasMax.y;
        double wx, wy;
        toWorld(static_cast<float>(e.x), static_cast<float>(e.y), wx, wy);
        const MpPoint p{static_cast<int32_t>(std::lround(wx)), static_cast<int32_t>(std::lround(wy)), e.t};
        if (g_rec == Rec::WaitStart) {
            if (e.msg == WM_LBUTTONDOWN && inCanvas && std::hypot(wx - g_s.startX, wy - g_s.startY) <= std::max(g_s.width, 16.0)) {
                g_recording = Run{};
                g_recording.human = true;
                g_recording.width = g_s.width;
                g_recording.targetX = g_s.targetX;
                g_recording.targetY = g_s.targetY;
                g_recording.points.push_back(p);
                g_rec = Rec::Moving;
                g_status = "Recording: move to the green target and click it.";
            }
        } else if (g_rec == Rec::Moving) {
            if (e.msg == WM_MOUSEMOVE) {
                const MpPoint& last = g_recording.points.back();
                if (p.x != last.x || p.y != last.y) g_recording.points.push_back(p);
            } else if (e.msg == WM_LBUTTONDOWN) {
                if (std::hypot(p.x - g_s.targetX, p.y - g_s.targetY) > g_s.width / 2 + 12) {
                    g_rec = Rec::WaitStart;
                    g_status = "That click missed the target: not saved. Click the orange start again.";
                    continue;
                }
                if (g_recording.points.back().x != p.x || g_recording.points.back().y != p.y) g_recording.points.push_back(p);
                Run& r = g_recording;
                measureHuman(r);
                const double miss = std::hypot(p.x - r.targetX, p.y - r.targetY);
                appendHuman(r);
                g_runs.push_back(r);
                pairWithRecordings();
                g_selected = static_cast<int>(g_runs.size()) - 1;
                char text[160];
                snprintf(text, sizeof(text), "Recorded: %.0f ms, %d points, %.1f px from the center.", r.metrics.durationMs,
                         r.info.pointCount, miss);
                g_status = text;
                // Next trial: the target becomes the new start
                g_s.startX = r.targetX;
                g_s.startY = r.targetY;
                randomTarget();
                g_rec = Rec::WaitStart;
            }
        }
    }
}

//#endregion

//#region Fitting (in the background)

std::thread g_fitThread;
std::atomic<bool> g_fitting = false, g_fitDone = false, g_fitCancel = false;
std::atomic<float> g_fitProgress = 0;
MpProfile* g_fitProfile = nullptr;
MpFitReport g_fitReport{};
int g_fitResult = 0;
bool g_unsaved = false;

void startFit() {
    std::vector<Run> humans;
    for (const Run& r : g_runs) {
        if (r.human) humans.push_back(r);
    }
    if (g_fitThread.joinable()) g_fitThread.join();
    g_fitProfile = mp_profile_create(); // always from the defaults: same recordings = same result
    g_fitCancel = g_fitDone = false;
    g_fitProgress = 0;
    g_fitting = true;
    g_status = "Fitting...";
    g_fitThread = std::thread([humans = std::move(humans)] {
        std::vector<MpTrace> traces;
        for (const Run& r : humans) traces.push_back({r.points.data(), static_cast<int>(r.points.size()), r.targetX, r.targetY, r.width});
        g_fitResult = mp_fit(g_fitProfile, traces.data(), static_cast<int>(traces.size()), 1, 0,
                             [](double f, void*) { g_fitProgress = static_cast<float>(f); return g_fitCancel ? 0 : 1; }, nullptr, &g_fitReport);
        g_fitDone = true;
    });
}

void finishFit() {
    if (!g_fitDone) return;
    g_fitThread.join();
    g_fitDone = g_fitting = false;
    if (g_fitResult == 1) {
        std::swap(g_profile, g_fitProfile);
        g_unsaved = true;
        regenerate();
        char text[200];
        snprintf(text, sizeof(text), "Fitted to %d recordings (%d skipped). Difference with you: %.2f -> %.2f (0 = identical).",
                 g_fitReport.used, g_fitReport.skipped, g_fitReport.before, g_fitReport.after);
        g_status = text;
    } else {
        g_status = g_fitResult == 0 ? "Not enough usable recordings: record some more." : "Fitting cancelled.";
    }
    mp_profile_destroy(g_fitProfile);
    g_fitProfile = nullptr;
}

//#endregion

//#region UI

void leftPanel() {
    // Fixed height, so that the buttons do not move when the text gets longer
    ImGui::BeginChild("status", {0, ImGui::GetTextLineHeightWithSpacing() * 2});
    ImGui::TextWrapped("%s", g_status.c_str());
    ImGui::EndChild();

    ImGui::SeparatorText("1. Record yourself");
    const int humans = humanCount();
    ImGui::BeginDisabled(g_fitting);
    if (g_rec == Rec::Off) {
        if (ImGui::Button("Start recording", {-1, 0})) {
            g_rec = Rec::WaitStart;
            g_playing = false;
            randomTarget();
            g_status = "Click the orange start in the canvas, then move to the green target and click it.";
        }
    } else if (ImGui::Button("Stop recording", {-1, 0})) {
        g_rec = Rec::Off;
        g_status = "Recording stopped.";
    }
    char count[64];
    snprintf(count, sizeof(count), humans < 100 ? "%d / 100 recordings" : "%d recordings", humans);
    ImGui::ProgressBar(std::min(1.0f, humans / 100.0f), {-1, 0}, count);
    ImGui::TextDisabled("%s", humans < MP_FIT_MIN_TRACES ? "At least 20 needed, 100 or more is better."
                              : humans < 100 ? "Enough to try; more recordings = closer to you." : "Good. More is still better.");
    ImGui::Checkbox("Vary the target size", &g_recVary);
    ImGui::SetItemTooltip("Needed to learn how much slower you are on small targets.");
    if (humans > 0 && ImGui::Button("Start over...", {-1, 0})) ImGui::OpenPopup("Start over");
    if (ImGui::BeginPopupModal("Start over", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Put your %d recordings aside and start with an empty list?\nThe file is kept as mousepath-human-<number>.csv.", humans);
        if (ImGui::Button("Start over")) {
            const std::string path = g_humanPath;
            const std::string aside = path.substr(0, path.size() - 4) + "-" + std::to_string(fileTimeMs()) + ".csv";
            if (MoveFileA(path.c_str(), aside.c_str())) {
                g_runs.erase(std::remove_if(g_runs.begin(), g_runs.end(), [](const Run& r) { return r.human; }), g_runs.end());
                g_selected = 0;
                pairWithRecordings();
                g_status = "Recordings put aside: " + aside;
            } else {
                g_status = "Could not rename the file with recordings.";
            }
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::EndDisabled();
    if (g_canvasScale < 0.999f) {
        ImGui::TextColored({1, 0.7f, 0.3f, 1}, "Canvas scaled (%.2f): make the window larger", g_canvasScale);
        ImGui::TextColored({1, 0.7f, 0.3f, 1}, "to record at real size.");
    }

    ImGui::SeparatorText("2. Fit the model to you");
    if (g_fitting) {
        ImGui::ProgressBar(g_fitProgress, {-1, 0});
        if (ImGui::Button("Cancel fitting", {-1, 0})) g_fitCancel = true;
    } else {
        ImGui::BeginDisabled(humans < MP_FIT_MIN_TRACES || g_rec != Rec::Off);
        if (ImGui::Button("Fit model to my recordings", {-1, 0})) startFit();
        ImGui::EndDisabled();
    }

    ImGui::SeparatorText("3. Save your profile");
    ImGui::BeginDisabled(g_fitting);
    ImGui::SetNextItemWidth(-1);
    ImGui::InputText("##profile", g_profilePath, sizeof(g_profilePath));
    if (ImGui::Button("Save")) {
        const bool ok = mp_profile_save(g_profile, g_profilePath);
        g_status = ok ? "Profile saved: " + std::string(g_profilePath) : "Saving failed.";
        if (ok) g_unsaved = false;
    }
    ImGui::SameLine();
    if (ImGui::Button("Load")) {
        const bool ok = mp_profile_load(g_profile, g_profilePath);
        g_status = ok ? "Profile loaded." : "Loading failed.";
        if (ok) g_unsaved = false;
        if (g_s.regenerateOnChange) regenerate();
    }
    ImGui::SameLine();
    if (ImGui::Button("Defaults")) {
        mp_profile_reset(g_profile);
        g_unsaved = true;
        if (g_s.regenerateOnChange) regenerate();
    }
    if (g_unsaved) {
        ImGui::SameLine();
        ImGui::TextColored({1, 0.7f, 0.3f, 1}, "not saved yet");
    }
    ImGui::EndDisabled();

    ImGui::SeparatorText("Preview");
    float start[2] = {static_cast<float>(g_s.startX), static_cast<float>(g_s.startY)};
    float target[2] = {static_cast<float>(g_s.targetX), static_cast<float>(g_s.targetY)};
    if (ImGui::InputFloat2("Start", start, "%.0f")) { g_s.startX = start[0]; g_s.startY = start[1]; }
    if (ImGui::InputFloat2("Target", target, "%.0f")) { g_s.targetX = target[0]; g_s.targetY = target[1]; }
    float width = static_cast<float>(g_s.width);
    if (ImGui::SliderFloat("Target width", &width, 2, 200, "%.0f px")) g_s.width = width;
    ImGui::Checkbox("Use bounds", &g_s.useBounds);
    float bpos[2] = {static_cast<float>(g_s.boundsX), static_cast<float>(g_s.boundsY)};
    float bsize[2] = {static_cast<float>(g_s.boundsW), static_cast<float>(g_s.boundsH)};
    if (ImGui::InputFloat2("Bounds pos", bpos, "%.0f")) { g_s.boundsX = bpos[0]; g_s.boundsY = bpos[1]; }
    if (ImGui::InputFloat2("Bounds size", bsize, "%.0f")) { g_s.boundsW = std::max(50.f, bsize[0]); g_s.boundsH = std::max(50.f, bsize[1]); }
    ImGui::InputInt("Batch size", &g_s.batchSize, 10, 100);
    g_s.batchSize = std::clamp(g_s.batchSize, 1, 5000);
    int seed = static_cast<int>(g_s.seed);
    if (ImGui::InputInt("Seed", &seed)) g_s.seed = static_cast<uint64_t>(std::max(seed, 0));
    ImGui::SameLine();
    ImGui::Checkbox("auto", &g_s.autoSeed);
    ImGui::Checkbox("Show all paths", &g_s.batchOverlay);
    ImGui::SameLine();
    ImGui::Checkbox("Chain clicks", &g_s.clicksChain);
    ImGui::SetItemTooltip("Click on the canvas: the old target becomes the new start.");
    ImGui::Checkbox("Regenerate on change", &g_s.regenerateOnChange);
    const float full = ImGui::GetContentRegionAvail().x;
    if (ImGui::Button("Generate path", {full * 0.5f - 4, 0})) generatePath(nextSeed());
    ImGui::SameLine();
    if (ImGui::Button("Generate batch", {-1, 0})) generateBatch(nextSeed());
    if (!g_runs.empty()) {
        ImGui::SliderInt("Run", &g_selected, 0, static_cast<int>(g_runs.size()) - 1);
        if (ImGui::Button(g_playing ? "Stop" : "Play (real time)", {-1, 0})) {
            g_playing = !g_playing;
            g_playStart = nowMs();
        }
    }

    ImGui::SeparatorText("All parameters (fine-tuning)");
    ImGui::BeginDisabled(g_fitting);
    // Parameters per group, automatically from the parameter table
    bool changed = false;
    std::string group;
    bool open = false;
    for (int i = 0; i < mp_param_count(); i++) {
        if (group != mp_param_group(i)) {
            group = mp_param_group(i);
            open = ImGui::CollapsingHeader(group.c_str());
        }
        if (!open) continue;
        float value = static_cast<float>(mp_profile_get(g_profile, i));
        ImGui::PushID(i);
        const bool integer = std::floor(mp_param_default(i)) == mp_param_default(i) && mp_param_max(i) >= 10;
        if (ImGui::SliderFloat(mp_param_label(i), &value, static_cast<float>(mp_param_min(i)), static_cast<float>(mp_param_max(i)),
                               integer ? "%.0f" : "%.3f")) {
            mp_profile_set(g_profile, i, value);
            changed = true;
        }
        if (*mp_param_help(i)) ImGui::SetItemTooltip("%s\n(%s)", mp_param_help(i), mp_param_key(i));
        else ImGui::SetItemTooltip("%s", mp_param_key(i));
        ImGui::PopID();
    }
    // Regenerate right away (same seeds): a batch of 200 paths takes less than a frame
    if (changed) g_unsaved = true;
    if (changed && g_s.regenerateOnChange) regenerate();
    ImGui::EndDisabled();

    ImGui::SeparatorText("CSV");
    ImGui::InputText("##csv", g_csvPath, sizeof(g_csvPath));
    if (ImGui::Button("Save all paths as CSV", {-1, 0})) saveCsv();
}

void metricRow(const char* a, const char* va, const char* b, const char* vb) {
    ImGui::TableNextRow();
    ImGui::TableNextColumn(); ImGui::TextDisabled("%s", a);
    ImGui::TableNextColumn(); ImGui::TextUnformatted(va);
    ImGui::TableNextColumn(); ImGui::TextDisabled("%s", b);
    ImGui::TableNextColumn(); ImGui::TextUnformatted(vb);
}

std::string fmt(const char* f, double v) {
    char b[64];
    snprintf(b, sizeof(b), f, v);
    return b;
}

void summaryRow(const char* name, const char* f, double (*value)(const Run&)) {
    const Stat g = stat(g_paired.empty() ? g_runs : g_paired, false, value), h = stat(g_runs, true, value);
    ImGui::TableNextRow();
    ImGui::TableNextColumn(); ImGui::TextUnformatted(name);
    auto cells = [&](const Stat& s, ImVec4 color) {
        ImGui::TableNextColumn();
        if (s.n == 0) { ImGui::TextDisabled("-"); ImGui::TableNextColumn(); ImGui::TextDisabled("-"); return; }
        ImGui::TextColored(color, "%s", (fmt(f, s.mean) + " ± " + fmt(f, s.sd)).c_str());
        ImGui::TableNextColumn();
        ImGui::TextDisabled("%s", (fmt(f, s.min) + " .. " + fmt(f, s.max)).c_str());
    };
    cells(g, {0.75f, 0.7f, 1, 1});
    cells(h, {1, 0.75f, 0.45f, 1});
}

void statsPanel() {
    if (g_runs.empty()) {
        ImGui::TextDisabled("No paths yet. Click 'Generate batch' or record your own movements.");
    } else {
        g_selected = std::clamp(g_selected, 0, static_cast<int>(g_runs.size()) - 1);
        const Run& r = g_runs[g_selected];
        int violations = 0;
        for (int v : r.violations) violations += v;
        ImGui::Text("Run #%d  %s  seed %llu", g_selected, r.human ? "HUMAN" : "generated", static_cast<unsigned long long>(r.seed));
        ImGui::SameLine();
        if (violations == 0) ImGui::TextColored({0.4f, 0.9f, 0.4f, 1}, "[OK]");
        else ImGui::TextColored({1, 0.4f, 0.4f, 1}, "[%d errors]", violations);
        const MpMetrics& m = r.metrics;
        if (ImGui::BeginTable("run", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchSame)) {
            metricRow("Points", fmt("%.0f", m.pointCount).c_str(), "Duration", fmt("%.0f ms", m.durationMs).c_str());
            metricRow("Arc length", fmt("%.1f px", m.arcPx).c_str(), "Straightness", fmt("%.3f", m.straightness).c_str());
            metricRow("Avg. speed", fmt("%.0f px/s", m.avgSpeed).c_str(), "Peak", fmt("%.0f px/s", m.peakSpeed).c_str());
            metricRow("Sideways max", fmt("%.1f px", m.lateralDevPx).c_str(), "Peak at", fmt("%.2f", m.peakAt).c_str());
            metricRow("Overshoot", m.overshoot ? "yes" : "no", "Submovements", r.human ? "-" : fmt("%.0f", r.info.submovements).c_str());
            ImGui::EndTable();
        }

        // Speed over time (px/s per step)
        std::vector<float> speeds;
        for (size_t i = 1; i < r.points.size(); i++) {
            const double dt = r.points[i].t - r.points[i - 1].t;
            const double d = std::hypot(r.points[i].x - r.points[i - 1].x, r.points[i].y - r.points[i - 1].y);
            speeds.push_back(dt > 0 ? static_cast<float>(d / dt * 1000) : 0);
        }
        ImGui::PlotLines("##speed", speeds.data(), static_cast<int>(speeds.size()), 0, "speed (px/s) over time", 0, FLT_MAX,
                         {-1, 70});

        int generated = 0, humans = 0, overshootG = 0, overshootH = 0;
        std::vector<int> totals(kCheckCount, 0);
        int passed = 0;
        for (const Run& run : g_runs) {
            (run.human ? humans : generated)++;
            (run.human ? overshootH : overshootG) += run.metrics.overshoot;
            int sum = 0;
            for (int c = 0; c < kCheckCount; c++) { totals[c] += run.violations[c]; sum += run.violations[c]; }
            passed += (!run.human && sum == 0) ? 1 : 0;
        }
        ImGui::SeparatorText("Model versus you");
        if (humans > 0) {
            const auto over = std::count_if(g_paired.begin(), g_paired.end(), [](const Run& run) { return run.metrics.overshoot != 0; });
            ImGui::Text("Overshoot: model %.0f %%, you %.0f %% (%d recordings)", 100.0 * over / std::max<size_t>(1, g_paired.size()),
                        100.0 * overshootH / humans, humans);
            ImGui::TextDisabled("Model on the same start and target as each of your recordings.");
        } else {
            ImGui::Text("%d generated (%d overshoot), no recordings yet", generated, overshootG);
        }
        if (ImGui::BeginTable("sum", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn("Measure");
            ImGui::TableSetupColumn("Model (avg ± sd)");
            ImGui::TableSetupColumn("min .. max");
            ImGui::TableSetupColumn("You (avg ± sd)");
            ImGui::TableSetupColumn("min .. max");
            ImGui::TableHeadersRow();
            summaryRow("Points", "%.1f", [](const Run& r) { return static_cast<double>(r.metrics.pointCount); });
            summaryRow("Duration ms", "%.0f", [](const Run& r) { return r.metrics.durationMs; });
            summaryRow("Arc length px", "%.0f", [](const Run& r) { return r.metrics.arcPx; });
            summaryRow("Straightness", "%.3f", [](const Run& r) { return r.metrics.straightness; });
            summaryRow("Avg. speed", "%.0f", [](const Run& r) { return r.metrics.avgSpeed; });
            summaryRow("Peak speed", "%.0f", [](const Run& r) { return r.metrics.peakSpeed; });
            summaryRow("Peak at", "%.2f", [](const Run& r) { return r.metrics.peakAt; });
            summaryRow("Sideways px", "%.1f", [](const Run& r) { return r.metrics.lateralDevPx; });
            ImGui::EndTable();
        }
        ImGui::SeparatorText("Checks");
        ImGui::SameLine();
        if (passed == generated) ImGui::TextColored({0.4f, 0.9f, 0.4f, 1}, "[OK] %d / %d", passed, generated);
        else ImGui::TextColored({1, 0.4f, 0.4f, 1}, "[FAILED] %d / %d", passed, generated);
        if (ImGui::BeginTable("checks", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
            for (int c = 0; c < kCheckCount; c++) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn(); ImGui::TextUnformatted(kChecks[c].name);
                ImGui::TableNextColumn();
                if (totals[c]) ImGui::TextColored({1, 0.4f, 0.4f, 1}, "%d", totals[c]);
                else ImGui::TextDisabled("0");
            }
            ImGui::EndTable();
        }
    }

}

// Canvas: all paths, start (orange) and target (green, circle = target width); click = target, right click = start
void canvasPanel() {
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const ImVec2 size{std::max(avail.x, 100.f), std::max(avail.y, 100.f)};
    ImGui::InvisibleButton("canvas", size, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    g_canvasMin = pos;
    g_canvasMax = {pos.x + size.x, pos.y + size.y};
    g_canvasScale = std::min({1.0f, size.x / static_cast<float>(g_s.boundsW + 20), size.y / static_cast<float>(g_s.boundsH + 20)});
    g_canvasOrigin = {pos.x + (size.x - static_cast<float>(g_s.boundsW) * g_canvasScale) / 2 - static_cast<float>(g_s.boundsX) * g_canvasScale,
                      pos.y + (size.y - static_cast<float>(g_s.boundsH) * g_canvasScale) / 2 - static_cast<float>(g_s.boundsY) * g_canvasScale};
    if (g_rec == Rec::Off && ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
        double x, y;
        toWorld(ImGui::GetIO().MousePos.x, ImGui::GetIO().MousePos.y, x, y);
        if (g_s.clicksChain) { g_s.startX = g_s.targetX; g_s.startY = g_s.targetY; }
        g_s.targetX = std::round(x);
        g_s.targetY = std::round(y);
        if (g_s.regenerateOnChange) regenerate();
    }
    if (g_rec == Rec::Off && ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
        double x, y;
        toWorld(ImGui::GetIO().MousePos.x, ImGui::GetIO().MousePos.y, x, y);
        g_s.startX = std::round(x);
        g_s.startY = std::round(y);
        if (g_s.regenerateOnChange) regenerate();
    }

    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->PushClipRect(g_canvasMin, g_canvasMax, true);
    draw->AddRectFilled(g_canvasMin, g_canvasMax, IM_COL32(18, 18, 22, 255));
    for (int gx = 0; gx <= static_cast<int>(g_s.boundsW); gx += 100) {
        draw->AddLine(toScreen(g_s.boundsX + gx, g_s.boundsY), toScreen(g_s.boundsX + gx, g_s.boundsY + g_s.boundsH), IM_COL32(40, 40, 48, 255));
    }
    for (int gy = 0; gy <= static_cast<int>(g_s.boundsH); gy += 100) {
        draw->AddLine(toScreen(g_s.boundsX, g_s.boundsY + gy), toScreen(g_s.boundsX + g_s.boundsW, g_s.boundsY + gy), IM_COL32(40, 40, 48, 255));
    }
    if (g_s.useBounds) {
        draw->AddRect(toScreen(g_s.boundsX, g_s.boundsY), toScreen(g_s.boundsX + g_s.boundsW, g_s.boundsY + g_s.boundsH), IM_COL32(110, 110, 130, 255));
    }
    auto drawRun = [&](const Run& r, ImU32 color, float thickness) {
        std::vector<ImVec2> line;
        for (const MpPoint& p : r.points) line.push_back(toScreen(p.x, p.y));
        draw->AddPolyline(line.data(), static_cast<int>(line.size()), color, 0, thickness);
    };
    if (g_s.batchOverlay) {
        for (size_t i = 0; i < g_runs.size(); i++) {
            if (static_cast<int>(i) != g_selected) {
                drawRun(g_runs[i], g_runs[i].human ? IM_COL32(255, 170, 90, 70) : IM_COL32(170, 150, 255, 45), 1.0f);
            }
        }
    }
    if (!g_runs.empty()) {
        const Run& r = g_runs[g_selected];
        drawRun(r, r.human ? IM_COL32(255, 180, 100, 255) : IM_COL32(190, 170, 255, 255), 2.0f);
        for (const MpPoint& p : r.points) draw->AddCircleFilled(toScreen(p.x, p.y), 2.0f, IM_COL32(120, 180, 255, 220));
        // Playback: cursor at the current position (linear between the points)
        if (g_playing && r.points.size() > 1) {
            const double t = r.points[0].t + (nowMs() - g_playStart);
            size_t i = 1;
            while (i < r.points.size() && r.points[i].t < t) i++;
            ImVec2 c;
            if (i >= r.points.size()) {
                c = toScreen(r.points.back().x, r.points.back().y);
                if (t > r.points.back().t + 600) g_playStart = nowMs(); // repeat
            } else {
                const MpPoint& a = r.points[i - 1];
                const MpPoint& b = r.points[i];
                const double f = (t - a.t) / std::max(1e-6, b.t - a.t);
                c = toScreen(a.x + (b.x - a.x) * f, a.y + (b.y - a.y) * f);
            }
            const ImVec2 arrow[] = {c, {c.x, c.y + 17}, {c.x + 4.5f, c.y + 13}, {c.x + 8, c.y + 20}, {c.x + 10.5f, c.y + 18.5f},
                                    {c.x + 7, c.y + 12}, {c.x + 12, c.y + 12}};
            draw->AddConcavePolyFilled(arrow, 7, IM_COL32(255, 255, 255, 255));
            draw->AddPolyline(arrow, 7, IM_COL32(0, 0, 0, 255), ImDrawFlags_Closed, 1.2f);
        }
    }
    const float radius = std::max(3.0f, static_cast<float>(g_s.width / 2) * g_canvasScale);
    draw->AddCircleFilled(toScreen(g_s.startX, g_s.startY), 6, IM_COL32(255, 170, 60, 255));
    draw->AddCircle(toScreen(g_s.startX, g_s.startY), radius, IM_COL32(255, 170, 60, 120));
    draw->AddCircleFilled(toScreen(g_s.targetX, g_s.targetY), 6, IM_COL32(80, 220, 120, 255));
    draw->AddCircle(toScreen(g_s.targetX, g_s.targetY), radius, IM_COL32(80, 220, 120, 160), 0, 1.5f);
    // Recording: draw the path live
    if (g_rec == Rec::Moving && g_recording.points.size() > 1) {
        drawRun(g_recording, IM_COL32(255, 200, 120, 255), 2.0f);
    }
    char label[64];
    snprintf(label, sizeof(label), "%zu paths", g_runs.size());
    draw->AddText({g_canvasMax.x - 90, g_canvasMin.y + 6}, IM_COL32(200, 200, 210, 255), label);
    if (g_rec != Rec::Off) {
        draw->AddText({g_canvasMin.x + 8, g_canvasMin.y + 6}, IM_COL32(255, 190, 110, 255),
                      g_rec == Rec::WaitStart ? "RECORDING: click the ORANGE start" : "RECORDING: move to GREEN and click");
    }
    draw->PopClipRect();
}

//#endregion

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSEXW wc{sizeof(wc)};
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = wndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    wc.lpszClassName = L"PathLab";
    RegisterClassExW(&wc);
    g_hwnd = CreateWindowW(L"PathLab", L"PathLab - make your own mouse model", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                           1800, 1150, nullptr, nullptr, instance, nullptr);

    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = g_hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    if (FAILED(D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &sd,
                                             &g_swapChain, &g_device, nullptr, &g_context))) {
        MessageBoxW(nullptr, L"Direct3D 11 is not available", L"PathLab", MB_ICONERROR);
        return 1;
    }
    createTarget();
    ShowWindow(g_hwnd, SW_SHOWMAXIMIZED);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    const float scale = GetDpiForWindow(g_hwnd) / 96.0f;
    ImGui::StyleColorsDark();
    ImGui::GetStyle().ScaleAllSizes(scale);
    if (GetFileAttributesW(L"C:\\Windows\\Fonts\\segoeui.ttf") != INVALID_FILE_ATTRIBUTES) {
        io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", 16.0f * scale);
    }
    ImGui_ImplWin32_Init(g_hwnd);
    ImGui_ImplDX11_Init(g_device, g_context);

    // Profile and CSV next to the exe
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring dir(exe);
    dir = dir.substr(0, dir.find_last_of(L"\\/"));
    char narrow[MAX_PATH * 2];
    WideCharToMultiByte(CP_UTF8, 0, dir.c_str(), -1, narrow, sizeof(narrow), nullptr, nullptr);
    snprintf(g_profilePath, sizeof(g_profilePath), "%s\\mousepath-profile.json", narrow);
    snprintf(g_csvPath, sizeof(g_csvPath), "%s\\mousepath-batch.csv", narrow);
    snprintf(g_humanPath, sizeof(g_humanPath), "%s\\mousepath-human.csv", narrow);
    g_profile = mp_profile_create();
    mp_profile_load(g_profile, g_profilePath);
    generateBatch(nextSeed());
    loadHuman();

    double lastFrame = 0;
    for (bool running = true; running;) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) running = false;
        }
        if (!running) break;
        if (g_resizeW) {
            g_target->Release();
            g_swapChain->ResizeBuffers(0, g_resizeW, g_resizeH, DXGI_FORMAT_UNKNOWN, 0);
            g_resizeW = g_resizeH = 0;
            createTarget();
        }
        processRaw();
        finishFit();
        // Draw at ~120 fps but wake up for every message in between: recordings then have the time resolution of the mouse,
        // not of the screen
        const double wait = lastFrame + 8 - nowMs();
        if (wait > 0) {
            MsgWaitForMultipleObjectsEx(0, nullptr, static_cast<DWORD>(std::ceil(wait)), QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            continue;
        }
        lastFrame = nowMs();

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        ImGui::SetNextWindowPos({0, 0});
        ImGui::SetNextWindowSize(io.DisplaySize);
        ImGui::Begin("PathLab", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBringToFrontOnFocus);
        ImGui::BeginChild("left", {380 * scale, 0}, ImGuiChildFlags_Borders);
        leftPanel();
        ImGui::EndChild();
        ImGui::SameLine();
        const float statsWidth = 520 * scale;
        ImGui::BeginChild("canvas", {-statsWidth - ImGui::GetStyle().ItemSpacing.x, 0});
        canvasPanel();
        ImGui::EndChild();
        ImGui::SameLine();
        ImGui::BeginChild("right", {0, 0});
        statsPanel();
        ImGui::EndChild();
        ImGui::End();

        ImGui::Render();
        const float clear[4] = {0.08f, 0.08f, 0.1f, 1};
        g_context->OMSetRenderTargets(1, &g_target, nullptr);
        g_context->ClearRenderTargetView(g_target, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        g_swapChain->Present(0, 0);
    }

    g_fitCancel = true;
    if (g_fitThread.joinable()) g_fitThread.join();
    mp_profile_destroy(g_profile);
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    g_target->Release();
    g_swapChain->Release();
    g_context->Release();
    g_device->Release();
    return 0;
}
