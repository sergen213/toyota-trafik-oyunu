// Headless, seeded driving probes. These measure the native simulation, not the Windows executable.
#include "game/clock.hpp"
#include "game/traffic.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace tto;

void usage() {
    std::cout << R"(usage: tto_drive_bench [--physics=jolt|ode] [--physics-hz 60|120|240]
       [--fps N|all] [--scenario NAME] [--city-seconds N] [--csv NEW_FILE] [--summary-only]
  Default: all built solvers and rates (ODE fixed at 70 Hz), all scenarios, 60 FPS, CSV on stdout.
  --fps all drives TickClock at 60/120/144/165/240/317 simulated FPS and compares tick histories.
  --scenario straight|reverse|coast|turn|right|circle|top|collision|curb|slope|city
  --city-seconds 1..86400  seeded Şehir traffic with parked player (default 30 s).
  Driving: isolated Yaris, Talim starting pose on synthetic test surfaces. One second settling,
  then input_s=0 at the start of the script. Rows are post-tick; negative input_s is settling.
  City: recovered map 3, static boxes and rail barriers, no asset meshes. Check every tick;
  sample CSV once per second. rss_kib is Linux process RSS, not a leak verdict.
  update_us: elapsed critical path of Sim::update (AI, physics, rules), not a solver substep.
  Summary on stderr; -1 indicates no measured onset/stop. Blank drivetrain fields: unavailable.
  straight/reverse: signed native minus Windows v2 trial deltas. Nominal key holds are 3/4 s;
  measured holds were 3.014206/4.015815 s. Latency is post-tick simulation time, not device latency.
Examples:
  tto_drive_bench --scenario straight --fps all --csv straight.csv
  tto_drive_bench --physics=jolt --physics-hz 120 --scenario city --city-seconds 3600 > city.csv
)";
}

// v2 HG.vdd, Arabalar, in kVehicleTypes order. Only CiftTeker reads the box dimensions (0x53ea52).
std::vector<CarParams> fleet() {
    auto car = [](float radius, float ax, float y, float az, float cx, float cz) {
        CarParams p;
        p.radius = radius;
        p.wheelA = {ax, y, az};
        p.wheelC = {cx, y, cz};
        return p;
    };
    std::vector<CarParams> cars{
        car(.33f, .08f, -.05f, -.495f, .08f, .47f), car(.28f, .15f, -.05f, -.4f, .15f, .43f),
        car(.26f, .04f, -.05f, -.6f, .05f, .5f),    car(.27f, .15f, -.05f, -.5f, .15f, .5f),
        car(.25f, .15f, -.03f, -.58f, .1f, .68f),   car(.28f, .18f, -.04f, -.76f, .18f, .76f),
        car(.27f, .1f, -.06f, -.81f, .1f, .71f),    car(.25f, .1f, -.03f, -.84f, .1f, .82f),
        car(.26f, .04f, -.03f, -.8f, .04f, .91f),   car(.25f, .07f, 0, -.8f, .1f, .93f),
        car(.27f, .02f, 0, -.6f, .1f, .5f),         car(.27f, .02f, 0, -.89f, .1f, .75f),
        car(.27f, .12f, -.05f, -.5f, .12f, .5f),    car(.27f, .1f, 0, -.89f, .1f, .75f),
        car(.25f, -.05f, -.03f, -1.05f, -.05f, 1.03f), car(.25f, .1f, -.1f, -.2f, .1f, .2f)};
    cars[14].frontTraction = true;
    cars[15].length = 1.6f;
    cars[15].width = .5f;
    cars[15].height = .4f;
    return cars;
}

MapData runway() {
    MapData m;
    m.index = 1; // Talim: no random spawns
    m.nodes = {{{0, 0, 0}, {-1, -1, 1, -1}}, {{0, 0, 500}, {0, -1, -1, -1}}};
    m.roads.push_back({0, 1, 6, 500});
    m.connKind = m.connIndex = {0};
    m.cars.push_back({kPlayerType - 1, 0, 1, 20, 60});
    m.boxes.push_back({{0, -0.5f, 0}, {1200, 1, 1200}, {0, 0, 1}});
    return m;
}

