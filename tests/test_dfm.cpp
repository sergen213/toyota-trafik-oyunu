#include <gtest/gtest.h>

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>

#include "app/exe_strings.hpp"
#include "core/fs.hpp"
#include "formats/dfm.hpp"

using namespace tto;

namespace {
std::vector<std::uint8_t> form() {
    std::vector<std::uint8_t> d = {'T', 'P', 'F', '0'};
    auto s = [&](const char* t) { d.push_back(static_cast<std::uint8_t>(std::strlen(t))); d.insert(d.end(), t, t + std::strlen(t)); };
    s("TForm1"); s("Form1");
    s("Left"); d.push_back(4); d.insert(d.end(), {0x2C, 0x01, 0, 0});           // vaInt32 300
    s("Caption"); d.push_back(6); s("S\xFCr\xFC" "c\xFC");                       // vaString CP1254 "Sürücü"
    s("Glyph.Data"); d.push_back(10); d.insert(d.end(), {8, 0, 0, 0, 4, 0, 0, 0, 'B', 'M', 1, 2});  // vaBinary
    s("Font.Style"); d.push_back(11); s("fsBold"); s("");                         // vaSet
    s("Visible"); d.push_back(8);                                                  // vaFalse
    d.push_back(0);
    s("TButton"); s("Button1"); s("Tag"); d.push_back(2); d.push_back(3); d.push_back(0); d.push_back(0);
    d.push_back(0);
    return d;
}
}  // namespace

TEST(Dfm, ParsesObjectsPropsAndImages) {
    const auto o = parse_dfm(form());
    EXPECT_EQ(o.cls, "TForm1");
    EXPECT_EQ(o.num("Left"), 300);
    EXPECT_EQ(o.text("Caption"), "Sürücü");
    EXPECT_EQ(o.text("Font.Style"), "fsBold");
    EXPECT_EQ(o.num("Visible", 1), 0);
    const auto img = o.image("Glyph.Data");
    ASSERT_EQ(img.size(), 4u);
    EXPECT_EQ(img[0], 'B');
    const auto* b = o.find("Button1");
    ASSERT_NE(b, nullptr);
    EXPECT_EQ(b->num("Tag"), 3);
}

TEST(Dfm, WideStringsCountUtf16UnitsNotBytes) {
    std::vector<std::uint8_t> d = {'T', 'P', 'F', '0', 1, 'T', 1, 'F', 1, 'W', 18, 8, 0, 0, 0,
                                   'I', 0, 0x5f, 1, 0x31, 1, 'k', 0, 0xff, 0, 0xac, 0x20,
                                   0x34, 0xd8, 0x1e, 0xdd, 0, 0};
    EXPECT_EQ(parse_dfm(d).text("W"), "Işıkÿ€\U0001D11E");
    d[11] = 7;  // High surrogate at the declared end, even though the next bytes are a low surrogate.
    EXPECT_THROW(parse_dfm(d), std::runtime_error);
    d[11] = 8;
    d[28] = 0xdc;  // Unpaired low surrogate.
    EXPECT_THROW(parse_dfm(d), std::runtime_error);
}

TEST(ExeStrings, WrongBuildDoesNotExposeReadableLiteralAtV2Address) {
    // The v2 form prompt at 0x517a70 is a perfectly readable image path in v1.
    std::vector<char> pe(0x400);
    pe[0] = 'M'; pe[1] = 'Z'; pe[0x3c] = 0x40;
    pe[0x40] = 'P'; pe[0x41] = 'E'; pe[0x46] = 1; pe[0x54] = static_cast<char>(0xe0);
    pe[0x58] = 0x0b; pe[0x59] = 1; pe[0x76] = 0x40;  // PE32, base 0x400000
    pe[0x141] = 2; pe[0x145] = 0x7a; pe[0x146] = 0x11;  // size 0x200, RVA 0x117a00
    pe[0x149] = 2; pe[0x14d] = 2;  // raw size and file offset 0x200
    constexpr char path[] = "\\maps\\ihlal_isik.jpg";
    pe[0x26c] = sizeof(path) - 1;
    std::memcpy(pe.data() + 0x270, path, sizeof(path));
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto file = std::filesystem::temp_directory_path() / ("tto-dfm-" + std::to_string(stamp));
    std::ofstream out(file, std::ios::binary | std::ios::noreplace);
    ASSERT_TRUE(out);
    out.write(pe.data(), static_cast<std::streamsize>(pe.size()));
    out.close();
    const ExeStrings strings(file);
    std::filesystem::remove(file);
    ASSERT_TRUE(out);
    EXPECT_FALSE(strings.valid());
    EXPECT_FALSE(strings.ansi(0x517a70));
    EXPECT_EQ(strings.ansi_or(0x517a70, "Lütfen formu doldurun..."), "Lütfen formu doldurun...");
}

TEST(Dfm, EveryTruncationThrows) {
    const auto d = form();
    for (std::size_t n = 0; n + 1 < d.size(); ++n)
        EXPECT_THROW(parse_dfm(std::span(d.data(), n)), std::runtime_error) << n;
    std::vector<std::uint8_t> bad = {'M', 'Z', 0, 0};
    EXPECT_THROW(pe_rcdata(bad), std::runtime_error);
}

TEST(Dfm, RealExecutableForms) {
    const char* g = std::getenv("TTO_GAME_DIR");
    if (!g) GTEST_SKIP() << "TTO_GAME_DIR not set";
    GameFs fs(g);
    const auto res = pe_rcdata(read_file(fs.need("TrafikOyunu.exe")));
    ASSERT_TRUE(res.contains("TGIRISFORM"));
    const auto f = parse_dfm(res.at("TGIRISFORM"));
    const auto* b = f.find("SpeedButton10");
    ASSERT_NE(b, nullptr);
    EXPECT_EQ(b->text("Caption"), "Tamam");
    EXPECT_FALSE(b->image("Glyph.Data").empty());
    ASSERT_TRUE(res.contains("TFORMOYUN"));
    EXPECT_NO_THROW(parse_dfm(res.at("TFORMOYUN")));
    ASSERT_TRUE(res.contains("TFRMPLAYLISTER"));
    EXPECT_EQ(parse_dfm(res.at("TFRMPLAYLISTER")).text("Caption"), "Müzik Listesi Hazırlama");
}

TEST(ExeStrings, RealTurkishPromptsUseMatchingLayout) {
    const char* g = std::getenv("TTO_GAME_DIR");
    if (!g) GTEST_SKIP() << "TTO_GAME_DIR not set";
    const GameFs fs(g);
    const ExeStrings strings(fs.need("TrafikOyunu.exe"));
    if (!fs.find("Bolumler\\Diger\\billboard.smd")) {
        EXPECT_FALSE(strings.valid());
        EXPECT_FALSE(strings.ansi(0x517a70));
        EXPECT_EQ(strings.ansi_or(0x517a70, "Lütfen formu doldurun..."), "Lütfen formu doldurun...");
        return;
    }
    ASSERT_TRUE(strings.valid());
    EXPECT_EQ(strings.ansi_or(0x517a70, ""), "Lütfen formu doldurun...");
    EXPECT_EQ(strings.ansi_or(0x517ad8, ""), "Sürücü Listesi");
}
