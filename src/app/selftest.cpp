#include "app/app.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>
#include <nlohmann/json.hpp>
#include <stdexcept>

#include "core/log.hpp"
#include "game/clock.hpp"

namespace tto {
namespace {
using nlohmann::json;

struct Results {
    json checks = json::array();
    int map = 0, failures = 0;

    void check(const char* name, bool ok, json observed) {
        if (!ok) {
            ++failures;
            log_error("self-test map {}: {}: {}", map, name, observed.dump(-1, ' ', false, json::error_handler_t::replace));
        }
        checks.push_back({{"name", name}, {"map", map}, {"passed", ok}, {"observed", std::move(observed)}});
    }
};

void require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}

void pump_events() {
    SDL_Event event;
    while (SDL_PollEvent(&event))
        if (event.type == SDL_EVENT_QUIT) throw std::runtime_error("window closed during self-test");
}

// Replay the same timed inputs on the actual training map, with only the frame partition changed.
void replay_rates(Results& out, const Options& opt, const MapData& map, const std::vector<CarParams>& params) {
    Sim::Config cfg;
    cfg.backend = opt.backend;
    cfg.physicsHz = opt.physicsHz;
    cfg.tuning = opt.tuning;
    cfg.seed = opt.seed;
    glm::vec3 reference{};
    float referenceSpeed = 0;
    for (int hz : {60, 120, 144, 165, 240}) {
        pump_events();
        Sim world(map, params, {}, cfg);
        const auto& car = *world.player().body;
        const auto start = car.position();
        TickClock clock;
        for (int frame = 0; frame < 4 * hz; ++frame) {
            DriveInput keys;
            keys.up = frame < 3 * hz;
            keys.right = frame >= 2 * hz && frame < 3 * hz;
            clock.advance(1.0 / hz, [&] { world.update(TickClock::step, keys); });
        }
        if (hz == 60) {
            reference = car.position();
            referenceSpeed = car.kmh();
        }
        const float drift = glm::length(car.position() - reference);
        const float travel = glm::length(car.position() - start);
        // Allow solver noise, not a missing tick or stopped car.
        out.check("frame_rate_replay", std::abs(world.time() - 4) < 1e-6 && travel > 1 && drift < 0.1f &&
                  std::abs(car.kmh() - referenceSpeed) < 0.5f,
                  {{"fps", hz}, {"elapsed_s", world.time()}, {"travel_m", travel}, {"position_delta_m", drift}, {"kmh", car.kmh()}});
    }
}
}  // namespace