struct Scenario {
    std::string_view name;
    int seconds, brakeTick;

    DriveInput input(int tick) const {
        if (tick < 0 || name == "city") return {};
        if (tick >= brakeTick) return {.brake = tick < brakeTick + (name == "top" ? 180 : 90)};
        if (name == "reverse") return {.down = true};
        if (name == "coast") return {.up = tick < 120};
        if (name == "turn") return {.up = true, .left = tick >= 120 && tick < 165};
        if (name == "right") return {.up = true, .right = tick >= 60};
        if (name == "circle") return {.up = tick >= 90, .left = true};
        return {.up = true};
    }
};

// Nominal key durations in the matching Wine trials; measured wall-time edges can differ.
constexpr Scenario scenarios[] = {{"straight", 6, 180}, {"reverse", 7, 240}, {"coast", 7, 240},
    {"turn", 6, 186}, {"right", 6, 150}, {"circle", 8, 300}, {"top", 18, 840},
    {"collision", 7, 240}, {"curb", 7, 240}, {"slope", 10, 420}, {"city", 30, 0}};

void obstacles(Physics& world, std::string_view name) {
    if (name == "collision") world.add_static_box({0, 2, 32}, {20, 4, 1}, {0, 0, 1});
    if (name == "curb") world.add_static_box({0, .05f, 28}, {12, .1f, 1}, {0, 0, 1});
    if (name == "slope") { // 8% uphill then downhill, triangles facing +Y.
        world.add_static_trimesh({{-10, 0, 28}, {10, 0, 28}, {-10, 1.6f, 48}, {10, 1.6f, 48},
                                  {-10, 0, 68}, {10, 0, 68}}, {0, 2, 1, 1, 2, 3, 2, 4, 3, 3, 4, 5});
    }
}

long rss_kib() {
    std::ifstream status("/proc/self/status");
    std::string line;
    while (std::getline(status, line))
        if (line.starts_with("VmRSS:")) return std::stol(line.substr(6));
    return -1;
}

// Hash only authoritative observations, never padding, addresses or timings.
struct History {
    std::uint64_t value = 14695981039346656037ull;
    void add(float x) { value = (value ^ std::bit_cast<std::uint32_t>(x)) * 1099511628211ull; }
    void add(glm::vec3 v) { add(v.x); add(v.y); add(v.z); }
    int ai = 0, moving = 0, walkers = 0;
    float fastest = 0;

    void observe(Sim& sim) {
        ai = moving = walkers = 0;
        fastest = 0;
        for (const auto& c : sim.cars()) {
            if (!c.active) continue;
            const auto& v = *c.body;
            const auto p = v.position();
            const auto q = v.rotation();
            const float kmh = v.kmh();
            if (!(std::abs(p.x) < 1000 && std::abs(p.z) < 1000 && p.y > -2 && p.y < 20 && kmh < 250 &&
                  std::abs(glm::dot(q, q) - 1) < .001f && std::isfinite(v.steer) && std::isfinite(v.speed)))
                throw std::runtime_error("unstable car " + std::to_string(c.type) + " at " + std::to_string(sim.time()));
            add(c.type); add(c.road); add(c.to); add(p); add(v.velocity());
            add(q.x); add(q.y); add(q.z); add(q.w); add(v.steer); add(v.speed);
            if (c.player) continue;
            ++ai;
            moving += kmh > 1;
            fastest = std::max(fastest, kmh);
        }
        for (const auto& p : sim.pedestrians()) if (p.active) {
            if (!std::isfinite(glm::dot(p.pos, p.pos)) || !std::isfinite(p.animTime))
                throw std::runtime_error("invalid pedestrian at " + std::to_string(sim.time()));
            ++walkers;
            add(p.pos); add(p.animTime);
        }
        for (const auto& l : sim.lights()) add(l.red + 2 * l.yellow + 4 * l.green);
        add(sim.train().z); add(sim.rules().score());
    }
};

