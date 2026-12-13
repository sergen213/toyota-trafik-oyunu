#include "app/scene.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtx/norm.hpp>

#include "core/log.hpp"
#include "formats/smd.hpp"
#include "formats/tds.hpp"

namespace tto {
namespace {

// 3DS/SMD (Z-up) -> GLScene object with Direction (0,1,0): (x, y, z) -> s*(x, z, -y).
glm::mat4 zup_to_yup(float s) {
    glm::mat4 m(0.0f);
    m[0] = glm::vec4(s, 0, 0, 0);   // file x -> world x
    m[1] = glm::vec4(0, 0, -s, 0);  // file y -> world -z
    m[2] = glm::vec4(0, s, 0, 0);   // file z -> world y
    m[3] = glm::vec4(0, 0, 0, 1);
    return m;
}

glm::mat4 basis(glm::vec3 pos, glm::vec3 fwd) {
    fwd = glm::normalize(glm::vec3(fwd.x, 0, fwd.z) + glm::vec3(0, 0, 1e-6f));
    const glm::vec3 up(0, 1, 0);
    const glm::vec3 x = glm::normalize(glm::cross(up, fwd));
    glm::mat4 m(1.0f);
    m[0] = glm::vec4(x, 0);
    m[1] = glm::vec4(up, 0);
    m[2] = glm::vec4(fwd, 0);
    m[3] = glm::vec4(pos, 1);
    return m;
}

Mesh box_mesh(const std::string& tex, glm::vec3 color) {
    Mesh m;
    MeshMaterial mat;
    mat.name = "box";
    mat.texture = tex;
    mat.diffuse = {color.r, color.g, color.b};
    m.materials.push_back(mat);
    MeshObject o;
    o.name = "box";
    MeshGroup g{0, {}};
    const glm::vec3 n[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    for (const auto& N : n) {
        const glm::vec3 u = std::abs(N.y) > 0.5f ? glm::vec3(1, 0, 0) : glm::vec3(0, 1, 0);
        const glm::vec3 v = glm::cross(N, u);
        const glm::vec3 c = N * 0.5f;
        const glm::vec3 q[4] = {c - u * 0.5f - v * 0.5f, c + u * 0.5f - v * 0.5f, c + u * 0.5f + v * 0.5f, c - u * 0.5f + v * 0.5f};
        const float uv[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
        for (int i : {0, 1, 2, 0, 2, 3}) {
            g.indices.push_back(static_cast<std::uint32_t>(o.positions.size()));
            o.positions.push_back({q[i].x, q[i].y, q[i].z});
            o.normals.push_back({N.x, N.y, N.z});
            o.uvs.push_back({uv[i][0], uv[i][1]});
        }
    }
    o.groups.push_back(g);
    m.objects.push_back(o);
    return m;
}

// Front-facing unit quad in the XY plane (normal +Z), UV 0..1.
Mesh plate_mesh() {
    Mesh m;
    MeshMaterial mat;
    mat.name = "plate";
    mat.diffuse = {1, 1, 1};
    m.materials.push_back(mat);
    MeshObject o;
    MeshGroup g{0, {}};
    const glm::vec3 q[4] = {{-0.5f, -0.5f, 0}, {0.5f, -0.5f, 0}, {0.5f, 0.5f, 0}, {-0.5f, 0.5f, 0}};
    const float uv[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    for (int i : {0, 1, 2, 0, 2, 3}) {
        g.indices.push_back(static_cast<std::uint32_t>(o.positions.size()));
        o.positions.push_back({q[i].x, q[i].y, q[i].z});
        o.normals.push_back({0, 0, 1});
        o.uvs.push_back({uv[i][0], uv[i][1]});
    }
    o.groups.push_back(g);
    m.objects.push_back(o);
    return m;
}

glm::vec3 v(const V3& a) { return {a[0], a[1], a[2]}; }

glm::mat4 map_transform(const MapMesh& mesh) {
    return {glm::vec4(v(mesh.x), 0), glm::vec4(v(mesh.y), 0), glm::vec4(v(mesh.z), 0), glm::vec4(v(mesh.origin), 1)};
}

// Direction = +Y, Up = +X (cabin and driver), rather than Up = -Z (exterior).
glm::mat4 cabin_basis(glm::vec3 scale) {
    return {{0, 0, scale.x, 0}, {scale.y, 0, 0, 0}, {0, scale.z, 0, 0}, {0, 0, 0, 1}};
}

// Never sweep a recycled actor or a reset through the scene. Two metres per
// 60 Hz tick is well above road speed, even with the original time scaling.
bool discontinuity(glm::vec3 a, glm::vec3 b) { return glm::distance2(a, b) > 4.0f; }

}  // namespace

Scene::Scene(Renderer& r, const GameFs& fs, const VddNode& cfg)
    : r_(r), fs_(fs), cfg_(cfg), logo_(cfg.number("Logo").value_or(1) != 0 && to_lower_ascii(cfg.text("Logo", "True")) != "false") {
    const auto none = [](const std::string&) { return std::optional<std::filesystem::path>{}; };
    signPlate_ = r_.upload(plate_mesh(), glm::mat4(1), none);
    pole_ = r_.upload(box_mesh("", {0.55f, 0.55f, 0.58f}), glm::mat4(1), none);
    litterBox_ = r_.upload(box_mesh("", {0.35f, 0.3f, 0.2f}), glm::mat4(1), none);
    arrow_ = r_.upload(box_mesh("", {1, 0, 0}), glm::mat4(1), none);
    beacon_ = r_.upload(box_mesh("", {1, 1, 1}), glm::mat4(1), none);
    // Lamba.3DS is a flat lens exported at z=20, not at its local origin.
    const auto lens = read_mesh("Bolumler\\Diger\\lamba.3ds", nullptr);
    const auto lensScale = glm::scale(glm::mat4(1), glm::vec3(0.022f));
    lamp_ = r_.upload(lens, glm::translate(lensScale, {0, 0, -20}), none);
    static const char* faces[6] = {"dogu", "bati", "ust", "alt", "guney", "kuzey"};
    for (int i = 0; i < 6; ++i)
        if (auto p = fs_.find(std::string("Bolumler\\Diger\\GokYuzu\\") + faces[i] + ".jpg")) sky_[static_cast<std::size_t>(i)] = r_.texture(*p);
}

Scene::~Scene() {
    auto kill = [&](GpuMesh& m) {
        if (m.handle) r_.destroy(m);
    };
    for (auto& p : people_) kill(p);
    for (auto& [n, m] : driver_) kill(m);
    for (auto& [m, t] : scenery_) kill(m);
    for (auto& w : wheels_) kill(w);
    for (auto* m : {&lamp_, &signPlate_, &pole_, &litterBox_, &arrow_, &beacon_, &billboardFrame_, &train_, &boom_, &post_,
                    &durSign_, &dashboard_, &seat_, &bikeWheel_, &bikeFork_})
        kill(*m);
    for (auto& c : cars_) {
        kill(c.body);
        for (auto* o : {&c.brakeR, &c.brakeL, &c.signalR, &c.signalL})
            if (*o) kill(**o);
    }
}

std::optional<std::filesystem::path> Scene::resolve(const std::string& tex, const std::vector<std::string>& dirs) const {
    for (const auto& d : dirs)
        if (auto p = fs_.find(d + "\\" + tex)) return p;
    return std::nullopt;
}

Mesh Scene::read_mesh(const std::string& winPath0, std::vector<std::string>* dirs) {
    // Map builders use paths relative to the game dir or, for maps 2-4, to Bolumler\IlkHarita
    // (GLScene media search path); a leading backslash is ignored.
    std::string winPath = winPath0;
    while (!winPath.empty() && (winPath[0] == '\\' || winPath[0] == '/')) winPath.erase(0, 1);
    if (!fs_.find(winPath))
        for (const char* base : {"Bolumler\\IlkHarita\\", "Bolumler\\Diger\\"})
            if (fs_.find(base + winPath)) {
                winPath = base + winPath;
                break;
            }
    const auto path = fs_.need(winPath);
    const auto slash = winPath.find_last_of("\\/");
    if (dirs && slash != std::string::npos) dirs->push_back(winPath.substr(0, slash));
    if (to_lower_ascii(path.extension().string()) == ".smd") return parse_smd(read_text(path)).mesh;
    return load_3ds(read_file(path));
}

GpuMesh Scene::load_mesh(const std::string& winPath, const glm::mat4& bake, const std::vector<std::string>& dirs, bool scenery) {
    auto dirsAll = dirs;
    const Mesh mesh = read_mesh(winPath, &dirsAll);
    if (scenery) fit_signals(mesh, bake);
    return r_.upload(mesh, bake, [&](const std::string& t) { return resolve(t, dirsAll); });
}

void Scene::load_collision(Physics& physics) {
    if (!map_) throw std::logic_error("load_map must precede load_collision");
    for (const auto& me : map_->meshes) {
        if (me.relative || me.cls != "TGLOXStaMesh") continue;
        const Mesh mesh = read_mesh(me.file, nullptr);
        const auto world = map_transform(me);
        std::size_t count = 0;
        for (const auto& obj : mesh.objects) count += obj.positions.size();
        if (count > static_cast<std::size_t>(std::numeric_limits<int>::max()))
            throw std::runtime_error("collision mesh too large: " + me.file);
        std::vector<glm::vec3> vertices;
        std::vector<int> indices;
        vertices.reserve(count);
        indices.reserve(count);
        for (const auto& obj : mesh.objects) {
            const int base = static_cast<int>(vertices.size());
            for (const auto& p : obj.positions) vertices.emplace_back(world * glm::vec4(v(p), 1));
            for (const auto& group : obj.groups)
                for (const auto idx : group.indices) indices.push_back(base + static_cast<int>(idx));
        }
        if (indices.empty()) throw std::runtime_error("empty collision mesh: " + me.file);
        physics.add_static_trimesh(std::move(vertices), std::move(indices));
    }
}

// Fork the visual RNG so tree density cannot change the traffic seed.
void Scene::load_trees(std::mt19937 rng) {
    std::array<const Texture*, 4> textures{};
    for (std::size_t i = 0; i < textures.size(); ++i) {
        const auto name = "Bolumler\\Diger\\Agac" + std::to_string(i + 1) + ".bmp";
        const auto path = fs_.find(name);
        if (!path) continue;
        textures[i] = r_.art_texture(name, 256, 256);
        if (textures[i]) continue;
        Image img = load_image(*path);
        key_bottom_left(img);
        textures[i] = r_.texture_image("tree:" + path->string(), img);
    }
    auto random = [&](int n) { return std::uniform_int_distribution<int>(0, n - 1)(rng); };
    auto plant = [&](glm::vec3 pos, float ground) {
        // MLAgaclar tags at 0x50746a; square BMPs, width and Y at 0x50869f.
        constexpr int tags[] = {28, 22, 27, 25};
        const auto i = static_cast<std::size_t>(random(4));
        const float size = static_cast<float>(tags[i] + random(6) - 3) / 10;
        pos.y += ground + size * 0.5f;
        if (textures[i]) trees_.push_back({pos, size, textures[i]});
    };
    const auto node = [&](int i) { return v(map_->nodes.at(static_cast<std::size_t>(i)).pos); };
    if (map_->index == 5) {
        // 0x529781: a pair at the midpoint of a short link, nine pairs on a long one.
        for (const auto& road : map_->roads) {
            const auto a = node(road.a), b = node(road.b);
            const auto offset = glm::normalize(glm::cross(b - a, glm::vec3(0, 1, 0))) * 4.f;
            const int parts = road.len < 30 ? 2 : 10;
            for (int j = 1; j < parts; ++j) {
                const auto point = glm::mix(a, b, static_cast<float>(j) / static_cast<float>(parts));
                plant(point + offset, -0.2f);
                plant(point - offset, -0.2f);
            }
        }
    } else {
        // 0x505558..0x5059ab, 0x508780/800: block and outer sidewalks, measured from end B.
        for (const auto& walk : map_->walks) {
            if (walk.crossing || walk.len <= 30) continue;
            const auto a = node(walk.a), b = node(walk.b);
            for (int i = 1; i <= 4; ++i) {
                if (random(100) <= 24) continue;
                const float dist = walk.len / static_cast<float>(i) + static_cast<float>(random(5));
                plant(glm::mix(b, a, std::clamp(dist, 3.f, walk.len - 3) / walk.len), 0.2f);
            }
        }
    }
}

// The map's control points differ from the actual faces by several centimetres.
// Fit once before discarding the scenery vertices. Use the frontmost skin.
void Scene::fit_signals(const Mesh& mesh, const glm::mat4& world) {
    const int pole = mesh.material_index("DIREK");
    if (pole < 0) return;
    for (const auto& obj : mesh.objects) {
        for (const auto& group : obj.groups) {
            if (group.material != pole) continue;
            auto point = [&](std::size_t i) {
                return glm::vec3(world * glm::vec4(v(obj.positions[group.indices[i]]), 1));
            };
            for (std::size_t i = 0; i + 2 < group.indices.size(); i += 3) {
                const auto a = point(i), b = point(i + 1), c = point(i + 2);
                const auto lo = glm::min(a, glm::min(b, c)), hi = glm::max(a, glm::max(b, c));
                const auto span = hi - lo;
                const bool crossing = span.y < 0.75f;
                if (std::abs(span.y - (crossing ? 0.629f : 0.902f)) > 0.01f ||
                    std::abs(std::max(span.x, span.z) - (crossing ? 0.274f : 0.345f)) > 0.01f) continue;
                const auto centre = (lo + hi) * 0.5f;
                for (auto& signal : signals_) {
                    const glm::vec3 forward = signal.face[2];
                    if (signal.crossing != crossing || std::abs(glm::dot(span, forward)) > 0.01f) continue;
                    const auto delta = centre - glm::vec3(signal.face[3]);
                    if (glm::dot(delta, delta) > 0.1f * 0.1f || (signal.mounted && glm::dot(delta, forward) <= 0)) continue;
                    signal.face[3] = glm::vec4(centre, 1);
                    signal.mounted = true;
                }
            }
        }
    }
}

void Scene::load_map(const MapData& m, std::mt19937& rng) {
    map_ = &m;
    signals_.reserve(m.lights.size());
    for (const auto& light : m.lights)
        signals_.push_back({basis(v(light.pos), v(light.facing)), light.dist == 8.f});
    std::vector<std::string> dirs;
    if (logo_) dirs.push_back("Bolumler\\maps\\Logo");
    dirs.insert(dirs.end(), {"Bolumler\\maps", "Bolumler\\Diger", m.sehirDir, "Bolumler\\Diger\\TIsaret", "Insanlar", "Arabalar"});
    for (const auto& me : m.meshes) {
        if (me.relative || me.cls != "TGLFreeForm") continue;  // TGLOXStaMesh is collision only
        if (to_lower_ascii(me.file).find("dingding") != std::string::npos) continue;  // drawn by the level crossings
        try {
            scenery_.push_back({load_mesh(me.file, map_transform(me), dirs, true), glm::mat4(1)});
        } catch (const std::exception& e) {
            log_warn("scenery {}: {}", me.file, e.what());
        }
    }
    for (const auto& s : m.signs) sign_texture(s.number);
    if (m.index >= 2) load_trees(rng);
    // Billboards (0x509388, MAPS.md §Billboards): billboard.smd frame at scale 0.01 and a
    // 4.88 x 3.07 x 0.3 panel at local y 1.38 showing half of an ad texture that scrolls.
    if (!m.billboards.empty()) {
        try {
            billboardFrame_ = load_mesh("Bolumler\\Diger\\billboard.smd", zup_to_yup(0.01f), {"Bolumler\\Diger"});
        } catch (const std::exception& e) {
            log_warn("billboard: {}", e.what());
        }
        static const char* ads[] = {"Bolumler\\Diger\\01_02.jpg", "Bolumler\\Diger\\03_04.jpg"};
        for (std::size_t i = 0; i < billboardTex_.size(); ++i) {
            if (auto p = fs_.find(ads[i])) {
                billboardTex_[i] = r_.art_texture(ads[i], 512, 512);
                if (!billboardTex_[i]) billboardTex_[i] = r_.texture(*p);
            }
        }
        for (const auto& [pos, facing] : m.billboards) {
            Billboard b;
            const glm::vec3 base = v(pos) - glm::vec3(0, 2.5f, 0);
            // Frame bbox centre in x is ~1.13 m (file -143..369 cm): centre the panel on it [G].
            b.frame = basis(base, v(facing)) * glm::translate(glm::mat4(1), {-1.13f, 0, 0});
            b.panel = basis(base, v(facing)) * glm::translate(glm::mat4(1), {0, 2.5f + 1.38f, 0.16f}) * glm::scale(glm::mat4(1), {4.88f, 3.07f, 1});
            b.tex = std::uniform_int_distribution<int>(0, 1)(rng);  // Random(2)+1, 0x509529
            billboards_.push_back(b);
        }
    }
    // Map 3: train (Arabalar\tren.smd, scale 0.01) and the level-crossing models (TDingDing).
    if (m.index == 3) {
        try {
            const SmdModel t = parse_smd(read_text(fs_.need("Arabalar\\tren.smd")));
            glm::vec3 mn(1e9f), mx(-1e9f);
            for (const auto& o : t.mesh.objects)
                for (const auto& p : o.positions) {
                    const glm::vec3 w = glm::vec3(zup_to_yup(0.01f) * glm::vec4(p[0], p[1], p[2], 1));
                    mn = glm::min(mn, w);
                    mx = glm::max(mx, w);
                }
            // Centre the 55 m train on its bounding box, wheels on the dummy (y 1.15 is the dummy height).
            const glm::mat4 bake = glm::translate(glm::mat4(1), {-(mn.x + mx.x) / 2, -mn.y - 1.15f, -(mn.z + mx.z) / 2}) * zup_to_yup(0.01f);
            train_ = r_.upload(t.mesh, bake, [&](const std::string& tx) { return resolve(tx, {"Arabalar", "Bolumler\\maps"}); });
            boom_ = load_mesh("Bolumler\\Diger\\DingDing.3ds", zup_to_yup(0.01f), {"Bolumler\\Diger\\TIsaret", "Bolumler\\Diger"});
            post_ = load_mesh("Bolumler\\Diger\\DingDing2.3ds", zup_to_yup(0.01f), {"Bolumler\\Diger", "Bolumler\\Diger\\TIsaret"});
            if (auto p = fs_.find("Bolumler\\Diger\\DingDing2.jpg"))
                for (auto& draw : post_.draws) draw.tex = r_.texture(*p);
        } catch (const std::exception& e) {
            log_warn("train/level crossing: {}", e.what());
        }
    }
}

const Texture* Scene::sign_texture(int n) {
    if (auto it = signTex_.find(n); it != signTex_.end()) return it->second;
    const Texture* t = nullptr;
    if (auto p = fs_.find("Bolumler\\Diger\\TIsaret\\Levha" + std::to_string(n) + ".jpg")) t = r_.texture(*p);
    signTex_[n] = t;
    return t;
}

std::vector<CarParams> Scene::car_params() const {
    std::vector<CarParams> out(16);
    for (int i = 0; i < 16; ++i) {
        const std::string k = std::string("Arabalar-") + kVehicleTypes[i].key + "-";
        CarParams& p = out[static_cast<std::size_t>(i)];
        p.radius = static_cast<float>(cfg_.number(k + "Radius").value_or(0.25));
        p.wheelA = {static_cast<float>(cfg_.number(k + "WheelPosA_X").value_or(0.1)),
                    static_cast<float>(cfg_.number(k + "WheelPosA_Y").value_or(-0.05)),
                    static_cast<float>(cfg_.number(k + "WheelPosA_Z").value_or(-0.4))};
        p.wheelC = {static_cast<float>(cfg_.number(k + "WheelPosC_X").value_or(0.1)),
                    static_cast<float>(cfg_.number(k + "WheelPosC_Y").value_or(-0.05)),
                    static_cast<float>(cfg_.number(k + "WheelPosC_Z").value_or(0.5))};
        if (i == 15) {  // Boy/En/Yukseklik are read only for CiftTeker (0x53ea52)
            p.length = static_cast<float>(cfg_.number(k + "Boy").value_or(2.8));
            p.width = static_cast<float>(cfg_.number(k + "En").value_or(0.95));
            p.height = static_cast<float>(cfg_.number(k + "Yukseklik").value_or(0.7));
        }
        p.frontTraction = i == 14;
    }
    return out;
}

namespace {
glm::vec3 parse_rgb(const std::string& e) {
    glm::vec3 c(1);
    std::size_t p = 0;
    for (int k = 0; k < 3; ++k) {
        const std::size_t q = e.find(';', p);
        try {
            c[k] = std::stof(e.substr(p, q - p));
        } catch (...) {
        }
        p = q == std::string::npos ? q : q + 1;
        if (p == std::string::npos) break;
    }
    // Renkler values are stored in a dark 0..0.42 range; GLScene applies them as
    // diffuse under strong default lighting, so they are scaled for this shader.
    const float mx = std::max({c.r, c.g, c.b});
    return mx > 0 && mx < 0.5f ? c * (1.0f / 0.45f) : c;
}
}  // namespace

std::vector<glm::vec3> Scene::car_colors(std::mt19937& rng) const {
    std::vector<glm::vec3> out(16, glm::vec3(1));
    for (int i = 0; i < 16; ++i) {
        const VddNode* list = cfg_.at(std::string("Arabalar-") + kVehicleTypes[i].key + "-Renkler");
        if (!list || list->children.empty()) continue;
        out[static_cast<std::size_t>(i)] = parse_rgb(list->children[std::uniform_int_distribution<std::size_t>(0, list->children.size() - 1)(rng)].value);
    }
    return out;
}

std::vector<std::vector<glm::vec3>> Scene::people_colors() const {
    std::vector<std::vector<glm::vec3>> out(3);
    for (int t = 0; t < 3; ++t)
        if (const VddNode* list = cfg_.at("Insanlar-" + std::to_string(t + 1) + "-Renkler"))
            for (const auto& e : list->children) out[static_cast<std::size_t>(t)].push_back(parse_rgb(e.value));
    return out;
}

void Scene::load_cars(std::mt19937& rng) {
    lodDistance_ = static_cast<float>(cfg_.number("Ayarlar-KapUzaklik").value_or(15));
    const std::string logos = logo_ ? "Arabalar\\Logo" : "Arabalar\\Normal";
    for (int i = 0; i < 6; ++i) {
        const std::string f = "Arabalar\\Teker\\Teker" + std::to_string(i + 1) + ".3ds";
        if (!fs_.find(f)) continue;
        try {
            // Hub centred on the axle (the cylinder spans file x -34..-11, axis along x): the original's freeform sits
            // flush in the arches like this (Wine reference), not offset by the raw file coordinates.
            const glm::mat4 bake = glm::translate(glm::mat4(1), {0.2275f, 0, 0}) * zup_to_yup(0.01f);
            wheels_[static_cast<std::size_t>(i)] = load_mesh(f, bake, {"Arabalar\\Teker"});
        } catch (const std::exception& e) {
            log_warn("wheel {}: {}", f, e.what());
        }
    }
    for (int i = 0; i < 16; ++i) {
        const std::string key = kVehicleTypes[i].key;
        auto dirP = fs_.find(std::string("Arabalar\\") + key);
        if (!dirP) continue;
        const std::string folder = dirP->filename().string();
        const std::string base = "Arabalar\\" + folder;
        const bool bike = i == 15;
        CarModel& cm = cars_[static_cast<std::size_t>(i)];
        cm.scale = i == 14 ? 0.008f : 0.007f;
        const std::string k = std::string("Arabalar-") + key + "-";
        cm.bodyY = static_cast<float>(cfg_.number(k + "BodyPosY").value_or(-0.5));
        cm.wheelScale = 0.025f * static_cast<float>(cfg_.number(k + "Radius").value_or(0.25));
        if (!bike) cm.wheel = std::uniform_int_distribution<int>(0, 5)(rng);
        auto num = [&](const std::string& s) { return static_cast<float>(cfg_.number(k + s).value_or(0.1)); };
        cm.kfar = {num("kfarx"), num("kfary"), num("kfarz")};
        cm.k1far = {num("k1farx"), num("k1fary"), num("k1farz")};
        cm.sfar = {num("sfarx"), num("sfary"), num("sfarz")};
        cm.s1far = {num("s1farx"), num("s1fary"), num("s1farz")};
        const std::vector<std::string> dirs = {base + "\\Kaliteli", base, "Arabalar\\Teker", "Arabalar\\Sinyaller",
                                               logos + "\\K", "Arabalar", "Bolumler\\Diger"};
        try {
            if (bike) {
                // CiftTeker uses three 3DS parts, not a body SMD (0x53fe88).
                const auto flipped = glm::rotate(glm::mat4(1), glm::pi<float>(), {0, 1, 0}) * zup_to_yup(cm.scale);
                cm.bodyY = -0.15f;
                cm.body = load_mesh(base + "\\Motor_asil.3ds", flipped, dirs);
                bikeFork_ = load_mesh(base + "\\motor_on.3ds", flipped, dirs);
                Mesh wheel = read_mesh(base + "\\motor_teker.3ds", nullptr);
                glm::vec3 lo(1e9f), hi(-1e9f);
                for (const auto& obj : wheel.objects)
                    for (const auto& pt : obj.positions) lo = glm::min(lo, v(pt)), hi = glm::max(hi, v(pt));
                // Centre the off-origin cylinder on the physical axle before applying spin.
                bikeWheel_ = r_.upload(wheel, glm::translate(glm::scale(glm::mat4(1), glm::vec3(cm.scale)), -(lo + hi) * 0.5f),
                                       [&](const std::string& t) { return resolve(t, dirs); });
            } else {
                cm.body = load_mesh(base + "\\" + folder + ".smd", zup_to_yup(cm.scale), dirs);
            }
            cm.loaded = cm.body.handle != 0;
            const std::vector<std::string> farDirs{base + "\\Normal", logos + "\\N"};
            for (std::size_t j = 0; j < cm.body.draws.size(); ++j) {
                const auto& draw = cm.body.draws[j];
                if (draw.tex)
                    if (auto path = resolve(draw.texName, farDirs)) cm.otherLod.emplace_back(j, r_.texture(*path));
                if (i >= 4) continue;
                // 0x53dc38 / 0x540e3c: the four Toyotas switch materials, not overlay meshes.
                const auto& name = draw.texName;
                if (name.starts_with("lamba_kirmizi")) cm.lamps.emplace_back(j, CarModel::Brake);
                if (name.starts_with("lamba_beyaz")) cm.lamps.emplace_back(j, CarModel::Reverse);
                if (name == "lamba_sari.jpg") cm.lamps.emplace_back(j, CarModel::Right);
                if (name == "lamba_sari_sol.jpg") cm.lamps.emplace_back(j, CarModel::Left);
            }
            if (i >= 4) {
                auto lamp = [&](const char* f, const char* texture) -> std::optional<GpuMesh> {
                    if (!fs_.find(base + "\\" + f)) return std::nullopt;
                    Mesh mesh = read_mesh(base + "\\" + f, nullptr);
                    for (auto& mat : mesh.materials) mat.texture = texture;
                    return r_.upload(mesh, zup_to_yup(cm.scale), [&](const std::string& t) { return resolve(t, dirs); });
                };
                cm.brakeR = lamp("kirmizi_sag.3DS", "kirmizi.jpg");
                cm.brakeL = lamp("kirmizi_sol.3DS", "kirmizi.jpg");
                cm.signalR = lamp("sari_sag.3DS", "sari.jpg");
                cm.signalL = lamp("sari_sol.3DS", "sari.jpg");
            }
            if (i == 13 && fs_.find(base + "\\Dur.3DS")) {
                // 0x53ef9b..0x53f1fa: red plate and transparent lettering, pitched 15 degrees.
                Mesh plate = read_mesh(base + "\\Dur.3ds", nullptr);
                Image img = load_image(fs_.need(base + "\\Dur.bmp"));
                key_bottom_left(img);
                durLetters_ = r_.texture_image("bus:dur", img);
                const auto orient = glm::rotate(glm::mat4(1), glm::radians(-15.f), {1, 0, 0}) *
                                    glm::rotate(glm::mat4(1), glm::pi<float>(), {0, 1, 0}) * zup_to_yup(0.01f);
                // Lettering is a separate colour-keyed pass. The backing plate is solid.
                for (auto& material : plate.materials) material.texture.clear();
                durSign_ = r_.upload(plate, orient, [](const std::string&) { return std::optional<std::filesystem::path>{}; });
                for (auto& draw : durSign_.draws) draw.color = glm::vec3(1);
            }
        } catch (const std::exception& e) {
            log_warn("car {}: {}", key, e.what());
        }
    }
    // 0x53f491..0x53f5e2. Flatten X in the dashboard vertices, not in the
    // normal matrix (a zero scale there makes its inverse singular).
    if (fs_.find("Bolumler\\Diger\\araba.3ds")) {
        Mesh dash = read_mesh("Bolumler\\Diger\\araba.3ds", nullptr);
        for (auto& obj : dash.objects)
            for (auto& pt : obj.positions) pt[0] = 0;
        dashboard_ = r_.upload(dash, cabin_basis({1, 0.013f, 0.013f}),
                               [&](const std::string& t) { return resolve(t, {"Bolumler\\Diger"}); });
    }
    if (fs_.find("Bolumler\\Diger\\koltuk.3ds"))
        seat_ = load_mesh("Bolumler\\Diger\\koltuk.3ds", cabin_basis({1, 0.014f, 0.009f}), {"Bolumler\\Diger"});
    // Yaris driver (WORLD.md §4): ref.smd posed by the steering animations, scale 0.01.
    if (fs_.find("Bolumler\\Diger\\Anim\\ref.smd")) {
        try {
            const SmdModel ref = parse_smd(read_text(fs_.need("Bolumler\\Diger\\Anim\\ref.smd")));
            const auto res = [&](const std::string& t) { return resolve(t, {"Bolumler\\Diger\\Anim", "Arabalar"}); };
            for (const char* a : {"surus", "konus", "kafa_geri_bak", "kafa_ileri_bak", "radyo",
                                  "sag_03", "sag_06", "sag_09", "sag_12", "sag_15", "sola_03", "sola_06", "sola_09", "sola_12", "sola_15"}) {
                const auto p = fs_.find(std::string("Bolumler\\Diger\\Anim\\") + a + ".smd");
                if (!p) continue;
                const SmdModel an = parse_smd(read_text(*p));
                std::vector<Mesh> frames;
                for (std::size_t f = 0; f < std::max<std::size_t>(an.frames.size(), 1); ++f) frames.push_back(smd_pose(ref, an, f));
                driver_[a] = r_.upload_frames(frames, cabin_basis(glm::vec3(0.01f)), res);
            }
        } catch (const std::exception& e) {
            log_warn("driver: {}", e.what());
        }
    }
}

void Scene::load_people() {
    static const char* pre[3] = {"a", "k", "ak"};
    static const char* cloth[3] = {"ceket.jpg", "gomlek.jpg", "kazak.jpg"};  // tinted per type (0x5467af) [L]
    std::optional<SmdModel> walk[2];
    for (int k = 0; k < 2; ++k)
        if (auto p = fs_.find(k ? "Insanlar\\yuruk.smd" : "Insanlar\\yuru.smd")) {
            try {
                walk[k] = parse_smd(read_text(*p));
            } catch (const std::exception& e) {
                log_warn("walk animation: {}", e.what());
            }
        }
    for (int i = 0; i < 15; ++i) {
        const std::string f = std::string("Insanlar\\") + pre[i / 5] + std::to_string(i % 5 + 1) + ".smd";
        if (!fs_.find(f)) continue;
        try {
            const SmdModel sm = parse_smd(read_text(fs_.need(f)));
            // Scale the reference pose to 1.75 m tall, feet on the ground (Z-up file -> Y-up world).
            float zmin = 1e9f, zmax = -1e9f;
            for (const auto& o : sm.mesh.objects)
                for (const auto& v : o.positions) zmin = std::min(zmin, v[2]), zmax = std::max(zmax, v[2]);
            const float sc = zmax > zmin ? 1.75f / (zmax - zmin) : 0.01f;
            const glm::mat4 bake = glm::translate(glm::mat4(1), {0, -zmin * sc, 0}) * zup_to_yup(sc);
            // Walk cycle: types 1 and 3 use yuru.smd, type 2 yuruk.smd (0x546963).
            const auto& anim = walk[i / 5 == 1 ? 1 : 0];
            std::vector<Mesh> frames;
            if (anim)
                for (std::size_t fr = 0; fr < anim->frames.size(); ++fr) frames.push_back(smd_pose(sm, *anim, fr));
            if (frames.empty()) frames.push_back(sm.mesh);
            GpuMesh g = r_.upload_frames(frames, bake, [&](const std::string& t) { return resolve(t, {"Insanlar", "Arabalar"}); });
            for (auto& d : g.draws)
                if (d.texName == cloth[i / 5]) d.tintable = true;
            people_[static_cast<std::size_t>(i)] = std::move(g);
        } catch (const std::exception& e) {
            log_warn("pedestrian {}: {}", f, e.what());
        }
    }
}

void Scene::cycle_camera(bool next) {
    // 0x532470 / 0x532394 cycle orders (Yaris: 3 is the interior view).
    static const int fwd[] = {1, 2, 3, 4, 5, 7, 8, 10};
    constexpr int n = static_cast<int>(std::size(fwd));
    int i = 0;
    while (i < n && fwd[i] != camMode_) ++i;
    do {
        i = next ? (i + 1) % n : (i + n - 1) % n;
    } while (fwd[i] == 3 && camera_.type && camera_.type != kPlayerType);
    camMode_ = fwd[i];
}

glm::mat4 Scene::proj(int w, int h) const {
    // GLScene 0x487281..0x48749d: preserve the 800x600 framing at reference 96 DPI.
    const int mode = camera_.mode ? camera_.mode : camMode_;
    const float focal = mode <= 3 ? 100.f : mode == 5 ? 105.f : 90.f;
    const float pixels = focal * 96.f / 25.4f;
    const float nearPlane = 2 * pixels / 800 * (mode == 3 ? 0.4f : 1.f);
    const float aspect = static_cast<float>(std::max(w, 1)) / static_cast<float>(std::max(h, 1));
    const float halfHeight = std::max(150.f, 200.f / aspect);
    return glm::perspective(2 * std::atan(halfHeight / pixels), aspect, nearPlane, nearPlane + 1000.f);
}

void Scene::CarPose::capture(const Car& car) {
    active = car.active && car.body;
    if (!active) return;
    pos = car.body->position();
    rotation = car.body->rotation();
    const auto inverse = glm::conjugate(rotation);
    for (int i = 0; i < 4; ++i) {
        const auto world = glm::vec3(car.body->wheel_transform(i)[3]);
        wheels[static_cast<std::size_t>(i)] = {inverse * (world - pos), car.body->wheel_angles(i)};
    }
}

float Scene::CarPose::blend_from(const CarPose& old, float alpha) const {
    return old.active && !discontinuity(old.pos, pos) ? alpha : 1.f;
}

void Scene::capture_cars(Sim& sim) {
    for (const auto& car : sim.cars()) poses_[current_][static_cast<std::size_t>(car.type - 1)].capture(car);
    posesReady_ = true;
}

void Scene::snapshot(Sim& sim) {
    // Capture each completed state only once, even across catch-up and redraws.
    if (!posesReady_) capture_cars(sim);
    current_ ^= 1;
    posesReady_ = false;
    previousCamera_ = camera_;
    previousWall_ = sim.wall();
    previousPeds_.clear();
    for (const auto& p : sim.pedestrians()) previousPeds_.push_back({p.pos, p.active ? p.model : -1});
    previousBooms_.clear();
    for (const auto& crossing : sim.crossings()) previousBooms_.push_back(crossing.boom);
    previousTrain_.reset();
    if (sim.train().running) previousTrain_ = sim.train_pos();
}

void Scene::interpolate(float alpha) {
    // Mode switches, takeovers, roadside cuts and resets start at the new pose.
    const bool cut = !previousCamera_.mode || previousCamera_.mode != camera_.mode || previousCamera_.type != camera_.type ||
                     (camera_.mode == 10 && previousCamera_.road != camera_.road);
    alpha_ = cut ? 1.f : std::clamp(alpha, 0.f, 1.f);
    camPos_ = glm::mix(previousCamera_.eye, camera_.eye, alpha_);
    const auto rotation = glm::slerp(previousCamera_.rotation, camera_.rotation, alpha_);
    view_ = glm::translate(glm::mat4_cast(rotation), -camPos_);
}

glm::vec3 Scene::pedestrian_pos(const Pedestrian& p, std::size_t i) const {
    if (alpha_ == 1 || i >= previousPeds_.size()) return p.pos;
    const auto& old = previousPeds_[i];
    return old.model == p.model && !discontinuity(old.pos, p.pos) ? glm::mix(old.pos, p.pos, alpha_) : p.pos;
}

void Scene::update(double dt) {
    time_ += dt;
    // Billboard scroll (0x5095b8): offset.y += dt/6 until the next half is shown, then hold 3 s.
    for (auto& b : billboards_) {
        if (b.hold > 0) {
            b.hold -= static_cast<float>(dt);
            continue;
        }
        const int before = static_cast<int>(std::trunc(b.offset * 2 + 1));
        b.offset += static_cast<float>(dt) / 6;
        if (static_cast<int>(std::trunc(b.offset * 2 + 1)) != before) {
            b.offset = static_cast<float>(before) / 2.0f;
            b.hold = 3.0f;
        }
        if (b.offset >= 1) b.offset -= 1;
    }
}

void Scene::update_camera(Sim& sim, double) {
    const Car& p = sim.player();
    const auto index = static_cast<std::size_t>(p.type - 1);
    const auto& old = poses_[current_ ^ 1][index];
    const glm::mat4 T = p.body->transform();
    const glm::vec3 pos(T[3]);
    const bool reset = camera_.type != p.type || !old.active || discontinuity(old.pos, pos);
    if (reset) previousCamera_.mode = 0;
    if (sim.paused() && !reset) {
        camMode_ = camera_.mode;
        camPos_ = camera_.eye;
        return;
    }
    if (camMode_ == 3 && p.type != kPlayerType) camMode_ = 1;
    auto local = [&](glm::vec3 l) { return glm::vec3(T * glm::vec4(l, 1)); };
    glm::vec3 eye, at = pos, up(T[1]);
    switch (camMode_) {
        case 1: {  // 0x531d64: six fixed-tick corrections of the world-space chase dummy.
            if (reset || camera_.mode != 1) chase_ = local({0, 0, -5});
            up = {0, 1, 0};
            for (int i = 0; i < 6; ++i) {
                const auto delta = pos - chase_;
                const float distance = glm::length(delta);
                chase_.y = 2 - distance / 6;
                if (distance > 6) chase_ += delta * ((distance - 6) / distance);
            }
            const auto forward = pos - chase_;
            const auto side = glm::cross(up, forward);
            if (glm::length2(side) > 1e-8f) up = glm::normalize(glm::cross(forward, side));
            eye = chase_ + up;
            break;
        }
        case 3: eye = local({0, 0.26f, -0.81f}); at = eye + glm::vec3(T[2]); break;
        case 4: eye = local({p.body->params().width / 2 + 1, -0.15f, -0.8f}); at = local({0, 0, 4}); break;
        case 5: eye = local({0, 1, 5}); break;
        case 6: eye = local({-1, 100, -15}); break;
        case 7: eye = {pos.x, 75, pos.z}; up = {0, 0, -1}; break;
        case 8: {  // 0x531f6c, TMotorlu VMT+0x4c = chassis length.
            const float angle = static_cast<float>(sim.wall() / 10);
            const float length = p.body->params().length;
            eye = local({std::sin(angle) * length, 1.5f, std::cos(angle) * length * 2});
            break;
        }
        case 10: {  // 0x531e10: halfway between the road endpoints, world Y=4.
            if (p.from < 0 || p.to < 0) {
                eye = local({0, 1, -5});
                break;
            }
            const auto& nodes = sim.map().nodes;
            eye = (v(nodes.at(static_cast<std::size_t>(p.from)).pos) + v(nodes.at(static_cast<std::size_t>(p.to)).pos)) * 0.5f;
            eye.y = 4;
            up = {0, 1, 0};
            break;
        }
        default: eye = local({0, 1, -5}); break;
    }
    if ((camMode_ == 1 || camMode_ == 2) && p.road >= 0) {
        // 0x5389ac walks back in travel order. 0x531093 clears the lift before each approach step.
        const Car* behind = nullptr;
        const float remaining = sim.remaining(p);
        float gap = 12;
        for (const auto& car : sim.cars()) {
            if (!car.active || car.player || car.road != p.road || car.to != p.to) continue;
            const float d = sim.remaining(car) - remaining;
            if (d >= 0 && d <= gap) gap = d, behind = &car;
        }
        if (behind && (behind->type == 6 || behind->type == 7 || behind->type == 12 || behind->type == 14))
            eye += up * std::clamp(3.f - glm::distance(behind->body->position(), eye), 0.f, 0.5f);
    }
    // A roadside camera can be directly over its target.
    if (glm::length2(glm::cross(at - eye, up)) < 1e-8f) up = {0, 0, -1};
    camPos_ = eye;
    camera_ = {eye, glm::quat_cast(glm::lookAt(glm::vec3(0), at - eye, up)), camMode_, p.type, p.road};
}

void Scene::draw(Sim& sim, int w, int h, std::optional<int> arrowSign, bool talking) {
    if (!camera_.mode) {
        update_camera(sim, 0);
        interpolate(1);
    }
    if (!posesReady_) capture_cars(sim);
    r_.begin_frame(w, h, {0.55f, 0.7f, 0.9f});
    const auto projection = proj(w, h);
    r_.set_camera(view_, projection);
    // GLScene default light: two TGLLightSource at (+-700, 700, -+700) (0x52c7ec).
    Light l;
    l.dir = glm::normalize(glm::vec3(0.4f, -1.0f, -0.3f));
    l.ambient = glm::vec3(0.55f);
    l.diffuse = glm::vec3(0.55f);
    r_.set_light(l);
    const double now = std::lerp(previousWall_, sim.wall(), static_cast<double>(alpha_));
    r_.set_time(static_cast<float>(std::fmod(now, 3600.0)));
    r_.draw_sky(sky_);  // after light and clock: the enhanced cloud layer is lit and wind-animated
    for (const auto& [m, t] : scenery_) r_.draw(m, t);
    // TGLAgac sprites share the textured quad. Do not cast opaque rectangular RT shadows.
    if (!trees_.empty()) {
        const glm::mat3 screen = glm::transpose(glm::mat3(view_));
        DrawOpts opts;
        opts.castShadow = false;
        opts.unlit = true;
        opts.id = 0xa000;
        for (const auto& tree : trees_) {
            ++opts.id;
            const glm::vec4 pos = view_ * glm::vec4(tree.center, 1);
            if (pos.z >= 0 || (std::abs(pos.x) - tree.size * 0.5f) * projection[0][0] > -pos.z ||
                (std::abs(pos.y) - tree.size * 0.5f) * projection[1][1] > -pos.z) continue;
            glm::mat4 model(1);
            model[0] = glm::vec4(screen[0] * tree.size, 0);
            model[1] = glm::vec4(screen[1] * tree.size, 0);
            model[2] = glm::vec4(screen[2], 0);
            model[3] = glm::vec4(tree.center, 1);
            signPlate_.draws[0].tex = tree.texture;
            r_.draw(signPlate_, model, opts);
        }
    }
    const auto& ls = sim.lights();
    for (std::size_t i = 0; i < signals_.size(); ++i) {
        const auto& signal = signals_[i];
        const auto& head = signal.face;
        if (!signal.mounted) {
            // Some bridge and railway approaches have a signal but no housing in the tile.
            const auto box = [&](glm::vec3 pos, glm::vec3 size) {
                r_.draw(beacon_, glm::scale(glm::translate(head, pos), size), glm::vec3(0.04f, 0.10f, 0.04f), false, 1.f, true);
            };
            box({0, 0, -0.06f}, {0.34f, signal.crossing ? 0.63f : 0.90f, 0.12f});
            const float x = signal.crossing ? 0.f : 2.82f;
            const float height = head[3].y;
            box({x, -height / 2, -0.12f}, {0.09f, height, 0.09f});
            if (x > 0) box({x / 2, 0, -0.12f}, {x, 0.09f, 0.09f});
        }
        const glm::vec3 onC[3] = {{1, 0, 0}, {1, 1, 0}, {0, 1, 0}};
        const glm::vec3 offC[3] = {{0.1f, 0, 0}, {0.1f, 0.1f, 0}, {0, 0.1f, 0}};
        const bool on[3] = {ls[i].red, ls[i].yellow, ls[i].green};
        const float pitch = signal.crossing ? 0.14f : 0.28f;
        for (int k = 0; k < 3; k += signal.crossing ? 2 : 1) {
            const auto m = glm::translate(head, {0, (1 - k) * pitch, 0.006f});
            DrawOpts o;
            o.tint = on[k] ? onC[k] : offC[k];
            o.unlit = o.forceTint = true;
            o.castShadow = false;
            r_.draw(lamp_, m, o);
        }
    }
    // Signs: plate 0.45 x 0.7 at +0.35, pole 0.07 x 1.0 at -0.5 (0x546ef8).
    for (std::size_t i = 0; i < sim.map().signs.size(); ++i) {
        const auto& s = sim.map().signs[i];
        const glm::mat4 root = basis(v(s.pos), v(s.facing));
        signPlate_.draws[0].tex = sign_texture(s.number);
        r_.draw(signPlate_, root * glm::translate(glm::mat4(1), {0, 0.35f, 0.01f}) * glm::scale(glm::mat4(1), {0.45f, 0.7f, 1}));
        r_.draw(pole_, root * glm::translate(glm::mat4(1), {0, -0.5f, 0}) * glm::scale(glm::mat4(1), {0.07f, 1.0f, 0.07f}));
        r_.draw(pole_, root * glm::translate(glm::mat4(1), {0, 0.35f, -0.01f}) * glm::scale(glm::mat4(1), {0.45f, 0.7f, 0.01f}));
        if (arrowSign && *arrowSign == static_cast<int>(i))
            r_.draw(arrow_, root * glm::translate(glm::mat4(1), {0, 1.3f, 0}) * glm::scale(glm::mat4(1), {0.2f, 0.6f, 0.2f}), std::nullopt, true);
    }
    // Billboards with the scrolling ad (half of the texture visible).
    for (const auto& b : billboards_) {
        if (billboardFrame_.handle) r_.draw(billboardFrame_, b.frame, glm::vec3(0.6f));
        signPlate_.draws[0].tex = billboardTex_[static_cast<std::size_t>(b.tex)];
        DrawOpts o;
        // Unlike road signs, the scrolling ad is readable from either side.
        const bool back = glm::dot(camPos_ - glm::vec3(b.panel[3]), glm::vec3(b.panel[2])) < 0;
        o.uv = {back ? 1.f : 0.f, 0.5f - b.offset, back ? -1.f : 1.f, 0.5f};
        r_.draw(signPlate_, b.panel, o);
    }
    for (const auto& lt : sim.litter())
        r_.draw(litterBox_, glm::translate(glm::mat4(1), lt.pos * glm::vec3(1, 0, 1) + glm::vec3(0, 0.1f, 0)) * glm::scale(glm::mat4(1), glm::vec3(0.3f, 0.2f, 0.3f)));
    // Pedestrians: walk cycle frame from the walked distance (FrameInterval ~30 ms at cruise).
    // DrawOpts::id: stable ids of moving objects for FSR motion vectors (static scenery uses 0).
    for (std::size_t i = 0; i < sim.pedestrians().size(); ++i) {
        const auto& p = sim.pedestrians()[i];
        const GpuMesh& m = people_[static_cast<std::size_t>(p.model)];
        if (!p.active || !m.handle) continue;
        DrawOpts o;
        o.tint = p.tint;
        o.id = 0x8001 + i;
        o.frame = p.speed > 0.05f || m.frames <= 1 ? static_cast<int>(p.animTime / 0.03f) % std::max(m.frames, 1) : 0;
        r_.draw(m, basis(pedestrian_pos(p, i), p.dir), o);
    }
    // Train and level crossings (map 3).
    if (sim.has_train() && sim.train().running && train_.handle) {
        DrawOpts o;
        o.id = 0x9000;
        const auto pos = previousTrain_ ? glm::mix(*previousTrain_, sim.train_pos(), alpha_) : sim.train_pos();
        r_.draw(train_, basis(pos, {0, 0, -1}), o);
    }
    for (std::size_t i = 0; i < sim.crossings().size(); ++i) {
        const auto& x = sim.crossings()[i];
        const float boom = i < previousBooms_.size() ? std::lerp(previousBooms_[i], x.boom, alpha_) : x.boom;
        DrawOpts bo;
        bo.id = 0x9101 + i;
        const glm::mat4 root = basis(x.pos, x.facing);
        if (post_.handle) r_.draw(post_, root);
        if (boom_.handle) {
            // TDingDing rolls at Y=.85; the child mesh sits .4 along its rotating X axis.
            const auto pivot = glm::rotate(glm::translate(root, {0, 0.85f, 0}), glm::radians(boom), {0, 0, 1});
            r_.draw(boom_, glm::translate(pivot, {0.4f, 0, 0}), bo);
        }
    }
    // 0x543ef0, 0x5440f7: both light bars share the indicator's Round(3 * now) phase.
    const bool blink = std::lrint(static_cast<float>(3.0 * now)) % 2 != 0;
    std::uint64_t carId = 0;
    for (const auto& c : sim.cars()) {
        carId += 0x100;  // + part: 0 body, 1-4 wheels, 5.. lamps/beacons/signs/driver
        std::uint64_t part = 0;  // sequential for always-drawn parts; lamps use fixed ids (drawn conditionally)
        auto ids = [&](DrawOpts o, std::uint64_t fixed = 0) {
            o.id = 0x10000 + carId + (fixed ? fixed : part++);
            return o;
        };
        if (!c.active || !c.body) continue;
        const auto index = static_cast<std::size_t>(c.type - 1);
        auto& cm = cars_[index];
        if (!cm.loaded) continue;
        const auto& pose = poses_[current_][index];
        const auto& old = poses_[current_ ^ 1][index];
        const float blend = pose.blend_from(old, alpha_);
        glm::mat4 T = glm::mat4_cast(blend == 1 ? pose.rotation : glm::slerp(old.rotation, pose.rotation, blend));
        T[3] = glm::vec4(glm::mix(old.pos, pose.pos, blend), 1);
        assert(std::isfinite(T[3].x) && std::abs(glm::determinant(glm::mat3(T)) - 1.f) < 0.001f);
        if (c.player && c.type == kPlayerType && camera_.mode == 3) {
            DrawOpts cabin;
            cabin.castShadow = false;
            cabin.unlit = true;
            if (dashboard_.handle) r_.draw(dashboard_, glm::translate(T, {0, 0.264f, 0.14f}), ids(cabin, 0x50));
            if (seat_.handle) r_.draw(seat_, glm::translate(T, {0, 0.054f, -0.124f}), ids(cabin, 0x51));
            // Interior view: body hidden; the driver steers with the wheel (sag_/sola_ poses).
            const float s = c.body->steer;
            const char* clip = talking ? "konus" : s > 0.9f ? "sag_15" : s > 0.7f ? "sag_12" : s > 0.5f ? "sag_09" : s > 0.3f ? "sag_06" : s > 0.1f ? "sag_03"
                               : s < -0.9f ? "sola_15" : s < -0.7f ? "sola_12" : s < -0.5f ? "sola_09" : s < -0.3f ? "sola_06" : s < -0.1f ? "sola_03" : "surus";
            // The greeting runs with the world paused; use the cadencer, not driving time.
            double elapsed = talking ? now : time_;
            if (talking && greetingStart_ >= 0 && now < greetingEnd_) {
                elapsed = std::max(0.0, now - greetingStart_);
                if (elapsed < 0.4) clip = "kafa_geri_bak";
                else if (now >= greetingEnd_ - 0.4) {
                    clip = "kafa_ileri_bak";
                    elapsed = now - (greetingEnd_ - 0.4);
                }
            } else if (radioStart_ >= 0 && now - radioStart_ < 0.65) {
                elapsed = std::max(0.0, now - radioStart_);
                clip = "radyo";
            }
            if (auto it = driver_.find(clip); it != driver_.end()) {
                cabin.frame = static_cast<int>(elapsed / 0.025) % std::max(it->second.frames, 1);
                r_.draw(it->second, glm::translate(T, {0.04f, -0.5f, -0.33f}), ids(cabin, 0x52));
            }
            continue;
        }
        const bool distant = glm::distance2(glm::vec3(T[3]), camPos_) > lodDistance_ * lodDistance_;
        if (cm.distant != distant) {
            for (auto& [j, texture] : cm.otherLod) std::swap(cm.body.draws[j].tex, texture);
            cm.distant = distant;
        }
        const bool lampOn[] = {c.brakeLights, c.reverseLights, blink && c.signalRight, blink && c.signalLeft};
        for (const auto& [j, kind] : cm.lamps)
            cm.body.draws[j].color = glm::vec3(lampOn[kind] ? 1.f : 0.5f);
        DrawOpts body;
        body.tint = c.color;
        r_.draw(cm.body, glm::translate(T, {0, cm.bodyY, 0}), ids(body));

        // 0x53fc55: positive X wheels roll 180 degrees about Z AFTER yaw and spin.
        // Interpolate suspension in chassis space to keep hubs in their arches.
        const bool bike = c.type == 16;
        const auto& wheel = bike ? bikeWheel_ : wheels_[static_cast<std::size_t>(cm.wheel)];
        if (wheel.handle) {
            const float scale = bike ? c.body->params().radius / (bikeWheel_.bmax.y - bikeWheel_.bmin.y) * 2 : cm.wheelScale / 0.01f;
            for (std::size_t i = 0; i < 4; i += bike ? 2 : 1) {
                auto center = [&](const CarPose& sample) {
                    const auto& pair = sample.wheels;
                    return bike ? (pair[i].center + pair[i + 1].center) * 0.5f : pair[i].center;
                };
                auto hub = center(pose);
                auto angles = pose.wheels[i].angles;
                if (blend != 1) {
                    hub = glm::mix(center(old), hub, blend);
                    const auto start = old.wheels[i].angles;
                    angles.x = std::lerp(start.x, angles.x, blend);
                    angles.y = start.y + blend * std::remainder(angles.y - start.y, glm::two_pi<float>());
                }
                auto axle = glm::rotate(glm::translate(T, hub), angles.x, {0, 1, 0});
                if (bike && i == 0 && bikeFork_.handle) {
                    auto fork = glm::rotate(glm::translate(T, {0, -0.2f, 0.53f}), angles.x, {0, 1, 0});
                    fork = glm::rotate(fork, glm::radians(-30.f), {1, 0, 0});
                    r_.draw(bikeFork_, glm::translate(fork, {0, 0.11f, -0.37f}), ids({}, 0x30));
                }
                axle = glm::rotate(axle, angles.y, {1, 0, 0});
                if (!bike && hub.x > 0) axle = glm::rotate(axle, glm::pi<float>(), {0, 0, 1});
                r_.draw(wheel, glm::scale(axle, glm::vec3(scale)), ids({}));
            }
        }
        auto lampAt = [&](const std::optional<GpuMesh>& m, glm::vec3 off, std::uint64_t id) {
            if (!m) return;
            DrawOpts o;
            o.unlit = true;
            o.castShadow = false;
            r_.draw(*m, glm::translate(T, off), ids(o, id));
        };
        if (c.brakeLights) {
            lampAt(cm.brakeR, cm.kfar, 0x40);
            lampAt(cm.brakeL, cm.k1far, 0x41);
        }
        if (blink && c.signalRight) lampAt(cm.signalR, cm.sfar, 0x42);
        if (blink && c.signalLeft) lampAt(cm.signalL, cm.s1far, 0x43);
        // 0x544254: two lamps plus a black central housing on each vehicle.
        if (c.type == 12 || c.type == 13) {
            const bool police = c.type == 13;
            const glm::vec3 base = police ? glm::vec3(0, 0.51f, -0.02f) : glm::vec3(0, 1.23f, 0.5f);
            const float offset = police ? 0.325f : 0.4f;
            for (int k = 0; k < 3; ++k) {
                const bool housing = k == 2;
                const bool lit = !housing && c.siren && ((k == 1) == blink);
                const bool red = police && k == 1;
                const glm::vec3 color = red ? glm::vec3(1, 0, 0) : glm::vec3(0, lit ? 0.5f : 0.f, 1);
                DrawOpts o;
                o.tint = color * (housing ? 0.f : lit ? 1.f : 0.2f);
                o.unlit = lit;
                o.forceTint = true;
                o.castShadow = false;
                const glm::vec3 at = base + (housing ? glm::vec3(0, -0.015f, 0) : glm::vec3(k == 0 ? offset : -offset, 0, 0));
                const glm::vec3 size = housing ? glm::vec3(0.2f, 0.14f, 0.19f) : glm::vec3(police ? 0.45f : 0.6f, 0.11f, 0.19f);
                r_.draw(beacon_, glm::scale(glm::translate(T, at), size), ids(o));
            }
        }
        // School bus "Dur" sign (Arabalar\OkulTasiti\Dur.3ds): lit red (emission 2,0,0) while unloading.
        if (c.type == 14 && durSign_.handle) {
            DrawOpts plate;
            plate.tint = glm::vec3(c.unloading ? 2.f : 0.16f, 0, 0);
            plate.unlit = c.unloading;
            plate.forceTint = true;
            for (auto& draw : durSign_.draws) draw.tex = nullptr;
            r_.draw(durSign_, glm::translate(T, {0.29f, 0.64f, -1.3f}), ids(plate));
            for (auto& draw : durSign_.draws) draw.tex = durLetters_;
            r_.draw(durSign_, glm::translate(T, {0.29f, 0.63f, -1.33f}), ids({}));
        }
    }
}

Scene::Pick Scene::pick(Sim& sim, float mx, float my, int w, int h) const {
    const glm::mat4 inv = glm::inverse(proj(w, h) * view_);
    const float nx = 2 * mx / static_cast<float>(w) - 1, ny = 1 - 2 * my / static_cast<float>(h);
    glm::vec4 a = inv * glm::vec4(nx, ny, -1, 1), b = inv * glm::vec4(nx, ny, 1, 1);
    const glm::vec3 o = glm::vec3(a) / a.w, d = glm::normalize(glm::vec3(b) / b.w - o);
    Pick best;
    float bestT = 1e9f;
    auto sphere = [&](glm::vec3 c, float r) {
        const glm::vec3 oc = o - c;
        const float bq = glm::dot(oc, d), cq = glm::dot(oc, oc) - r * r, disc = bq * bq - cq;
        if (disc < 0) return -1.0f;
        const float t = -bq - std::sqrt(disc);
        return t > 0 ? t : -1.0f;
    };
    for (std::size_t i = 0; i < sim.map().signs.size(); ++i) {
        const auto& s = sim.map().signs[i];
        const float t = sphere(v(s.pos) + glm::vec3(0, 0.35f, 0), 0.45f);
        if (t > 0 && t < bestT) {
            bestT = t;
            best = {static_cast<int>(i), -1, -1};
        }
    }
    for (std::size_t i = 0; i < sim.cars().size(); ++i) {
        const Car& c = sim.cars()[i];
        if (!c.active || c.player || !c.body) continue;
        const auto index = static_cast<std::size_t>(c.type - 1);
        const auto& pose = poses_[current_][index];
        const auto& old = poses_[current_ ^ 1][index];
        const float t = sphere(glm::mix(old.pos, pose.pos, pose.blend_from(old, alpha_)), 1.4f);
        if (t > 0 && t < bestT) {
            bestT = t;
            best = {-1, static_cast<int>(i), -1};
        }
    }
    for (std::size_t i = 0; i < sim.pedestrians().size(); ++i) {
        const auto& p = sim.pedestrians()[i];
        if (!p.active) continue;
        const float t = sphere(pedestrian_pos(p, i) + glm::vec3(0, 0.9f, 0), 0.6f);
        if (t > 0 && t < bestT) {
            bestT = t;
            best = {-1, -1, static_cast<int>(i)};
        }
    }
    return best;
}

}  // namespace tto