int App::self_test() {
    Results out;
    json result = {{"physics", opt_.backend == Backend::Jolt ? "jolt" : "ode"}, {"physics_hz_requested", opt_.physicsHz},
                   {"seed", opt_.seed}, {"renderer_requested", opt_.renderer}, {"renderer", r_->name()}, {"device", r_->device()}};
    const auto initial = r_->stats();
    auto draw = [&](double dt = TickClock::step, bool capture = false) {
        pump_events();
        clock_ += dt;
        frame(dt);
        Image image;
        if (capture) image = r_->read_pixels(w_, h_);
        r_->end_window();
        return image;
    };
    auto press = [&](SDL_Keycode key) {
        game_key(key, true);
        game_key(key, false);
    };
    // Run every gameplay tick but only submit frames at checkpoints.
    int tickCount = 0;
    auto advance = [&](int ticks) {
        for (int i = 0; i < ticks; ++i) {
            if (++tickCount % 60 == 0) pump_events();
            clock_ += TickClock::step;
            game_update(TickClock::step);
        }
    };
    auto idle = [&] {
        auto busy = [&] { return !started_ || gameTime_ < speechUntil_ || !pendingFile_.empty() || cutscene_ || resumeAfterSpeech_ || menuAfterSpeech_; };
        for (int i = 0; busy() && i < 60 * 60; ++i) advance(1);
        require(!busy(), "speech, explanation or cutscene did not finish in 60 simulated seconds");
    };
    auto choose = [&](int tag) {
        require(panel_.open, "answer requested without a question");
        const auto it = std::find(panel_.tags.begin(), panel_.tags.end(), tag);
        require(it != panel_.tags.end(), std::format("missing panel answer {}", tag));
        const auto rect = panel_line_rects().at(static_cast<std::size_t>(it - panel_.tags.begin()));
        game_click({rect.x + 5, rect.y + rect.w / 2}, {});
        require(!panel_.open, "answer click did not close panel");
    };
    auto read_game = [&] {
        const auto image = draw(TickClock::step, true);
        require(image.w == w_ && image.h == h_ && w_ > 0 && h_ > 0 && image.rgba.size() == static_cast<std::size_t>(w_) * h_ * 4,
                "game framebuffer readback failed");
        // Sample the scene away from the HUD. Presenting a clear colour alone is not a rendered map.
        int darkest = 765, brightest = 0;
        for (int y = vh_ / 3; y < 2 * vh_ / 3; y += 8) {
            const int row = h_ - vy_ - vh_ + y;
            for (int x = vw_ / 8; x < 7 * vw_ / 8; x += 8) {
                const auto* p = &image.rgba[(static_cast<std::size_t>(row) * w_ + vx_ + x) * 4];
                const int light = p[0] + p[1] + p[2];
                darkest = std::min(darkest, light);
                brightest = std::max(brightest, light);
            }
        }
        out.check("scene_readback", brightest - darkest > 30, {{"rgb_sum_min", darkest}, {"rgb_sum_max", brightest}});
        int yellow = 0, green = 0;
        for (int y = vh_ * 500 / 600; y < vh_; ++y) {
            const int row = h_ - vy_ - vh_ + y;
            for (int x = 0; x < vw_; ++x) {
                const auto* p = &image.rgba[(static_cast<std::size_t>(row) * w_ + vx_ + x) * 4];
                if (x < vw_ / 2 && p[0] > 170 && p[1] > 170 && p[2] < 80) ++yellow;
                if (x > vw_ / 2 && p[0] < 80 && p[1] > 170 && p[2] > 60 && p[2] < 205) ++green;
            }
        }
        return std::pair{yellow, green};
    };
    auto check_actors = [&] {
        const auto& peds = sim_->pedestrians();
        std::vector<glm::vec3> positions;
        float peakSpeed = 0, walked = 0;
        for (int second = 0; second < 8; ++second) {
            positions.clear();
            for (const auto& p : peds) positions.push_back(p.pos);
            advance(60);
            for (const auto& c : sim_->cars()) {
                if (!c.active || c.player || c.road < 0 || c.cmd <= 0) continue;
                const auto v = c.body->velocity();
                peakSpeed = std::max(peakSpeed, std::hypot(v.x, v.z));
            }
            for (std::size_t i = 0; i < std::min(peds.size(), positions.size()); ++i) {
                const float distance = glm::length(peds[i].pos - positions[i]);
                if (peds[i].active && peds[i].speed > 0 && distance < 4) walked = std::max(walked, distance);
            }
        }
        out.check("traffic_ai", peakSpeed > 0.1f, {{"peak_route_speed", peakSpeed}});
        if (!sim_->map().walks.empty()) out.check("pedestrian_motion", walked > 0.05f, {{"step_m", walked}, {"actors", peds.size()}});
    };
    auto check_drive = [&] {
        auto& car = *sim_->player().body;
        const auto start = car.position(), forward = car.forward();
        const float resting = car.kmh();
        game_key(SDLK_UP, true);
        advance(180);
        const float travel = glm::dot(car.position() - start, forward);
        const float peak = car.kmh();
        out.check("forward_acceleration", peak > resting + 5 && travel > 1, {{"start_kmh", resting}, {"kmh", peak}, {"forward_m", travel}});
        game_key(SDLK_RIGHT, true);
        advance(24);
        game_key(SDLK_RIGHT, false);
        game_key(SDLK_UP, false);
        const float turn = glm::dot(car.forward(), glm::cross(forward, glm::vec3(0, 1, 0)));
        out.check("steer_right", car.steer > 0 && turn > 0.001f, {{"steer", car.steer}, {"heading_right", turn}});
        game_key(SDLK_F, true);
        advance(120);
        game_key(SDLK_F, false);
        out.check("brake", car.kmh() < peak * 0.5f && sim_->player().brakeLights, {{"kmh", car.kmh()}, {"brake_lights", sim_->player().brakeLights}});
        const auto stopped = car.position(), facing = car.forward();
        game_key(SDLK_DOWN, true);
        advance(150);
        game_key(SDLK_DOWN, false);
        const float reverse = glm::dot(car.position() - stopped, facing);
        out.check("reverse", reverse < -0.5f && glm::dot(car.velocity(), facing) < 0 && sim_->player().reverseLights,
                  {{"forward_m", reverse}, {"kmh", car.kmh()}, {"reverse_lights", sim_->player().reverseLights}});
        game_key(SDLK_F, true);
        advance(120);
        game_key(SDLK_F, false);

        // Park an existing traffic body ahead. Only the contact callback can award the collision penalty.
        auto& cars = sim_->cars();
        auto target = std::find_if(cars.begin(), cars.end(), [](const Car& c) { return c.active && !c.player; });
        require(target != cars.end(), "no training traffic for collision fixture");
        target->parked = true;
        target->body->place(car.position() + car.forward() * 6.0f, car.forward());
        const int hits = sim_->rules().carHit, sounds = sim_->crashSounds;
        game_key(SDLK_UP, true);
        for (int i = 0; i < 240 && sim_->rules().carHit == hits; ++i) advance(1);
        game_key(SDLK_UP, false);
        out.check("parked_car_contact", sim_->rules().carHit > hits && sim_->crashSounds > sounds,
                  {{"penalties", sim_->rules().carHit - hits}, {"crash_events", sim_->crashSounds - sounds}});
    };
    auto score_signs = [&] {
        auto& rules = sim_->rules();
        const auto& signs = sim_->map().signs;
        const auto count = std::count_if(bank_.begin(), bank_.end(), [](const Question& q) { return q.category == "Ehliyet"; });
        int earned = 0, answered = 0;
        // Aim the script camera at map signs without moving the player or granting points.
        for (const auto& sign : signs) {
            if (rules.score() >= required_) break;
            const int id = static_cast<int>(count) + sign.number;
            if (std::find(answeredSigns_.begin(), answeredSigns_.end(), id) != answeredSigns_.end()) continue;
            const auto q = std::find_if(bank_.begin(), bank_.end(), [&](const Question& item) { return item.id == id; });
            require(q != bank_.end(), std::format("no bank record for L{}", sign.number));
            const glm::vec3 at(sign.pos[0], sign.pos[1] + 0.35f, sign.pos[2]);
            const glm::vec3 facing(sign.facing[0], sign.facing[1], sign.facing[2]);
            scene_->look_at(at + facing * 2.0f, at);
            const auto hit = scene_->pick(*sim_, 400, 300, 800, 600);
            if (hit.sign < 0 || signs.at(static_cast<std::size_t>(hit.sign)).number != sign.number) continue;
            press(SDLK_SPACE);
            require(sim_->paused(), "SPACE did not enable picking");
            game_click({400, 300}, {});
            require(panel_.open && panel_.kind == Panel::Sign && panel_.questionId == id && panel_.question.contains(q->text),
                    std::format("L{} did not open bank question {}", sign.number, id));
            const auto it = std::find(panel_.tags.begin(), panel_.tags.end(), 1);
            require(it != panel_.tags.end() && panel_.lines.at(static_cast<std::size_t>(it - panel_.tags.begin())).ends_with(q->answers[0]),
                    std::format("wrong answer marked correct for L{}", sign.number));
            const int before = rules.score();
            choose(1);
            const int delta = rules.score() - before;
            require(delta == 20 * q->group && delta > 0, std::format("L{} awarded {}, expected {}", sign.number, delta, 20 * q->group));
            earned += delta;
            ++answered;
            idle();
            require(!sim_->paused(), "question left simulation paused");
        }
        out.check("sign_picking_and_scoring", answered > 0 && rules.signRight == answered && rules.score() >= required_,
                  {{"questions", answered}, {"earned", earned}, {"score", rules.score()}, {"required", required_}});
        require(rules.score() >= required_, "sign answers did not reach pass threshold");
    };

    try {
        draw();
        require(screen_ == Screen::Title && win_ && maps_.size() == 5 && !bank_.empty(), "missing title, maps or quiz bank");
        out.check("startup", r_->stats().nativePresented > initial.nativePresented, {{"maps", maps_.size()}, {"questions", bank_.size()}});
        menu_key(SDLK_RETURN);
        require(screen_ == Screen::Help, "title did not open help");
        menu_key(SDLK_RETURN);
        for (int i = 0; screen_ != Screen::DriverList && i < 180; ++i) draw();
        require(screen_ == Screen::DriverList, "driver list did not open");
        menu_click({460, 720}, false);
        require(screen_ == Screen::NewDriver, "new driver form did not open");
        menu_text("Sürücü");
        menu_key(SDLK_TAB);
        menu_text("Test");
        menu_key(SDLK_TAB);
        menu_text("İzmir");
        menu_click({462, 705}, false);
        require(screen_ == Screen::Main && profile_ && profile_->unlocked() == 1 && !profile_->licence(), "fresh driver not created");
        menu_click({340, 360}, false);
        menu_click({342, 540}, false);
        require(screen_ == Screen::MapSelect && !modal_.empty(), "fresh driver bypassed the licence quiz");
        menu_key(SDLK_RETURN);
        menu_key(SDLK_ESCAPE);
        menu_click({227, 360}, false);
        for (int i = 0; i < 8; ++i) {
            require(quiz_ && quiz_->state() == LicenceQuiz::State::Asking, "licence quiz ended early");
            const auto rc = quiz_line_rect(quiz_->current().correct_line());
            require(rc.has_value(), "missing licence answer row");
            menu_click({rc->x + rc->z / 2, rc->y + rc->w / 2}, false);
        }
        require(profile_->licence(), "licence not earned after eight correct answers");
        if (!opt_.mute) {
            const int queued = movie_.audio ? movie_.audio->queued_bytes() : -1;
            out.check("cancan_intro_audio", movie_.active && queued > 0, {{"queued_bytes", queued}});
        }
        out.check("licence", profile_->score() == 80, {{"score", profile_->score()}, {"licence", profile_->licence()}});

        // Leave before the first drive, then select the saved driver from disk.
        const int driverId = profile_->id();
        const auto* back = giris_.find("SpeedButton12");
        require(back != nullptr, "missing Başa Dön button");
        menu_click(panel1() + glm::vec2(back->num("Left") + 5, back->num("Top") + 5), false);
        require(screen_ == Screen::Title && !profile_, "driver not released");
        profiles_ = parse_profiles(read_file(userDataPath_));
        menu_key(SDLK_RETURN);
        menu_key(SDLK_RETURN);
        draw(1.1);
        require(screen_ == Screen::DriverList, "driver list did not reopen");
        menu_key(SDLK_RETURN);
        require(screen_ == Screen::Main && profile_ && profile_->id() == driverId && profile_->licence(), "saved licence not restored");
        menu_click({340, 360}, false);
        require(screen_ == Screen::MapSelect, "map chooser did not open");
        menu_click({342, 540}, false);
        out.check("returning_driver", screen_ == Screen::Loading && profile_->score() == 80 && profile_->unlocked() == 1,
                  {{"score", profile_->score()}, {"unlocked", profile_->unlocked()}});

        int total = 0;
        const bool logo = cfg_.number("Logo").value_or(1) != 0 && to_lower_ascii(cfg_.text("Logo")) != "false";
        std::vector<CarParams> params;
        for (int index = 1; index <= 5; ++index) {
            out.map = index;
            if (index == 5) start_map(5);  // Otoban is demo-only, not a campaign unlock.
            require(screen_ == Screen::Loading && !scene_ && !sim_, "loader did not release prior scene and simulation");
            for (int i = 0; screen_ == Screen::Loading && i < 60; ++i) draw(0.1);
            require(screen_ == Screen::Game && scene_ && sim_ && mapIndex_ == index && sim_->map().index == index,
                    "map load failed: " + modal_);
            require(sim_->player().active && sim_->player().body && sim_->player().type == kPlayerType, "Yaris missing at spawn");
            auto& car = *sim_->player().body;
            const auto spawn = car.position();
            out.check("map_and_vehicle_spawn", std::isfinite(glm::length(spawn)) && std::abs(spawn.y) < 5 && sim_->player().road >= 0 &&
                      sim_->time() == 0 && sim_->rules().score() == 0 && answeredSigns_.empty(),
                      {{"name", sim_->map().name}, {"position", {spawn.x, spawn.y, spawn.z}}, {"time", sim_->time()}, {"score", sim_->rules().score()}});
            if (index == 1) params = scene_->car_params();
            const auto beforeDraw = r_->stats().nativePresented;
            draw();
            if (index == 1) {
                advance(36);
                out.check("greeting", greeting_ && showF2_ && scene_->camera_mode() == 3 && sim_->paused() && sim_->time() == 0,
                          {{"camera", scene_->camera_mode()}, {"instructions", showF2_}, {"elapsed_s", sim_->time()}});
                draw();
            }
            idle();
            require(!sim_->paused() && !greeting_ && scene_->camera_mode() == 1, "startup greeting did not release the simulation");
            check_actors();
            const auto [shown, text] = read_game();
            out.check("game_present", r_->stats().nativePresented > beforeDraw && text > 10,
                      {{"frames", r_->stats().nativePresented - beforeDraw}, {"meter_pixels", text}});
            if (index == 1) {
                if (opt_.mute) result["audio"] = "skipped: --mute";
                else {
                    audio_.update();
                    const auto& engine = engines_[kPlayerType - 1];
                    const int queued = engine ? engine->queued_bytes() : -1;
                    int left = queued;
                    for (int i = 0; queued > 0 && left == queued && i < 100; ++i) {
                        SDL_Delay(5);
                        left = engine->queued_bytes();
                    }
                    const auto* driver = SDL_GetCurrentAudioDriver();
                    out.check("engine_audio_consumption", audio_.enabled() && left >= 0 && left < queued,
                              {{"driver", driver ? driver : "none"}, {"queued_bytes", queued}, {"remaining_bytes", left}});
                }
                press(SDLK_SPACE);
                const double pausedTime = sim_->time();
                press(SDLK_F3);
                const auto [hidden, remaining] = read_game();
                out.check("hud_readback", shown > hidden + 10 && text > 10 && remaining > 10,
                          {{"help_pixels", shown}, {"help_hidden_pixels", hidden}, {"meter_pixels", text}});
                out.check("pause", sim_->paused() && sim_->time() == pausedTime, {{"before_s", pausedTime}, {"after_s", sim_->time()}});
                press(SDLK_SPACE);
                press(SDLK_H);
                const int before = sim_->rules().score();
                press(SDLK_H);
                const auto& messages = sim_->rules().messages();
                out.check("horn_violation", sim_->rules().score() == before - 3 && !messages.empty() &&
                          messages.back().text == Rules::message(Rules::Event::HornSpam), {{"delta", sim_->rules().score() - before}});
                press(SDLK_F4);
                require(!menuMode_ && !sim_->paused(), "F4 bypassed required score");
                check_drive();
                const auto& lamp = sim_->lights().at(0);
                bool red = false, yellow = false, green = false;
                for (int tick = 0; tick < 22 * 60 && !(red && yellow && green); ++tick) {
                    advance(1);
                    red |= lamp.red && !lamp.green && !lamp.yellow;
                    yellow |= lamp.yellow && !lamp.green;
                    green |= lamp.green && !lamp.red && !lamp.yellow;
                }
                out.check("traffic_light_cycle", red && yellow && green, {{"red", red}, {"yellow", yellow}, {"green", green}});
                for (int tick = 0; tick < 245 * 60 && !reportVisible_; ++tick) advance(1);
                require(reportVisible_ && reportTarget_ == 1 && sim_->paused() && cutscene_, "training timeout did not show failure report and cutscene");
                draw();
                idle();
                press(SDLK_RETURN);
                require(screen_ == Screen::Game && sim_ && !reportVisible_, "retry did not resume training");
                out.check("timeout_retry", !sim_->paused() && sim_->time() == 0 && sim_->rules().score() == 0 && profile_->unlocked() == 1,
                          {{"elapsed_s", sim_->time()}, {"score", sim_->rules().score()}, {"unlocked", profile_->unlocked()}});
            }
            const auto drive = car.drivetrain();
            int contacts = 0;
            float compression = 0;
            for (const auto& wheel : drive.wheels) {
                require(std::isfinite(wheel.compression), "non-finite suspension compression");
                compression = std::max(compression, std::abs(wheel.compression));
                contacts += wheel.contact;
            }
            out.check("suspension", compression > 0 && compression < 1 && std::abs(car.position().y - spawn.y) < 2 &&
                      (opt_.backend == Backend::Ode || contacts >= 2), {{"max_abs_compression", compression}, {"contacts", contacts}, {"height_m", car.position().y}});
            score_signs();
            const int points = sim_->rules().score();
            if (index <= 4) total += points;
            press(SDLK_F4);
            if (cutscene_) draw();
            idle();
            require(panel_.open && panel_.kind == Panel::Menu && !panel_.menuEsc && sim_->paused(), "pass menu did not open");
            out.check("mission_progression", session_total() == total && profile_->unlocked() == std::min(index + 1, 4) &&
                      (index != 4 || keyPanel_ == logo),
                      {{"score", points}, {"total", session_total()}, {"expected_total", total}, {"unlocked", profile_->unlocked()}});
            draw();
            if (index < 4) {
                choose(1);
                require(reportVisible_ && reportTarget_ == index + 1 && reportText_.contains(std::format("TOPLAM PUAN: {}", total)),
                        "next-map performance report missing or incorrect");
                draw();
                press(SDLK_RETURN);
            } else {
                choose(3);  // Never submit a score to the external site.
                require(screen_ == Screen::Main && !sim_ && !scene_ &&
                        std::ranges::none_of(engines_, [](const auto& v) { return bool(v); }), "exit did not release world and engine audio");
            }
            out.check("map_transition_cleanup", !sim_ && !scene_ && (index >= 4 || screen_ == Screen::Loading),
                      {{"scene_released", !scene_}, {"simulation_released", !sim_}});
            const auto saved = parse_profiles(read_file(userDataPath_));
            const auto& driver = saved.at(static_cast<std::size_t>(profile_->id() - 1));
            out.check("save_reload", driver.name() == "Sürücü" && driver.city() == "İzmir" && driver.licence() && driver.score() == points &&
                      driver.unlocked() == std::min(index + 1, 4) && driver.key() == score_key(total),
                      {{"score", driver.score()}, {"expected_score", points}, {"unlocked", driver.unlocked()}, {"key", driver.key()}, {"expected_key", score_key(total)}});
        }
        out.map = 1;
        replay_rates(out, opt_, maps_.front(), params);
    } catch (const std::exception& e) {
        out.check("scenario", false, {{"error", e.what()}, {"screen", static_cast<int>(screen_)}, {"time_s", gameTime_}});
    }
    out.map = 0;
    const auto& stats = r_->stats();
    const bool gl = gl_ != nullptr;
    out.check("renderer", stats.nativePresented > initial.nativePresented && (opt_.renderer == "auto" || opt_.renderer == (gl ? "gl" : "vulkan")),
              {{"native_presented", stats.nativePresented - initial.nativePresented}, {"renderer", r_->name()}});
    if (opt_.fsr >= 0) out.check("upscaling", stats.upscaledPresented > initial.upscaledPresented, {{"upscaled_presented", stats.upscaledPresented - initial.upscaledPresented}});
    if (opt_.frameGen) out.check("frame_generation", stats.generatedPresented > initial.generatedPresented, {{"generated_presented", stats.generatedPresented - initial.generatedPresented}});
    result["passed"] = out.failures == 0;
    result["failures"] = out.failures;
    result["checks"] = std::move(out.checks);
    std::ofstream file(opt_.selfTest);
    file << result.dump(2, ' ', false, json::error_handler_t::replace) << '\n';
    file.close();
    if (!file) {
        log_error("cannot write self-test results: {}", opt_.selfTest.string());
        return 1;
    }
    return out.failures ? 3 : 0;
}
}  // namespace tto