void header(std::ostream& out) {
    out << "scenario,backend,physics_hz,display_fps,frame,tick,sim_s,input_s,up,down,left,right,f,steer,target,"
           "x,y,z,vx,vy,vz,kmh,fx,fy,fz,ux,uy,uz,path_m,turn_radius_m,rpm,gear,torque";
    for (int i = 1; i <= 4; ++i)
        for (auto field : {"x", "y", "z", "local_y", "yaw", "spin", "compression", "contact", "long_slip", "lat_slip"})
            out << ",w" << i << '_' << field;
    out << ",ai,moving_ai,fastest_ai_kmh,pedestrians,score,crashes,active_bodies,sleeping_bodies,update_us,"
           "window_max_us,rss_kib,history\n" << std::setprecision(9);
}

// Windows v2 observer, first-summary.csv: straight.xkTI6B and reverse.C0P8rk, relative to keydown.
struct Trial {
    float kmh1, kmh2, kmh3, peak;
    double drivePath, stopSeconds, stopPath, motionMs;
};
constexpr Trial straight{8.220038f, 16.491315f, 25.053841f, 25.188659f, 12.245718, .630234, 2.653584, 95.480635};
constexpr Trial reverse{8.187703f, 16.640680f, 25.061020f, 28.191748f, 21.209010, .679960, 3.252380, 90.275282};

