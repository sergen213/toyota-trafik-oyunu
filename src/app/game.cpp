// In-game flow (TFormOyun): map start, HUD, keys, question panel, map end, report.
// Behaviour follows docs/re/RULES.md §3 and docs/re/DRIVING.md §2/§7; HUD canvas is 800x600.
#include <algorithm>
#include <cmath>
#include <format>
#include <numbers>

#include "app/app.hpp"
#include "core/log.hpp"

namespace tto {
namespace {
constexpr glm::vec4 kHud{0, 1, 0.498f, 1};
constexpr glm::vec4 kYellow{1, 1, 0, 1};
constexpr glm::vec4 kRapor{0.439f, 0.859f, 0.576f, 1};
constexpr float kLine = 20;

bool logo_enabled(const VddNode& cfg) {
    return cfg.number("Logo").value_or(1) != 0 && to_lower_ascii(cfg.text("Logo")) != "false";
}

// WrapText(s, 60): break at the last space before column 60.
std::vector<std::string> wrap60(const std::string& s) {
    std::vector<std::string> out;
    std::string rest = s;
    auto cps = [](const std::string& t) {
        std::size_t n = 0;
        for (unsigned char c : t) n += (c & 0xC0) != 0x80;
        return n;
    };
    while (cps(rest) > 60) {
        std::size_t cp = 0, cut = std::string::npos;
        for (std::size_t i = 0; i < rest.size(); ++i) {
            if ((static_cast<unsigned char>(rest[i]) & 0xC0) != 0x80) ++cp;
            if (cp > 60) break;
            if (rest[i] == ' ') cut = i;
        }
        if (cut == std::string::npos) break;
        out.push_back(rest.substr(0, cut));
        rest = rest.substr(cut + 1);
    }
    out.push_back(rest);
    return out;
}
}  // namespace

int App::session_total() const { return perMap_[1] + perMap_[2] + perMap_[3] + perMap_[4]; }

void App::start_map(int index) {
    const MapData& m = maps_.at(static_cast<std::size_t>(index - 1));
    if (sim_) schoolBus_ = sim_->rules().schoolBus;
    else started_ = false;
    if (movie_.active) stop_movie();
    music_.reset();
    engines_ = {};
    crash_.reset();
    trainSnd_.reset();
    bell_.reset();
    water_.reset();
    cutClips_.clear();
    cutscene_ = resumeAfterSpeech_ = menuAfterSpeech_ = keyPanel_ = false;
    autodriveUntil_ = 0;
    autoFrom_ = autoTo_ = -1;
    mapIndex_ = loadingMap_ = index;
    timeLimit_ = cfg_.number(m.timeKey).value_or(m.timeDefault);
    required_ = static_cast<int>(cfg_.number(std::format("Ayarlar-Harita{}Puan", index)).value_or(200));
    goto_screen(Screen::Loading);
    loadingUntil_ = 1.5;  // loader frame stays up while the builder runs
    scene_.reset();
    sim_.reset();
}

void App::load_map(int index) {
    const MapData& m = maps_.at(static_cast<std::size_t>(index - 1));
    scene_ = std::make_unique<Scene>(*r_, *fs_, cfg_);
    scene_->load_map(m, rng_);
    scene_->load_cars(rng_);
    scene_->load_people();
    Sim::Config sc;
    sc.backend = opt_.backend;
    sc.physicsHz = opt_.physicsHz;
    sc.tuning = opt_.tuning;
    sc.seed = static_cast<unsigned>(rng_());
    sc.pedColors = scene_->people_colors();
    if (const auto limit = cfg_.number("Ayarlar-EtkinArabaSayisi"); limit && std::isfinite(*limit))
        sc.activeCarLimit = static_cast<int>(std::clamp(*limit, 0.0, 16.0));
    sim_ = std::make_unique<Sim>(m, scene_->car_params(), scene_->car_colors(rng_), std::move(sc));
    scene_->load_collision(sim_->physics());
    // Each campaign builder clears its own slot and all subsequent ones. Otoban clears none.
    for (int stage = index; stage <= 4; ++stage) perMap_[stage] = 0;
    sim_->rules().schoolBus = schoolBus_;
    sim_->onHorn = [this](const Car& car) {
        if (!audio_.enabled()) return;
        const auto file = cfg_.text(std::format("Arabalar-{}-KornaSes", kVehicleTypes[car.type - 1].key), "Arabalar\\korna.wav");
        if (auto p = fs_->find(file)) {
            const float d = glm::length(car.body->position() - scene_->camera_pos());
            audio_.play(audio_.load(*p), std::pow(10.0f, -std::round(d) / 20.0f));
        }
    };
    greeting_ = !started_;
    scene_->set_camera_mode(greeting_ ? 3 : 1);
    answeredSigns_.clear();
    panel_ = {};
    arrowSign_.reset();
    reportVisible_ = false;
    menuMode_ = false;
    if (!started_) sim_->set_paused(true);
    startDelay_ = 0;
    gameTime_ = 0;
    speechUntil_ = 0;
    pendingFile_.clear();
    showF1_ = showF2_ = false;
    showF3_ = true;
    lastYieldSnd_ = 0;
    std::fill(std::begin(keys_), std::end(keys_), false);
    log_info("map {} '{}' loaded: limit {} s, required {} points", index, m.name, timeLimit_, required_);
}

DriveInput App::drive_input() const {
    DriveInput in;
    const bool frozen = !started_ || panel_.open || reportVisible_ || cutscene_ || gameTime_ < speechUntil_;
    if (frozen) return in;
    in.up = keys_[0];
    in.down = keys_[1];
    in.left = keys_[2];
    in.right = keys_[3];
    in.brake = keys_[4];
    in.handbrake = keys_[5];
    if (joyMode_ && joy_) {
        const int count = SDL_GetNumJoystickAxes(joy_);
        if (std::max({opt_.steeringAxis, opt_.throttleAxis, opt_.brakeAxis}) >= count) return in;
        const auto axis = [&](int i) {
            const int raw = SDL_GetJoystickAxis(joy_, i);
            return static_cast<float>(raw) / (raw < 0 ? 32768.0f : 32767.0f);
        };
        const auto calibrated = [&](float v) {
            const float magnitude = std::max(0.0f, std::abs(v) - opt_.deadZone) / (1.0f - opt_.deadZone);
            return std::copysign(magnitude, v);
        };
        in.joystick = true;
        in.joyX = std::round(100 * std::clamp(calibrated(axis(opt_.steeringAxis)) * opt_.sensitivity, -1.0f, 1.0f));
        in.brake = in.brake || SDL_GetJoystickButton(joy_, 0);
        if (opt_.brakeAxis < 0) {
            in.joyY = std::round(100 * calibrated(axis(opt_.throttleAxis)));
        } else {
            // Separate pedals rest at +32767 and reach full travel at -32768.
            const auto pedal = [&](int i) { return calibrated((1.0f - axis(i)) * 0.5f); };
            in.joyY = -std::round(100 * pedal(opt_.throttleAxis));
            if (!in.brake) {
                in.brakeAmount = pedal(opt_.brakeAxis);
                in.brake = in.brakeAmount > 0;
            }
        }
    }
    return in;
}

void App::game_update(double dt) {
    if (screen_ == Screen::Loading) return;
    gameTime_ += dt;
    if (!started_) {
        startDelay_ += dt;
        if (startDelay_ > 0.5) {
            started_ = true;
            showF2_ = true; // 0x52dfec calls the F2 handler before the introductory narration.
            const double duration = speech("sesler\\giris", "giris001.wav");
            scene_->start_greeting(sim_->wall(), duration);
            speechUntil_ = gameTime_ + duration;
            resumeAfterSpeech_ = true;  // 0x52dfec pauses the actors and clock through the greeting
        }
    }
    if (!pendingFile_.empty() && gameTime_ >= pendingAt_) {
        speechUntil_ = gameTime_ + speech(pendingDir_, pendingFile_);
        pendingFile_.clear();
    }
    if (cutscene_ && gameTime_ >= speechUntil_) {
        if (!cutClips_.empty()) {
            // TimerUyari 0x50a7e4: the Yaris reply starts at MCI frame 0x2ef.
            if (const double fps = movie_.video.frame_rate(); movie_.active && fps > 0) {
                movie_.t = 751.0 / fps;
                movie_tick(0);
            }
            const auto& [dir, file] = cutClips_.front();
            speechUntil_ = gameTime_ + speech(dir, file);
            cutClips_.clear();
        } else {
            cutscene_ = false;  // queue empty: stop the video and hide the panel
            stop_movie();
        }
    }
    const bool talking = gameTime_ < speechUntil_ || !pendingFile_.empty() || cutscene_;
    if (!talking && resumeAfterSpeech_) {
        if (greeting_) {
            greeting_ = showF2_ = false;
            scene_->set_camera_mode(1); // ActorAnimEndFrameReached, 0x52f2b4
        }
        resumeAfterSpeech_ = false;
        panel_.open = false;
        arrowSign_.reset();
        sim_->set_paused(false);
    }
    if (!talking && menuAfterSpeech_) {
        menuAfterSpeech_ = false;
        open_menu_question(false);
    }
    if (gameTime_ < autodriveUntil_) autodrive_step();
    else if (autodriveUntil_ > 0) {
        autodriveUntil_ = 0;
        keys_[0] = keys_[1] = keys_[2] = keys_[3] = false;
    }
    const int crash0 = sim_->crashSounds;
    sim_->set_camera_mode(scene_->camera_mode());
    sim_->update(dt, replay_input(drive_input()));
    if (sim_->crashSounds != crash0) {
        if (joy_ && opt_.rumble) SDL_RumbleJoystick(joy_, 30000, 16000, 150);
        if (!crash_ || !crash_->playing()) {
            if (auto p = fs_->find(std::format("sesler\\crash{}.wav", std::uniform_int_distribution<int>(1, 12)(rng_))))
                crash_ = audio_.start(audio_.load(*p));
        }
    }
    scene_->update_camera(*sim_, dt);
    if (!sim_->paused()) scene_->update(dt);
    if (audio_.enabled()) world_sounds();
    if (!sim_->paused() && !menuMode_ && !talking && !reportVisible_ && sim_->time() >= timeLimit_) map_end();
}

void App::game_key(SDL_Keycode k, bool down) {
    const int idx = k == SDLK_UP ? 0 : k == SDLK_DOWN ? 1 : k == SDLK_LEFT ? 2 : k == SDLK_RIGHT ? 3 :
                    k == SDLK_F ? 4 : k == opt_.handbrakeKey ? 5 : -1;
    if (idx >= 0) keys_[idx] = down;
    if (!down || screen_ != Screen::Game) return;
    if (reportVisible_) {
        if (cutscene_) return;
        if (k == SDLK_RETURN || k == SDLK_KP_ENTER) close_report();
        return;
    }
    if (!started_ || gameTime_ < speechUntil_ || panel_.open || cutscene_) return;
    if (demo_ && k >= SDLK_1 && k <= SDLK_5) {
        sim_->set_paused(true);
        reportTarget_ = static_cast<int>(k - SDLK_1) + 1;
        reportText_ = sim_->rules().report(session_total());
        reportVisible_ = true;
        return;
    }
    if (demo_ && k >= SDLK_7 && k <= SDLK_9) {
        sim_->set_paused(true);
        start_cutscene(1 + 3 * static_cast<int>(k - SDLK_7));
        resumeAfterSpeech_ = true;
        return;
    }
    switch (k) {
        case SDLK_SPACE:
            if (!menuMode_) {
                sim_->set_paused(!sim_->paused());
                if (!sim_->paused()) arrowSign_.reset();
            }
            break;
        case SDLK_F4:
            if (!sim_->paused() && sim_->rules().score() >= required_) map_end();
            break;
        case SDLK_ESCAPE: open_menu_question(true); break;
        case SDLK_F1: showF1_ = !showF1_; break;
        case SDLK_F2: showF2_ = !showF2_; break;
        case SDLK_F3: showF3_ = !showF3_; break;
        case SDLK_H: sim_->horn(); break;
        case SDLK_T:  // "Öndeki Taşıta Geç": drive the car ahead once the map's points are reached (not police/ambulance)
            if (!sim_->paused() && sim_->rules().score() >= required_) sim_->take_over_ahead();
            break;
        case SDLK_Y: sim_->take_over(kPlayerType - 1); break;  // "Afacan'a Geç"
        case SDLK_J:  // joystick / keyboard toggle (0x52e5cf)
            joyMode_ = !joyMode_;
            sim_->rules().notice(joyMode_ ? exe_->ansi_or(0x52ea78, "Joystick Modu Açık") : exe_->ansi_or(0x52ea94, "Klavye Modu Açık"), sim_->wall());
            break;
        case SDLK_C: sim_->toggle_signal(true); break;
        case SDLK_V: sim_->toggle_signal(false); break;
        case SDLK_K: if (!sim_->paused()) scene_->cycle_camera(true); break;
        case SDLK_L: if (!sim_->paused()) scene_->cycle_camera(false); break;
        case SDLK_O: scene_->set_camera_mode(1); break;
        case SDLK_M:
            scene_->radio_gesture(sim_->wall());
            if (radio_) {
                radio_.reset();
            } else if (!playlist_.empty()) {
                if (auto p = track_path(playlist_[static_cast<std::size_t>(radioTrack_) % playlist_.size()])) radio_ = audio_.loop(audio_.load(*p), radioGain_);
            }
            break;
        case SDLK_N:
            if (!playlist_.empty()) {
                radioTrack_ = (radioTrack_ + 1) % static_cast<int>(playlist_.size());
                if (auto p = track_path(playlist_[static_cast<std::size_t>(radioTrack_)])) radio_ = audio_.loop(audio_.load(*p), radioGain_);
            }
            break;
        case SDLK_Z:  // radio volume up / down (0x52e7df / 0x52e7f9)
        case SDLK_X:
            radioGain_ = std::clamp(radioGain_ + (k == SDLK_Z ? 0.1f : -0.1f), 0.0f, 1.0f);
            if (radio_) radio_->set_gain(radioGain_);
            break;
        default: break;
    }
}

std::vector<glm::vec4> App::panel_line_rects() const {
    std::vector<glm::vec4> out;
    const auto q = wrap60(panel_.question);
    const float n = static_cast<float>(q.size() + panel_.lines.size());
    float y = 575 - 25 * (n + 3) + kLine * static_cast<float>(q.size());
    for (std::size_t i = 0; i < panel_.lines.size(); ++i, y += kLine) out.push_back({30, y, 560, kLine});
    return out;
}

void App::game_click(glm::vec2 hud, glm::vec2) {
    if (screen_ != Screen::Game || !started_ || reportVisible_ || cutscene_ || gameTime_ < speechUntil_) return;
    if (panel_.open) {
        const auto rects = panel_line_rects();
        for (std::size_t i = 0; i < rects.size(); ++i) {
            const auto& r = rects[i];
            if (hud.x >= r.x && hud.x < r.x + r.z && hud.y >= r.y && hud.y < r.y + r.w && panel_.tags[i] != 0) {
                answer(panel_.tags[i]);
                return;
            }
        }
        return;
    }
    if (!sim_->paused() || menuMode_) return;  // picking only while paused
    const auto pk = scene_->pick(*sim_, hud.x, hud.y, 800, 600);
    if (pk.sign >= 0) open_sign_question(pk.sign);
    else if (pk.car >= 0) open_violator_question(pk.car);
    else if (pk.ped >= 0) open_pedestrian_question(pk.ped);
}

void App::open_sign_question(int sign) {
    const auto& s = sim_->map().signs.at(static_cast<std::size_t>(sign));
    const int ne = static_cast<int>(std::count_if(bank_.begin(), bank_.end(), [](const Question& q) { return q.category == "Ehliyet"; }));
    const int id = ne + s.number;  // SoruBank id 71+nn (RULES.md §3.3)
    const auto it = std::find_if(bank_.begin(), bank_.end(), [&](const Question& q) { return q.id == id; });
    if (it == bank_.end()) {
        log_warn("Lehva bigisi bulunamadi : {}", s.number);
        return;
    }
    panel_ = {};
    panel_.open = true;
    panel_.kind = Panel::Sign;
    panel_.sign = sign;
    panel_.group = it->group;
    panel_.questionId = id;
    panel_.question = "Soru : " + it->text + std::format(" (+{})", it->group * 20);
    if (std::find(answeredSigns_.begin(), answeredSigns_.end(), id) != answeredSigns_.end()) {
        panel_.lines = {"", exe_->ansi_or(0x53419c, "Bu soru daha önce soruldu."), ""};
        panel_.tags = {0, 99, 0};
        speechUntil_ = gameTime_ + speech_random("bilmistin", 'b', 5);
        resumeAfterSpeech_ = true;
        log_info("sign L{} already answered", s.number);
        return;
    }
    const AskedQuestion a = shuffle_question(*it, rng_);
    static const char* pre[3] = {"a ) ", "b ) ", "c ) "};
    for (int i = 0; i < 3; ++i) {
        panel_.lines.push_back(pre[i] + a.line(i));
        panel_.tags.push_back(kPermutations[static_cast<std::size_t>(a.perm)][static_cast<std::size_t>(i)] + 1);
    }
    arrowSign_ = sign;
}

void App::open_violator_question(int car) {
    Car& c = sim_->cars().at(static_cast<std::size_t>(car));
    if (c.violation <= 0) return;  // a clean car does nothing
    const int code = c.violation;
    c.violation = 0;  // each violation can be asked once
    static const std::uint32_t correct[4] = {0, 0x532eec, 0x532f48, 0x532f64};
    static const char* fb[4] = {"", "Bu araç ışık ihlali yaptı.", "Bu araç etrafı kirletiyor.", "Bu araç yanlış park etmiş."};
    const std::string ans[3] = {exe_->short_or(correct[code], fb[code]), exe_->short_or(0x532f08, "Bu aracın son muayene süresi geçmiş."),
                                exe_->short_or(0x532f30, "Aracın farları kırık.")};
    panel_ = {};
    panel_.open = true;
    panel_.kind = Panel::Violator;
    panel_.car = car;
    panel_.violator = code;
    panel_.group = code == 1 ? 5 : 3;
    panel_.question = std::format("Soru :  (+{})", panel_.group * 20);
    const int perm = std::uniform_int_distribution<int>(0, 5)(rng_);
    static const char* pre[3] = {"a ) ", "b ) ", "c ) "};
    for (int i = 0; i < 3; ++i) {
        const int k = kPermutations[static_cast<std::size_t>(perm)][static_cast<std::size_t>(i)];
        panel_.lines.push_back(pre[i] + ans[k]);
        panel_.tags.push_back(k + 1);
    }
}

void App::open_pedestrian_question(int ped) {
    // 0x532c5c pedestrian branch: a red/yellow light governs the pedestrian and differs from the latched one.
    const int light = sim_->pedestrian_violation(ped);
    Pedestrian& p = sim_->pedestrians().at(static_cast<std::size_t>(ped));
    if (light < 0 || light == p.latchedLight) return;
    p.latchedLight = light;
    const std::string ans[3] = {exe_->short_or(0x532f80, "Bu yaya kırmızı ışıkta geçti."),
                                exe_->short_or(0x532fa0, "Bu yaya karşıdan karşıya geçerken koşuyordu."),
                                exe_->short_or(0x532fd0, "Yaya etrafa çöp attı.")};
    panel_ = {};
    panel_.open = true;
    panel_.kind = Panel::Violator;
    panel_.violator = Rules::PedestrianRed;
    panel_.group = 3;
    panel_.question = std::format("Soru :  (+{})", panel_.group * 20);
    const int perm = std::uniform_int_distribution<int>(0, 5)(rng_);
    static const char* pre[3] = {"a ) ", "b ) ", "c ) "};
    for (int i = 0; i < 3; ++i) {
        const int k = kPermutations[static_cast<std::size_t>(perm)][static_cast<std::size_t>(i)];
        panel_.lines.push_back(pre[i] + ans[k]);
        panel_.tags.push_back(k + 1);
    }
}

void App::world_sounds() {
    // Volumes are DirectSound 1/100 dB: gain = 10^(-k*d/2000).
    auto gain = [](float k, float d) { return std::pow(10.0f, -k * d / 2000.0f); };
    auto loop = [&](std::unique_ptr<Audio::Voice>& v, const char* file, bool on, float g) {
        if (!on) {
            v.reset();
            return;
        }
        if (!v || !v->playing())
            if (auto p = fs_->find(file)) v = audio_.loop(audio_.load(*p), g);
        if (v) v->set_gain(sim_->paused() ? 0.0f : g);
    };
    const glm::vec3 cam = scene_->camera_pos();
    // TMotorlu.Progress 0x5438b6: separate engine voices with a 45 m cutoff.
    for (const auto& c : sim_->cars()) {
        auto& voice = engines_[static_cast<std::size_t>(c.type - 1)];
        const bool emergency = c.type == 12 || c.type == 13;
        if (!c.active || (emergency && !c.siren)) {
            voice.reset();
            continue;
        }
        const auto& car = *c.body;
        const float d = glm::length(car.position() - cam);
        const char* file = c.type == 12 ? "Arabalar\\ambulans.wav" : c.type == 13 ? "Arabalar\\polis.wav" : "Arabalar\\motor.wav";
        loop(voice, file, d <= 45, c.player ? gain(200, std::round(std::max(d, 6.f))) : gain(100, std::round(d)));
        if (!voice || emergency || sim_->paused()) continue;
        // Use actual shaft RPM for Jolt; oxGLODE uses road speed.
        const float kmh = opt_.backend == Backend::Jolt
                            ? std::abs(car.drivetrain().rpm) * (std::numbers::pi_v<float> / 30) * car.params().radius * 10.8f
                            : car.kmh();
        const float base = kmh < 20 ? 0.0f : kmh < 40 ? 20.0f : 40.0f;
        voice->set_pitch(std::round((kmh - base) * 300 + 11500) / 11025.0f);
    }
    // Train (sesler\Tren.wav): XZ distance to the train segment, silent beyond 90 m, -60 dB/100 per m.
    float td = 1e9f;
    if (sim_->has_train() && sim_->train().running) {
        const glm::vec3 t = sim_->train_pos();
        const float z = std::clamp(cam.z, t.z - 28, t.z + 28);
        td = std::max(4.0f, glm::length(glm::vec2(cam.x - t.x, cam.z - z)));
    }
    loop(trainSnd_, "sesler\\Tren.wav", td <= 90, gain(60, td) * 2.0f);
    // Level-crossing bell (sesler\DingDing.wav) while a boom moves, <= 45 m, -50 dB/100 per m (min 3).
    float bd = 1e9f;
    for (const auto& x : sim_->crossings())
        if (x.moving) bd = std::min(bd, std::max(3.0f, glm::length(x.pos - cam)));
    loop(bell_, "sesler\\DingDing.wav", bd <= 45, gain(50, bd) * 2.0f);
    // Kasaba water (sesler\Su.wav): distance from the line near the origin ~ |camera.z| [G], silent beyond 50 m.
    const float wd = std::max(4.0f, std::abs(cam.z));
    loop(water_, "sesler\\Su.wav", mapIndex_ == 2 && wd <= 50, gain(60, wd) * 2.0f);
    // Every 5th "Dikkat Yayaya Öncelik Tanı" plays sesler\yaya.wav (0x509304).
    if (sim_->pedYieldSounds != lastYieldSnd_) {
        lastYieldSnd_ = sim_->pedYieldSounds;
        if (auto p = fs_->find("sesler\\yaya.wav")) audio_.play(audio_.load(*p));
    }
}

void App::open_menu_question(bool esc) {
    menuMode_ = true;
    sim_->set_paused(true);
    panel_ = {};
    panel_.open = true;
    panel_.kind = Panel::Menu;
    panel_.menuEsc = esc;
    if (esc) {
        panel_.question = exe_->short_or(0x533180, "Oyundan çıkmak istediğinize emin misiniz?");
        panel_.lines = {"", exe_->short_or(0x5331ac, " > Hayır, oyuna devam et."), exe_->short_or(0x5331c8, " > Evet, oyundan çıkmak istiyorum.")};
        panel_.tags = {0, 2, 3};
    } else {
        panel_.question = exe_->short_or(0x5331f4, "Tebrikler ! Devam etmek için seçiniz...");
        std::string t1;
        if (mapIndex_ < 4) t1 = exe_->short_or(0x533264, " > Bir sonraki haritaya geç.");
        else if (keyPanel_) t1 = exe_->short_or(0x53321c, ">> Sonucu TOYOTASA'ya yolla...");
        panel_.lines = {t1, exe_->short_or(0x53323c, " > Bu haritaya devam et."), exe_->short_or(0x533258, " > Çıkış.")};
        panel_.tags = {t1.empty() ? 0 : 1, 2, 3};
    }
}

void App::answer(int tag) {
    Rules& r = sim_->rules();
    const double now = sim_->wall();
    if (panel_.kind == Panel::Menu) {
        panel_.open = false;
        if (tag == 1) {
            if (mapIndex_ < 4) {
                sim_->reset_clock();
                reportTarget_ = mapIndex_ + 1;
                reportText_ = r.report(session_total());
                reportVisible_ = true;
            } else {
                // ShellExecute open ".../toyotatrafikoyunu.aspx?puan=" + key (the site is defunct), then exit to the menu.
                const std::string key = score_key(session_total());
                log_info("game finished: key {} total {}", key, session_total());
                SDL_OpenURL(("http://turkiye.toyotasa.com.tr/toyotatrafikoyunu.aspx?puan=" + key).c_str());
                keyPanel_ = false;
                exit_to_menu();
            }
        } else if (tag == 2) {
            keyPanel_ = false;
            if (sim_->time() >= timeLimit_) sim_->reset_clock();
            menuMode_ = false;
            sim_->set_paused(false);
        } else if (tag == 3) {
            keyPanel_ = false;
            exit_to_menu();
        }
        return;
    }
    if (tag == 99 || tag == 0) return;
    const bool ok = tag == 1;
    panel_.open = false;
    std::string explainDir, explainFile;
    if (panel_.kind == Panel::Sign) {
        r.sign_answer(ok, panel_.group, now);
        if (ok) answeredSigns_.push_back(panel_.questionId);
        explainDir = "sesler\\levha";
        explainFile = std::format("c{}.wav", panel_.questionId - 5);
    } else {
        r.violator_answer(ok, static_cast<Rules::Violator>(panel_.violator), now);
        explainDir = "sesler\\trafik";
        explainFile = std::format("t{:03}.wav", panel_.violator);
    }
    log_info("answer {} -> score {}", ok ? "correct" : "wrong", r.score());
    const double d = ok ? speech_random("dogru", 'd', 30) : speech_random("yanlis", 'y', 30);
    speechUntil_ = gameTime_ + d;
    pendingDir_ = explainDir;
    pendingFile_ = explainFile;
    pendingAt_ = gameTime_ + d;
    resumeAfterSpeech_ = true;
}

void App::map_end() {
    Rules& r = sim_->rules();
    if (r.score() < required_) {
        log_info("map {} failed: {} < {} points", mapIndex_, r.score(), required_);
        r.set_score(0);
        answeredSigns_.clear();
        sim_->reset_clock();
        start_cutscene(1);
        reportTarget_ = mapIndex_;
        reportText_ = r.report(session_total());
        reportVisible_ = true;
        sim_->set_paused(true);
        return;
    }
    // The original has four campaign slots, not one slot per playable map.
    if (mapIndex_ <= 4) perMap_[mapIndex_] = r.score();
    log_info("map {} passed with {} points", mapIndex_, r.score());
    if (mapIndex_ == 1) speechUntil_ = gameTime_ + speech_random("ilk_etabi_gecme", 'i', 5);
    if (mapIndex_ == 2 || mapIndex_ == 4) start_cutscene(mapIndex_ == 2 ? 4 : 7);
    keyPanel_ = mapIndex_ == 4 && logo_enabled(cfg_);
    if (profile_ && mapIndex_ < 4 && profile_->unlocked() < mapIndex_ + 1) {
        profile_->set_unlocked(mapIndex_ + 1);
        save_profile();
    }
    menuMode_ = true;
    sim_->set_paused(true);
    if (cutscene_ || gameTime_ < speechUntil_) menuAfterSpeech_ = true;
    else open_menu_question(false);
}

void App::start_cutscene(int firstK) {
    // With +0x214 set, 0x534ec8/0x535029/0x535221 queue the car and Yaris, not standalone narration.
    static const char* carNames[3] = {"camry", "rav4", "sedan"};
    const std::string car = carNames[std::uniform_int_distribution<int>(0, 2)(rng_)];
    const bool logo = logo_enabled(cfg_);
    const int k = firstK + std::uniform_int_distribution<int>(0, 2)(rng_);
    const int ky = firstK + std::uniform_int_distribution<int>(0, 2)(rng_);
    const bool ls = !logo && firstK != 1;
    cutClips_ = {{"Video\\yaris", "yaris" + (ls && firstK == 7 ? std::string("7ls") : std::to_string(ky)) + ".wav"}};
    start_movie("Video\\" + car + (logo ? "_yaris_L.mpg" : "_yaris.mpg"), false);
    cutscene_ = true;
    speechUntil_ = gameTime_ + speech("Video\\" + car, car + (ls ? std::to_string(firstK) + "ls" : std::to_string(k)) + ".wav");
}

void App::close_report() {
    reportVisible_ = false;
    if (reportTarget_ != mapIndex_) {
        start_map(reportTarget_);
        return;
    }
    const int score = sim_->rules().score();  // same-map Demo report resets counters only
    sim_->rules().reset_attempt();
    sim_->rules().set_score(score);
    menuMode_ = false;
    sim_->set_paused(false);
}

void App::exit_to_menu() {
    save_profile();
    schoolBus_ = sim_->rules().schoolBus;
    crash_.reset();
    scene_.reset();
    sim_.reset();
    engines_ = {};
    radio_.reset();
    trainSnd_.reset();
    bell_.reset();
    water_.reset();
    panel_ = {};
    menuMode_ = false;
    keyPanel_ = false;
    goto_screen(Screen::Main);
    introTime_ = clock_ - introTick_ * 0.015;
    play_music("sesler\\trafik_ses2.mp3");
}

void App::autodrive_step() {
    const MapData& m = sim_->map();
    Car& c = sim_->player();
    const glm::vec3 P = c.body->position();
    auto node = [&](int i) { const auto& n = m.nodes[static_cast<std::size_t>(i)].pos; return glm::vec3(n[0], 0, n[2]); };
    if (autoTo_ < 0) {
        autoFrom_ = c.from;
        autoTo_ = c.to;
    }
    const glm::vec3 flatP(P.x, 0, P.z);
    if (glm::length(flatP - node(autoTo_)) < 4.0f) {
        std::vector<int> opts;
        for (const auto& r : m.roads) {
            const int o = r.a == autoTo_ ? r.b : r.b == autoTo_ ? r.a : -1;
            if (o >= 0 && o != autoFrom_) opts.push_back(o);
        }
        if (opts.empty()) opts.push_back(autoFrom_);
        autoFrom_ = autoTo_;
        autoTo_ = opts[std::uniform_int_distribution<std::size_t>(0, opts.size() - 1)(rng_)];
    }
    const glm::vec3 A = node(autoFrom_), B = node(autoTo_);
    const glm::vec3 f = glm::normalize(B - A + glm::vec3(1e-4f, 0, 0));
    const glm::vec3 right = glm::normalize(glm::cross(f, glm::vec3(0, 1, 0)));
    const float along = glm::dot(flatP - A, f);
    const glm::vec3 tp = A + f * (along + 7.0f) + right * 1.5f;  // right-hand lane, 7 m look-ahead
    const glm::vec3 fw = glm::normalize(glm::vec3(c.body->forward().x, 0, c.body->forward().z));
    const glm::vec3 to = glm::normalize(tp - flatP);
    const float ang = std::atan2(-glm::cross(fw, to).y, glm::dot(fw, to));  // + = target to the right
    const float kmh = c.body->kmh();
    keys_[3] = ang > 0.05f;
    keys_[2] = ang < -0.05f;
    keys_[0] = kmh < (std::abs(ang) > 0.4f ? 15.0f : 30.0f);
    keys_[1] = false;
}

void App::signclick(bool correct) {
    // Test helper: click the nearest on-screen sign that has not been answered, then its answer line.
    if (!sim_->paused()) game_key(SDLK_SPACE, true), game_key(SDLK_SPACE, false);
    const glm::mat4 pv = scene_->proj(800, 600) * scene_->view();
    int best = -1;
    float bestD = 1e9f;
    glm::vec2 at{};
    const int ne = static_cast<int>(std::count_if(bank_.begin(), bank_.end(), [](const Question& q) { return q.category == "Ehliyet"; }));
    for (std::size_t i = 0; i < sim_->map().signs.size(); ++i) {
        const auto& s = sim_->map().signs[i];
        if (std::find(answeredSigns_.begin(), answeredSigns_.end(), ne + s.number) != answeredSigns_.end()) continue;
        const glm::vec4 c = pv * glm::vec4(s.pos[0], s.pos[1] + 0.35f, s.pos[2], 1);
        if (c.w <= 0.5f) continue;
        const glm::vec2 n = glm::vec2(c) / c.w;
        if (std::abs(n.x) > 0.95f || std::abs(n.y) > 0.95f) continue;
        if (c.w < bestD) {
            bestD = c.w;
            best = static_cast<int>(i);
            at = {(n.x + 1) * 400, (1 - n.y) * 300};
        }
    }
    if (best < 0) throw std::runtime_error("no unanswered sign on screen");
    game_click(at, at);
    if (!panel_.open) throw std::runtime_error(std::format("click at {:.0f},{:.0f} did not open a question", at.x, at.y));
    const auto rects = panel_line_rects();
    for (std::size_t i = 0; i < panel_.tags.size(); ++i)
        if ((panel_.tags[i] == 1) == correct) {
            const auto& r = rects[i];
            game_click({r.x + 5, r.y + r.w / 2}, {});
            return;
        }
}

void App::game_draw() {
    using F = TextRenderer::Font;
    if (screen_ == Screen::Loading) {
        compute_viewport(1024, 768);
        menu_draw();
        if (screenTime_ > 0.1 && !scene_) {
            try {
                load_map(loadingMap_);
            } catch (const std::exception& e) {
                log_error("map load: {}", e.what());
                sim_.reset();
                scene_.reset();
                message_box(e.what(), "Hata");
                goto_screen(Screen::Main);
                return;
            }
        }
        if (scene_ && screenTime_ >= loadingUntil_) goto_screen(Screen::Game);
        return;
    }
    // Extend horizontal FOV, keeping the HUD and its picking coordinates at the original vertical scale.
    const int sceneWidth = std::max(vw_, w_);
    r_->set_viewport(0, vy_, sceneWidth, vh_);
    scene_->draw(*sim_, sceneWidth, vh_, arrowSign_, gameTime_ < speechUntil_);
    r_->set_viewport(vx_, vy_, vw_, vh_);
    r_->begin_2d(800, 600);
    const Rules& r = sim_->rules();
    if (reportVisible_) {
        if (const Texture* t = image("maps\\Cerceve.jpg")) r_->quad(0, 0, 800, 600, t);
        text_.draw_lines(reportText_, 30, 25, F::Hud, kRapor, 0, 23, true);
    }
    const int el = static_cast<int>(sim_->time());
    text_.draw_shadowed(std::format("Süre : {:02}:{:02}:{:02}", el / 3600, el / 60 % 60, el % 60), 780, 510, F::Hud, kHud, 1);
    text_.draw_shadowed("Puan : " + std::to_string(r.score()), 780, 535, F::Hud, kHud, 1);
    text_.draw_shadowed(std::to_string(std::lround(sim_->player().body->kmh())) + " km/h", 780, 560, F::Hud, kHud, 1);
    text_.draw_shadowed(exe_->ansi_or(0x52dc20, "Soruları yanıtlamak için [BOŞLUK] tuşuna basın..."), 780, 10, F::Hud, kHud, 1);
    if (r.score() >= required_ && mapIndex_ != 4 && std::fmod(gameTime_, 1.2) < 0.7 && !menuMode_)
        text_.draw_shadowed(exe_->ansi_or(0x52dc5c, "Sonraki bölüme geçmek için [F4] tuşuna basın..."), 780, 30, F::Hud, kHud, 1);
    if (showF3_ && !reportVisible_)
        text_.draw_lines(exe_->ansi_or(0x52dbd4, "F1 - Oyun Kontrolleri\nF2 - Bölüm Hakkında Bilgi\nF3 - Gizle/Göster"), 30, 510, F::Hud, kYellow, 0, 20, true);
    if (showF1_ && !reportVisible_) text_.draw_lines(exe_->ansi_or(exe_va::kF1Help, ""), 30, 30, F::Hud, kYellow, 0, 20, true);
    if (showF2_ && !reportVisible_) {
        const int lim = static_cast<int>(timeLimit_);
        std::string t = exe_->ansi_or(0x52f8c0, "Oyun süresi : ") + std::format("{:02}:{:02}:{:02}", lim / 3600, lim / 60 % 60, lim % 60) + "\n" +
                        exe_->ansi_or(0x52f8fc, "Toplaman gereken puan : ") + std::to_string(required_) + "\n\n";
        for (std::uint32_t va : {0x52f920u, 0x52f960u, 0x52f99cu, 0x52f9d4u}) t += exe_->ansi_or(va, "") + "\n";
        t += "\n" + exe_->ansi_or(0x52fa04, "İyi eğlenceler!...");
        text_.draw_lines(t, 30, 30, F::Hud, kYellow, 0, 20, true);
    }
    if (!reportVisible_) {
        float y = 25;
        for (const auto& m : r.messages()) {
            text_.draw_lines(m.text, 30, y, F::Hud, kRapor, 0, 20, true);
            y += 20 * static_cast<float>(1 + std::count(m.text.begin(), m.text.end(), '\n'));
        }
    }
    if (panel_.open) {
        const auto q = wrap60(panel_.question);
        const auto rects = panel_line_rects();
        float y = rects.empty() ? 300 : rects[0].y - kLine * static_cast<float>(q.size());
        r_->quad(20, y - 6, 600, kLine * static_cast<float>(q.size() + panel_.lines.size()) + 12, nullptr, {0, 0, 0, 0.45f});
        for (const auto& l : q) {
            text_.draw_shadowed(l, 30, y, F::Hud, kHud);
            y += kLine;
        }
        for (std::size_t i = 0; i < rects.size(); ++i) {
            const auto& rc = rects[i];
            const bool hover = mouse_.x >= rc.x && mouse_.x < rc.x + rc.z && mouse_.y >= rc.y && mouse_.y < rc.y + rc.w;
            text_.draw_shadowed(panel_.lines[i], 30, rc.y, F::Hud, hover && panel_.tags[i] ? kYellow : kHud);
        }
    }
    if (started_ && sim_->paused() && !resumeAfterSpeech_ && !panel_.open && !reportVisible_ && !menuMode_)
        text_.draw_shadowed("||", 400, 280, F::Huge, kHud, 2);
    if (keyPanel_ && !reportVisible_) {
        const int T = session_total();
        const std::string t = "Anahtar = " + score_key(T) + "\nToplam Puanın = " + std::to_string(T) +
                              "\n\nTebrikler! Tüm kuralları uygulayıp yeterli\npuanları topladın. Şimdi yukarıda yazan\nanahtar kelimeni not edip \n"
                              "http://turkiye.toyotasa.com.tr/toyotatrafikoyunu.aspx\ninternet adresinde uygun bölüme girip puanını kaydedebilir,\n"
                              "sıralamada üst sıralarda yer alırsan ToyotaSA'dan sürpriz\narmağanlar kazanabilirsin.";
        text_.draw_lines(t, 400, 60, F::Hud, kYellow, 2, 22, true);
    }
    if (cutscene_ && movie_.active) {
        r_->quad(0, 0, 800, 600, nullptr, {0, 0, 0, 1});
        draw_movie(80, 60, 640, 480);
    }
}

}  // namespace tto
