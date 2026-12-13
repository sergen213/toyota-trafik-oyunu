#include "data/validate.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>

#include "data/sorubank.hpp"
#include "data/vdd.hpp"
#include "formats/dfm.hpp"
#include "formats/smd.hpp"
#include "formats/tds.hpp"
#include "game/traffic.hpp"

namespace tto {

std::string ValidationReport::text() const {
    std::string s = std::format("Game data version: {}\n", version);
    for (const auto& m : missing) s += "MISSING  " + m + "\n";
    for (const auto& m : invalid) s += "INVALID  " + m + "\n";
    s += ok() ? "OK: all required files present and readable.\n" : "Game data is incomplete or damaged.\n";
    return s;
}

namespace {

// Inspect the container without loading hundreds of MB of audio/video at every startup.
void check_media(const std::filesystem::path& p) {
    using namespace std::string_view_literals;
    std::ifstream in(p, std::ios::binary);
    char bytes[12];
    if (!in.read(bytes, 4)) throw std::runtime_error("missing media header");
    const std::string_view magic(bytes, 4);
    const auto ext = to_lower_ascii(p.extension().string());
    if (ext == ".mpg" || ext == ".jpg") {
        const bool video = ext == ".mpg";
        const auto end = video ? "\0\0\1\xb9"sv : "\xff\xd9"sv;
        const auto size = static_cast<std::streamsize>(end.size());
        in.seekg(-size, std::ios::end);
        char tail[4];
        if (!(video ? magic == "\0\0\1\xba"sv : magic.starts_with("\xff\xd8")) ||
            !in.read(tail, size) || std::string_view(tail, end.size()) != end)
            throw std::runtime_error("bad signature or missing end marker");
    } else if (ext == ".mp3") {
        if (!magic.starts_with("ID3") && !(magic[0] == '\xff' && (magic[1] & 0xe0) == 0xe0))
            throw std::runtime_error("bad MP3 header");
    } else {
        if (!in.read(bytes + 4, 8)) throw std::runtime_error("short media header");
        const bool bitmap = ext == ".bmp";
        const auto type = ext == ".avi" ? "AVI "sv : "WAVE"sv;
        if (bitmap ? !magic.starts_with("BM") : magic != "RIFF" || std::string_view(bytes + 8, 4) != type)
            throw std::runtime_error("bad media signature");
        const auto* length = reinterpret_cast<const unsigned char*>(bytes + (bitmap ? 2 : 4));
        const std::uint32_t size = length[0] | length[1] << 8 | length[2] << 16 | std::uint32_t(length[3]) << 24;
        if (size < (bitmap ? 54u : 4u) || std::filesystem::file_size(p) < size + (bitmap ? 0ull : 8ull))
            throw std::runtime_error("invalid media length");
    }
}

void check_mesh(const std::filesystem::path& p) {
    const auto mesh = to_lower_ascii(p.extension().string()) == ".smd" ? parse_smd(read_text(p)).mesh : load_3ds(read_file(p));
    if (std::ranges::none_of(mesh.objects, [](const auto& obj) { return !obj.positions.empty(); }))
        throw std::runtime_error("no triangles");
}

}  // namespace

ValidationReport validate_game_dir(const GameFs& fs) {
    ValidationReport r;
    auto check = [&](const std::string& f, auto&& fn) {
        try {
            if (auto p = fs.find(f); p && std::filesystem::is_regular_file(*p)) fn(*p);
            else r.missing.push_back(f);
        } catch (const std::exception& e) {
            r.invalid.push_back(f + ": " + e.what());
        }
    };
    check("HG.vdd", [](const auto& p) {
        const auto cfg = parse_vdd(read_text(p));
        auto positive = [&](const std::string& key) {
            const auto value = cfg.number(key);
            if (!value || !std::isfinite(*value) || *value <= 0) throw std::runtime_error("invalid or missing " + key);
        };
        for (const auto& car : kVehicleTypes) positive(std::format("Arabalar-{}-Radius", car.key));
        for (int i = 1; i <= 4; ++i) {
            positive(std::format("Ayarlar-Harita{}Sure", i));
            positive(std::format("Ayarlar-Harita{}Puan", i));
        }
    });
    check("Data\\SoruBank.dat", [](const auto& p) {
        const auto bank = parse_sorubank(read_file(p));
        if (bank.size() != 150) throw std::runtime_error("expected 150 questions");
        // LicenceQuiz stops at the first non-Ehliyet record; counts alone don't suffice.
        for (std::size_t i = 0; i < bank.size(); ++i) {
            const auto& q = bank[i];
            if (q.category != (i < 71 ? "Ehliyet" : "Trafik") || q.text.empty() ||
                std::ranges::any_of(q.answers, [](const auto& a) { return a.empty(); }))
                throw std::runtime_error(std::format("invalid question or category at record {}", i + 1));
        }
    });
    r.version = "unknown";
    check("TrafikOyunu.exe", [&](const auto& p) {
        const auto res = pe_rcdata(read_file(p));
        if (!res.contains("TGIRISFORM") || !res.contains("TFORMOYUN")) throw std::runtime_error("not the Toyota Trafik Oyunu executable");
        (void)parse_dfm(res.at("TGIRISFORM"));
        const auto oyun = parse_dfm(res.at("TFORMOYUN"));
        // v2 ("Hızlı Bilgisayarlar İçin") enables 2x anti-aliasing (docs/GAME_IDENTITY.md).
        const auto* v = oyun.find("GLFullScreenViewer");
        r.version = v && v->text("Buffer.AntiAliasing") == "aa2xHQ" ? "v2" : "v1";
    });

    for (const char* file : {"maps\\sehir01C.jpg", "maps\\giris.jpg", "maps\\zemin01_k.jpg", "maps\\zemin02_k.jpg",
                             "maps\\direksiyon_k.bmp", "maps\\lambakirmizi.bmp", "maps\\lambasari.bmp",
                             "maps\\lambayesil.bmp", "maps\\Cerceve.jpg", "Arabalar\\motor.wav", "Arabalar\\korna.wav",
                             "sesler\\trafik_ses2.mp3", "sesler\\crash1.wav", "Video\\cancan.avi", "Arabalar\\OkulTasiti\\Dur.bmp"})
        check(file, check_media);
    for (const char* car : {"camry", "rav4", "sedan"})
        for (const char* suffix : {"", "_L"}) check(std::format("Video\\{}_yaris{}.mpg", car, suffix), check_media);
    for (const char* map : {"Talim", "Kasaba", "Sehir", "SehirMerkezi", "Otoban"})
        check(std::format("Bolumler\\Diger\\{}.jpg", map), check_media);
    for (const char* sky : {"dogu", "bati", "ust", "alt", "guney", "kuzey"})
        check(std::format("Bolumler\\Diger\\GokYuzu\\{}.jpg", sky), check_media);
    for (int i = 1; i <= 78; ++i) check(std::format("Bolumler\\Diger\\TIsaret\\Levha{}.jpg", i), check_media);

    for (const auto& car : kVehicleTypes) {
        const std::string_view key = car.key;
        if (key != "CiftTeker") check(std::format("Arabalar\\{0}\\{0}.smd", key), check_mesh);
        for (const char* side : {"sag", "sol"}) {
            check(std::format("Arabalar\\{}\\kirmizi_{}.3DS", key, side), check_mesh);
            check(std::format("Arabalar\\{}\\sari_{}.3DS", key, side), check_mesh);
            if (key != "12_ambulans" && key != "13_albay" && key != "OkulTasiti")
                check(std::format("Arabalar\\{}\\beyaz_{}.3DS", key, side), check_mesh);
        }
    }
    for (int i = 1; i <= 6; ++i) check(std::format("Arabalar\\Teker\\teker{}.3DS", i), check_mesh);
    for (const char* file : {"Arabalar\\CiftTeker\\motor_asil.3DS", "Arabalar\\CiftTeker\\motor_teker.3DS",
                             "Arabalar\\CiftTeker\\motor_on.3DS", "Arabalar\\OkulTasiti\\Dur.3DS", "Arabalar\\tren.smd",
                             "Arabalar\\YARIS\\yaris_ic.3DS", "Bolumler\\Diger\\koltuk.3DS", "Bolumler\\Diger\\araba.3DS",
                             "Bolumler\\Diger\\isik.3DS",
                             "Bolumler\\Diger\\Lamba.3DS", "Bolumler\\Diger\\DingDing.3DS", "Bolumler\\Diger\\DingDing2.3DS",
                             "Bolumler\\IlkHarita\\isik.3DS", "Bolumler\\IlkHarita\\sehir3\\engel.3DS",
                             "Bolumler\\IlkHarita\\sehir5\\bar.3DS", "Bolumler\\IlkHarita\\sehir5\\sehir.3DS"})
        check(file, check_mesh);

    // Kurulum1 combines terrain layers, whereas Kurulum2 ships separate meshes.
    for (int city = 1; city <= 4; ++city) {
        const auto dir = std::format("Bolumler\\IlkHarita\\sehir{}\\", city);
        if (city != 4) {
            for (char block : std::string_view("abcd"))
                for (int i = 1; i <= 4; ++i) check(std::format("{}{}{}.3DS", dir, block, i), check_mesh);
            check(dir + "cepli.3DS", check_mesh);
            check(dir + "cepli_alt.3DS", check_mesh);
        }
        if (r.version == "v1") check(dir + (city == 4 ? "sehir.3DS" : "dagdeniz.3DS"), check_mesh);
        if (r.version == "v2") {
            check(dir + "dag.3DS", check_mesh);
            check(dir + "deniz.3DS", check_mesh);
            if (city != 4) check(dir + "orman.3DS", check_mesh);
        }
    }
    if (r.version == "v1") check("Bolumler\\Diger\\araba2.3DS", check_mesh);
    if (r.version == "v2") check("Bolumler\\Diger\\billboard.smd", check_mesh);
    return r;
}

}  // namespace tto