std::uint64_t run(Scenario script, Sim::Config cfg, int fps, const MapData& map,
                  const std::vector<CarParams>& cars, std::ostream* csv) {
    const bool city = script.name == "city", jolt = cfg.backend == Backend::Jolt;
    const char* solver = jolt ? "jolt" : "ode";
    std::cerr << script.name << ' ' << solver << ' ' << cfg.physicsHz << "Hz " << fps << "fps ";
    Sim sim(map, cars, {}, cfg);
    obstacles(sim.physics(), script.name);
    const auto& car = *sim.player().body;
    auto previous = car.position(), heading = car.forward();
    const int settle = city ? 0 : 60;
    const int seconds = script.seconds + settle / 60;
    TickClock clock;
    History state;
    int tick = 0, firstDrive = -1, motion = -1, stop = -1, peakAi = 0, stalled = 0, overBudget = 0;
    double path = 0, brakePath = 0, stoppingDistance = -1, totalUs = 0, worstUs = 0, windowUs = 0, windowMax = 0;
    float peak = 0, idleY = 0, maxZ = previous.z, maxY = previous.y;
    std::array<float, 3> kmh{};
    for (int frame = 1; frame <= fps * seconds; ++frame) {
        clock.advance(1.0 / fps, [&] {
            const int t = tick - settle;
            const auto in = script.input(t);
            const auto start = std::chrono::steady_clock::now();
            sim.update(TickClock::step, in);
            const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
            ++tick;
            totalUs += us;
            windowUs += us;
            worstUs = std::max(worstUs, us);
            windowMax = std::max(windowMax, us);
            overBudget += us > 2000;
            state.observe(sim);
            peakAi = std::max(peakAi, state.ai);
            if (city) {
                stalled = state.moving ? 0 : stalled + 1;
                if (stalled >= 60 * 60) throw std::runtime_error("no moving AI for 60 s at " + std::to_string(sim.time()));
            }
            const auto p = car.position(), f = car.forward();
            if (t == -1) idleY = p.y;
            if (t >= 0 && t < 180 && (t + 1) % 60 == 0) kmh[t / 60] = car.kmh();
            maxY = std::max(maxY, p.y);
            maxZ = std::max(maxZ, p.z);
            const double ds = std::hypot(p.x - previous.x, p.z - previous.z);
            const float yaw = std::abs(std::atan2(heading.z * f.x - heading.x * f.z, heading.x * f.x + heading.z * f.z));
            previous = p;
            heading = f;
            if (t == script.brakeTick) brakePath = path;
            if (t >= 0) path += ds;
            if (firstDrive < 0 && (in.up || in.down)) firstDrive = t;
            if (firstDrive >= 0 && motion < 0 && car.kmh() > .5f) motion = t + 1 - firstDrive;
            if (t >= 0 && t < script.brakeTick) peak = std::max(peak, car.kmh());
            if (in.brake && stop < 0 && car.kmh() < .5f) {
                stop = t + 1 - script.brakeTick;
                stoppingDistance = path - brakePath;
            }
            if (city && tick % 60 != 0) return;
            if (csv) {
                auto& out = *csv;
                auto vec = [&](glm::vec3 v) { out << ',' << v.x << ',' << v.y << ',' << v.z; };
                const auto up = car.rotation() * glm::vec3(0, 1, 0);
                const auto drive = car.drivetrain();
                const auto stats = sim.physics().stats();
                out << script.name << ',' << solver << ',' << cfg.physicsHz << ',' << fps << ',' << frame << ',' << tick
                    << ',' << sim.time() << ',' << t * TickClock::step << ',' << in.up << ',' << in.down << ',' << in.left
                    << ',' << in.right << ',' << in.brake << ',' << car.steer << ',' << car.speed;
                vec(p); vec(car.velocity()); out << ',' << car.kmh(); vec(f); vec(up);
                out << ',' << path << ',';
                if (yaw > 1e-4f && car.kmh() > 1) out << ds / yaw;
                if (jolt) out << ',' << drive.rpm << ',' << drive.gear << ',' << drive.torque;
                else out << ",,,";
                for (int i = 0; i < 4; ++i) {
                    const auto hub = glm::vec3(car.wheel_transform(i)[3]);
                    const auto angles = car.wheel_angles(i);
                    const auto& w = drive.wheels[i];
                    vec(hub);
                    out << ',' << glm::dot(hub - p, up) << ',' << angles.x << ',' << angles.y << ',' << w.compression;
                    if (jolt) out << ',' << w.contact;
                    else out << ',';
                    if (w.contact) out << ',' << w.longitudinalSlip << ',' << w.lateralSlip;
                    else out << ",,";
                }
                out << ',' << state.ai << ',' << state.moving << ',' << state.fastest << ',' << state.walkers << ','
                    << sim.rules().score() << ',' << sim.crashSounds << ',' << stats.active << ',' << stats.sleeping << ','
                    << windowUs / (city ? 60 : 1) << ',' << windowMax << ',';
                if (tick % 60 == 0) out << rss_kib();
                out << ',' << state.value << '\n';
                if (!out) throw std::runtime_error("CSV write failed");
            }
            windowUs = windowMax = 0;
        });
    }
    if (tick != seconds * 60 || std::abs(sim.time() - seconds) > 1e-4 || clock.alpha() > 1e-5f)
        throw std::runtime_error("game clock drift");
    if (city && seconds >= 10 && !peakAi) throw std::runtime_error("no traffic spawned");
    if (!city && motion < 0) throw std::runtime_error("drive input produced no motion");
    if (script.name == "collision" && (maxZ < 29 || maxZ > 32))
        throw std::runtime_error("vehicle missed or passed through barrier");
    if (script.name == "slope" && maxY < 1.5f) throw std::runtime_error("vehicle did not climb ramp");
    std::cerr << "ticks=" << tick << " mean_update_us=" << totalUs / tick << " max_update_us=" << worstUs
              << " updates_over_2ms=" << overBudget << " peak_ai=" << peakAi;
    const double motionMs = motion * TickClock::step * 1000, stopSeconds = stop < 0 ? -1 : stop * TickClock::step;
    if (!city) std::cerr << " peak_kmh=" << peak << " motion_ms=" << motionMs << " drive_m=" << brakePath
                         << " stop_s=" << stopSeconds << " stop_m=" << stoppingDistance << " idle_y=" << idleY;
    if (script.name == "straight" || script.name == "reverse") {
        const auto& ref = script.name == "straight" ? straight : reverse;
        std::cerr << " kmh_1_2_3s=" << kmh[0] << ',' << kmh[1] << ',' << kmh[2]
                  << " vs_win_kmh_1_2_3s=" << kmh[0] - ref.kmh1 << ',' << kmh[1] - ref.kmh2 << ',' << kmh[2] - ref.kmh3
                  << " vs_win_peak_kmh=" << peak - ref.peak << " vs_win_drive_m=" << brakePath - ref.drivePath
                  << " vs_win_motion_ms=" << motionMs - ref.motionMs << " vs_win_idle_y=" << idleY - .62231;
        if (stop >= 0) std::cerr << " vs_win_stop_s=" << stopSeconds - ref.stopSeconds
                                 << " vs_win_stop_m=" << stoppingDistance - ref.stopPath;
    }
    std::cerr << " history=" << state.value << '\n';
    return state.value;
}
}  // namespace

