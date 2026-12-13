// Import of the game folder from synthetic setup media (folder and archive).
#include <gtest/gtest.h>

#include <archive.h>
#include <archive_entry.h>

#include <algorithm>
#include <fstream>
#include <random>
#include <string>

#include "data/import.hpp"
#include "data/sorubank.hpp"
#include "data/validate.hpp"
#include "game/traffic.hpp"

namespace fs = std::filesystem;

namespace {
const fs::path v1 = "Kurulum1/program files/ToyotaSA/Toyota Trafik Oyunu";
const fs::path v2 = "Kurulum2/program files/ToyotaSA/Toyota Trafik Oyunu v2";

struct Import : testing::Test {
    fs::path dir = fs::temp_directory_path() / ("tto-import-" + std::to_string(std::random_device{}()));
    fs::path cd = dir / "CD", out = dir / "game", file = dir / "setup.tar";

    void SetUp() override { ASSERT_TRUE(fs::create_directory(dir)); }
    void TearDown() override { fs::remove_all(dir); }
};

void put(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << text;
}

std::string get(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

void le(std::string& bytes, size_t offset, unsigned value, int width = 4) {
    for (int i = 0; i < width; ++i) bytes[offset + i] = static_cast<char>(value >> (8 * i));
}

// One PE32 resource section with two named RCDATA entries and real TPF0 form streams.
std::string executable(bool high) {
    std::string pe(1024, '\0');
    le(pe, 0, 0x5a4d); le(pe, 0x3c, 64); le(pe, 64, 0x4550);
    le(pe, 70, 1, 2); le(pe, 84, 224, 2); le(pe, 88, 0x10b, 2);
    le(pe, 88 + 112, 512);
    for (int offset : {8, 12, 16, 20}) le(pe, 312 + offset, 512);
    le(pe, 512 + 14, 1, 2); le(pe, 528, 10); le(pe, 532, 0x80000020);
    le(pe, 544 + 12, 2, 2);
    for (int i = 0; i < 2; ++i) {
        const int name = 64 + i * 32, lang = 128 + i * 32, data = 192 + i * 16;
        le(pe, 560 + 8 * i, 0x80000000u + name);
        le(pe, 564 + 8 * i, 0x80000000u + lang);
        const std::string type = i ? "TFORMOYUN" : "TGIRISFORM";
        le(pe, 512 + name, type.size(), 2);
        for (size_t j = 0; j < type.size(); ++j) pe[514 + name + j * 2] = type[j];
        le(pe, 512 + lang + 14, 1, 2); le(pe, 512 + lang + 20, data);
        std::string form = "TPF0";
        auto field = [&](const std::string& s) { form += static_cast<char>(s.size()); form += s; };
        field(type); field(i ? "GLFullScreenViewer" : "GirisForm");
        if (i && high) { field("Buffer.AntiAliasing"); form += '\x06'; field("aa2xHQ"); }
        form.append(2, '\0');
        const int offset = 768 + i * 128;
        le(pe, 512 + data, offset); le(pe, 516 + data, form.size());
        pe.replace(offset, form.size(), form);
    }
    return pe;
}

std::string triangle() {
    std::string mesh(86, '\0');
    auto chunk = [&](int at, int id, int len) { le(mesh, at, id, 2); le(mesh, at + 2, len); };
    chunk(0, 0x4d4d, 86); chunk(6, 0x3d3d, 80); chunk(12, 0x4000, 74);
    mesh[18] = 'x'; chunk(20, 0x4100, 66);
    chunk(26, 0x4110, 44); le(mesh, 32, 3, 2);
    le(mesh, 46, 0x3f800000); le(mesh, 62, 0x3f800000);
    chunk(70, 0x4120, 16); le(mesh, 76, 1, 2); le(mesh, 80, 1, 2); le(mesh, 82, 2, 2);
    return mesh;
}

void install(const fs::path& root, bool high) {
    put(root / "TrafikOyunu.exe", executable(high));
    std::string cfg = "Arabalar=\n";
    for (const auto& car : tto::kVehicleTypes) cfg += std::string("\t") + car.key + "=\n\t\tRadius=0.25\n";
    cfg += "Ayarlar=\n";
    for (int i = 1; i <= 4; ++i)
        cfg += "\tHarita" + std::to_string(i) + "Sure=240\n\tHarita" + std::to_string(i) + "Puan=150\n";
    put(root / "HG.vdd", cfg);
    std::string bank(150 * tto::kQuestionRecordSize, '\0');
    for (size_t i = 0; i < 150; ++i) {
        const size_t at = i * tto::kQuestionRecordSize;
        le(bank, at, i + 1);
        for (int j = 0; j < 4; ++j) {
            bank[at + 4 + j * 256] = 1;
            bank[at + 5 + j * 256] = "?ABC"[j];
        }
        bank.replace(at + 0x404, 8, i < 71 ? "\x07" "Ehliyet" : "\x06Trafik ", 8);
    }
    put(root / "Data/SoruBank.dat", bank);
    // Populate ancillary assets from the selected version's manifest, not a copy of its path list.
    for (auto name : tto::validate_game_dir(tto::GameFs(root)).missing) {
        std::replace(name.begin(), name.end(), '\\', '/');
        const auto ext = tto::to_lower_ascii(fs::path(name).extension().string());
        using namespace std::string_literals;
        std::string data;
        if (ext == ".3ds") data = triangle();
        else if (ext == ".smd") data = "version 1\ntriangles\nx.bmp\n0 0 0 0 0 0 1 0 0\n0 1 0 0 0 0 1 1 0\n0 0 1 0 0 0 1 0 1\nend\n";
        else if (ext == ".jpg") data = "\xff\xd8\xff\xe0image\xff\xd9";
        else if (ext == ".bmp") { data.resize(58); data[0] = 'B'; data[1] = 'M'; le(data, 2, data.size()); }
        else if (ext == ".mpg") data = "\0\0\1\xba" "frame\0\0\1\xb9"s;
        else if (ext == ".wav" || ext == ".avi") {
            data = "RIFF\0\0\0\0"s + (ext == ".wav" ? "WAVE" : "AVI ") + "payload";
            le(data, 4, data.size() - 8);
        } else if (ext == ".mp3") data = "\xff\xfb\x92\xc4music";
        else FAIL() << name;
        put(root / name, data);
    }
}

void add(archive* a, const std::string& name, const std::string& data) {
    archive_entry* e = archive_entry_new();
    archive_entry_set_pathname(e, name.c_str());
    archive_entry_set_filetype(e, AE_IFREG);
    archive_entry_set_perm(e, 0644);
    archive_entry_set_size(e, static_cast<la_int64_t>(data.size()));
    EXPECT_EQ(archive_write_header(a, e), ARCHIVE_OK);
    EXPECT_EQ(archive_write_data(a, data.data(), data.size()), static_cast<la_ssize_t>(data.size()));
    archive_entry_free(e);
}
}  // namespace

TEST_F(Import, SetupFolderPrefersV2Tree) {
    install(cd / v1, false);
    install(cd / v2, true);
    put(cd / "kur.exe", "installer");
    tto::import_game(cd, out);
    EXPECT_EQ(get(out / "TrafikOyunu.exe"), executable(true));
    EXPECT_EQ(tto::validate_game_dir(tto::GameFs(out)).version, "v2");
    EXPECT_EQ(get(out / "Data/SoruBank.dat"), get(cd / v2 / "Data/SoruBank.dat"));
    EXPECT_FALSE(fs::exists(out / "kur.exe"));
    put(out / "obsolete", "v2 only");
    tto::import_game(cd / "Kurulum1", out);
    EXPECT_EQ(get(out / "TrafikOyunu.exe"), executable(false));
    EXPECT_EQ(tto::validate_game_dir(tto::GameFs(out)).version, "v1");
    EXPECT_FALSE(fs::exists(out / "obsolete"));
}

TEST_F(Import, ArchiveExtractsOnlyTheGameTree) {
    install(cd / v2, true);
    archive* a = archive_write_new();
    archive_write_set_format_pax_restricted(a);
    archive_write_open_filename(a, file.string().c_str());
    add(a, "CD/Kurulum1/program files/ToyotaSA/Toyota Trafik Oyunu/TrafikOyunu.exe", "v1");
    for (const auto& e : fs::recursive_directory_iterator(cd))
        if (e.is_regular_file()) add(a, e.path().lexically_relative(dir).generic_string(), get(e.path()));
    add(a, "CD/Kurulum2/program files/ToyotaSA/Toyota Trafik Oyunu v2/../evil", "x");
    archive_write_close(a);
    archive_write_free(a);

    tto::import_game(file, out);
    EXPECT_EQ(get(out / "TrafikOyunu.exe"), executable(true));
    EXPECT_EQ(get(out / "Bolumler/Diger/Lamba.3DS"), triangle());
    EXPECT_FALSE(fs::exists(dir / "evil"));
    EXPECT_FALSE(fs::exists(out / "evil"));
}

TEST_F(Import, MediaWithoutGameTreeFailsAndKeepsPreviousImport) {
    fs::create_directory(cd);
    put(out / "TrafikOyunu.exe", "old");
    EXPECT_THROW(tto::import_game(cd, out), std::runtime_error);
    EXPECT_EQ(get(out / "TrafikOyunu.exe"), "old");
}

TEST_F(Import, IncompleteMatchingMediaKeepsWorkingInstallation) {
    install(out, false);
    install(cd / v2, true);
    const auto root = cd / v2;
    const auto bank = get(root / "Data/SoruBank.dat");
    for (const auto& name : {"Bolumler/IlkHarita/sehir5/bar.3DS", "Video/cancan.avi", "Arabalar/SEDAN/SEDAN.smd"}) {
        SCOPED_TRACE(name);
        const auto data = get(root / name);
        ASSERT_FALSE(data.empty());
        fs::remove(root / name);
        EXPECT_THROW(tto::import_game(cd, out), std::runtime_error);
        EXPECT_EQ(get(out / "TrafikOyunu.exe"), executable(false));
        put(root / name, data);
    }
    put(root / "Data/SoruBank.dat", bank.substr(71 * tto::kQuestionRecordSize) + bank.substr(0, 71 * tto::kQuestionRecordSize));
    EXPECT_THROW(tto::import_game(cd, out), std::runtime_error);
    put(root / "Data/SoruBank.dat", bank);
    const auto movie = get(root / "Video/cancan.avi");
    fs::resize_file(root / "Video/cancan.avi", 12);
    EXPECT_THROW(tto::import_game(cd, out), std::runtime_error);
    put(root / "Video/cancan.avi", movie);
    put(root / "Arabalar/SEDAN/SEDAN.smd", "version 1\n");
    EXPECT_THROW(tto::import_game(cd, out), std::runtime_error);
    EXPECT_EQ(get(out / "TrafikOyunu.exe"), executable(false));
    EXPECT_TRUE(tto::validate_game_dir(tto::GameFs(out)).ok());
}

TEST_F(Import, CannotReplaceSourceOrUnrelatedFile) {
    install(cd / v1, false);
    put(out, "not a game folder");
    EXPECT_THROW(tto::import_game(cd, out), std::runtime_error);
    EXPECT_EQ(get(out), "not a game folder");
    EXPECT_THROW(tto::import_game(cd, cd), std::runtime_error);
    EXPECT_EQ(get(cd / v1 / "TrafikOyunu.exe"), executable(false));
}

TEST_F(Import, TruncatedHeaderAfterMatchingEntryIsNotEof) {
    archive* a = archive_write_new();
    archive_write_set_format_pax_restricted(a);
    archive_write_open_filename(a, file.string().c_str());
    add(a, (v2 / "TrafikOyunu.exe").generic_string(), "new");
    add(a, (v2 / "HG.vdd").generic_string(), "second");
    archive_write_close(a);
    archive_write_free(a);
    fs::resize_file(file, 1024 + 32);  // first tar entry (header and padded data), then part of a header
    put(out / "TrafikOyunu.exe", "old");
    try {
        tto::import_game(file, out);
        FAIL() << "accepted a truncated archive";
    } catch (const std::runtime_error& e) {
        EXPECT_NE(std::string(e.what()).find("archive header"), std::string::npos) << e.what();
    }
    EXPECT_EQ(get(out / "TrafikOyunu.exe"), "old");
}
