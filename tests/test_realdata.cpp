// Parses the user's original game files when TTO_GAME_DIR points at an installed
// v1 or v2 folder; skipped otherwise (game data is never in the repo).
#include <gtest/gtest.h>

#include <algorithm>
#include <cstdlib>

#include "core/fs.hpp"
#include "data/mapdata.hpp"
#include "data/sorubank.hpp"
#include "data/validate.hpp"
#include "data/vdd.hpp"
#include "formats/tds.hpp"

using namespace tto;

namespace {
const char* game_dir() { return std::getenv("TTO_GAME_DIR"); }
}  // namespace

TEST(RealData, SoruBankHas71LicenceAnd79TrafficQuestions) {
    if (!game_dir()) GTEST_SKIP() << "TTO_GAME_DIR not set";
    GameFs fs(game_dir());
    const auto qs = parse_sorubank(read_file(fs.need("Data\\SoruBank.dat")));
    ASSERT_EQ(qs.size(), 150u);
    for (std::size_t i = 0; i < qs.size(); ++i)
        EXPECT_EQ(qs[i].category, i < 71 ? "Ehliyet" : "Trafik") << i;
}

TEST(RealData, HgVddHasMapTimes) {
    if (!game_dir()) GTEST_SKIP() << "TTO_GAME_DIR not set";
    GameFs fs(game_dir());
    const auto root = parse_vdd(read_text(fs.need("HG.vdd")));
    ASSERT_NE(root.at("Arabalar"), nullptr);
    EXPECT_EQ(root.at("Arabalar")->children.size(), 16u);
    constexpr int targets[] = {150, 350, 450, 450};
    for (int i = 0; i < 4; ++i) {
        const auto prefix = "Ayarlar-Harita" + std::to_string(i + 1);
        EXPECT_EQ(root.number(prefix + "Sure"), i == 0 ? 240 : 600);
        EXPECT_EQ(root.number(prefix + "Puan"), targets[i]);
    }
}

TEST(RealData, InstalledTreeAndEvery3dsParse) {
    if (!game_dir()) GTEST_SKIP() << "TTO_GAME_DIR not set";
    const GameFs fs(game_dir());
    const auto report = validate_game_dir(fs);
    ASSERT_TRUE(report.ok()) << report.text();
    const bool high = fs.find("Bolumler\\Diger\\billboard.smd").has_value();
    EXPECT_EQ(report.version, high ? "v2" : "v1");
    int n = 0;
    for (const auto& e : std::filesystem::recursive_directory_iterator(game_dir())) {
        if (!e.is_regular_file() || to_lower_ascii(e.path().extension().string()) != ".3ds") continue;
        SCOPED_TRACE(e.path().string());
        const Mesh m = load_3ds(read_file(e.path()));
        EXPECT_FALSE(m.objects.empty());
        ++n;
    }
    EXPECT_GE(n, high ? 178 : 172);
}

TEST(MapData, ProjectMapsJsonLoads) {
    const auto maps = load_maps(TTO_SOURCE_DIR "/data/maps.json");
    ASSERT_EQ(maps.size(), 5u);
    EXPECT_EQ(maps[0].name, "Eğitim Sahası (Talim)");
    for (int i = 0; i < 5; ++i) {
        const auto& map = maps[i];
        SCOPED_TRACE(map.name);
        EXPECT_EQ(map.index, i + 1);
        EXPECT_FALSE(map.roads.empty());
        EXPECT_FALSE(map.signs.empty());
        EXPECT_TRUE(std::ranges::any_of(map.cars, [](const auto& car) { return car.car == 2; }));
        EXPECT_EQ(std::ranges::count_if(map.meshes, [](const auto& mesh) {
            return !mesh.relative && mesh.cls == "TGLOXStaMesh";
        }), i == 0 ? 0 : 1);
    }
    // Şehir: the four side anchors seed rail medians, not obstacles at the anchors.
    const auto& boxes = maps[2].boxes;
    for (float z : {-162.f, -54.f, 54.f, 162.f}) {
        SCOPED_TRACE(z);
        const V3 anchor{z == -54 ? 33.f : -33.f, 0.3f, z};
        EXPECT_EQ(std::ranges::count(boxes, anchor, &MapBox::center), 0);
        EXPECT_EQ(std::ranges::count_if(boxes, [z](const auto& b) {
            return b.center == V3{0, 0.3f, z} && b.size == V3{6, 0.4f, 102};
        }), 1);
    }
}