int main(int argc, char** argv) try {
    std::string_view scenario, solver;
    int hz = 0, fps = 60, citySeconds = 30;
    const char* path = nullptr;
    bool summaryOnly = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        auto next = [&] {
            if (++i == argc) throw std::invalid_argument("missing value for " + std::string(arg));
            return argv[i];
        };
        auto number = [&](std::string_view text, int low, int high) {
            int value{};
            const auto end = text.data() + text.size();
            const auto [ptr, ec] = std::from_chars(text.data(), end, value);
            if (ec != std::errc{} || ptr != end || value < low || value > high)
                throw std::invalid_argument("invalid value for " + std::string(arg));
            return value;
        };
        if (arg == "--help" || arg == "-h") { usage(); return 0; }
        if (arg == "--scenario") {
            scenario = next();
            if (std::ranges::none_of(scenarios, [&](auto s) { return s.name == scenario; }))
                throw std::invalid_argument("unknown scenario");
        } else if (arg == "--physics" || arg.starts_with("--physics=")) {
            solver = arg == "--physics" ? next() : arg.substr(10);
            if (solver != "jolt" && solver != "ode") throw std::invalid_argument("unknown solver");
        } else if (arg == "--physics-hz") hz = number(next(), 60, 240);
        else if (arg == "--city-seconds") citySeconds = number(next(), 1, 86400);
        else if (arg == "--fps") {
            const std::string_view rate(next());
            fps = rate == "all" ? 0 : number(rate, 10, 1000);
        } else if (arg == "--csv") path = next();
        else if (arg == "--summary-only") summaryOnly = true;
        else throw std::invalid_argument("unknown argument: " + std::string(arg));
    }
    if (hz && (solver == "ode" || (hz != 60 && hz != 120 && hz != 240)))
        throw std::invalid_argument("--physics-hz requires Jolt at 60, 120 or 240 Hz");
#ifndef TTO_WITH_ODE
    if (solver == "ode") throw std::invalid_argument("ODE not built");
#endif
    if (path && summaryOnly) throw std::invalid_argument("choose --csv or --summary-only");
    const auto maps = load_maps(TTO_SOURCE_DIR "/data/maps.json");
    const auto road = runway();
    const auto cars = fleet();
    std::ofstream file;
    if (path) {
        file.open(path, std::ios::noreplace);
        if (!file) throw std::runtime_error("cannot create new CSV");
    }
    std::ostream* csv = summaryOnly ? nullptr : path ? &file : &std::cout;
    if (csv) header(*csv);
    for (auto script : scenarios) {
        if (!scenario.empty() && script.name != scenario) continue;
        if (script.name == "city") script.seconds = citySeconds;
        const auto& map = script.name == "city" ? maps.at(2) : road;
        auto compare = [&](Backend backend, int rate) {
            Sim::Config cfg;
            cfg.seed = 7;
            cfg.backend = backend;
            cfg.physicsHz = rate;
            const auto history = run(script, cfg, fps ? fps : 60, map, cars, csv);
            if (!fps) for (int display : {120, 144, 165, 240, 317})
                if (run(script, cfg, display, map, cars, csv) != history)
                    throw std::runtime_error("authoritative state changed between display rates");
        };
        if (solver != "ode") for (int rate : {60, 120, 240})
            if (!hz || rate == hz) compare(Backend::Jolt, rate);
#ifdef TTO_WITH_ODE
        if (!hz && solver != "jolt") compare(Backend::Ode, 70);
#endif
    }
    if (path) file.close();
    else if (csv) csv->flush();
    if (csv && !*csv) throw std::runtime_error("CSV write failed");
    return 0;
} catch (const std::exception& ex) {
    std::cerr << "tto_drive_bench: " << ex.what() << '\n';
    return 1;
}
