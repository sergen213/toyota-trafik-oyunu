#include "data/userdata.hpp"

#include <charconv>
#include <cstring>
#include <format>
#include <stdexcept>

#include "core/fs.hpp"

namespace tto {
namespace {

int get32(const std::array<std::uint8_t, Profile::kSize>& r, std::size_t o) {
    return static_cast<int>(r[o] | r[o + 1] << 8 | r[o + 2] << 16 | static_cast<std::uint32_t>(r[o + 3]) << 24);
}
void put32(std::array<std::uint8_t, Profile::kSize>& r, std::size_t o, int v) {
    const auto u = static_cast<std::uint32_t>(v);
    for (int i = 0; i < 4; ++i) r[o + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(u >> (8 * i));
}
std::string getstr(const std::array<std::uint8_t, Profile::kSize>& r, std::size_t o, std::size_t cap) {
    const std::size_t n = std::min<std::size_t>(r[o], cap);
    return std::string(reinterpret_cast<const char*>(r.data() + o + 1), n);
}
void putstr(std::array<std::uint8_t, Profile::kSize>& r, std::size_t o, std::size_t cap, std::string_view cp) {
    const std::size_t n = std::min(cp.size(), cap);
    r[o] = static_cast<std::uint8_t>(n);
    std::memcpy(r.data() + o + 1, cp.data(), n);
}

}  // namespace

int Profile::id() const { return get32(raw, 0x00); }
void Profile::set_id(int v) { put32(raw, 0x00, v); }
std::string Profile::name() const { return cp1254_to_utf8(getstr(raw, 0x04, 50)); }
std::string Profile::surname() const { return cp1254_to_utf8(getstr(raw, 0x37, 50)); }
std::string Profile::city() const { return cp1254_to_utf8(getstr(raw, 0x6E, 50)); }
void Profile::set_name(std::string_view s) { putstr(raw, 0x04, 50, utf8_to_cp1254(s)); }
void Profile::set_surname(std::string_view s) { putstr(raw, 0x37, 50, utf8_to_cp1254(s)); }
void Profile::set_city(std::string_view s) { putstr(raw, 0x6E, 50, utf8_to_cp1254(s)); }
int Profile::age() const { return get32(raw, 0x6A); }
void Profile::set_age(int v) { put32(raw, 0x6A, v); }
int Profile::score() const { return get32(raw, 0xA1); }
void Profile::set_score(int v) { put32(raw, 0xA1, v); }
int Profile::unlocked() const { return get32(raw, 0xA6); }
void Profile::set_unlocked(int v) { put32(raw, 0xA6, v); }
std::string Profile::key() const { return getstr(raw, 0xAA, 100); }
void Profile::set_key(std::string_view k) { putstr(raw, 0xAA, 100, k); }

std::vector<Profile> parse_profiles(std::span<const std::uint8_t> d) {
    if (d.size() % Profile::kSize)
        throw std::runtime_error("UserData.dat: size " + std::to_string(d.size()) + " is not a multiple of 271");
    std::vector<Profile> out(d.size() / Profile::kSize);
    for (std::size_t i = 0; i < out.size(); ++i) {
        std::memcpy(out[i].raw.data(), d.data() + i * Profile::kSize, Profile::kSize);
        if (out[i].id() != static_cast<int>(i + 1))
            throw std::runtime_error("UserData.dat: invalid driver id at record " + std::to_string(i + 1));
    }
    return out;
}

std::vector<std::uint8_t> serialize_profiles(const std::vector<Profile>& ps) {
    std::vector<std::uint8_t> d;
    d.reserve(ps.size() * Profile::kSize);
    for (const auto& p : ps) d.insert(d.end(), p.raw.begin(), p.raw.end());
    return d;
}

std::string score_key(int total) {
    int digits = 0;
    for (int t = total; t > 0; t /= 10) digits += t % 10;
    const int check = (digits * 7 + 17) % 16;
    return std::format("{:04X}{:X}", static_cast<unsigned>(total), check);
}

void save_profile(std::vector<Profile>& all, Profile& p, int sessionTotal) {
    if (!p.raw[0x04]) return;
    if (p.id() == -1) {
        p.set_id(static_cast<int>(all.size()) + 1);
        all.push_back(p);  // the original writes new records without a key
        return;
    }
    if (p.id() < 1 || static_cast<std::size_t>(p.id()) > all.size())
        throw std::runtime_error("UserData.dat: invalid driver id " + std::to_string(p.id()));
    const std::string k = p.key();
    int stored = -1;
    if (k.size() >= 4) {
        const auto end = k.data() + 4;
        if (std::from_chars(k.data(), end, stored, 16).ptr != end) stored = -1;
    }
    if (stored < sessionTotal) p.set_key(score_key(sessionTotal));
    all[static_cast<std::size_t>(p.id() - 1)] = p;
}

Profile new_profile(std::string_view name, std::string_view surname, int age, std::string_view city) {
    Profile p;
    p.set_id(-1);
    p.set_name(name);
    p.set_surname(surname);
    p.set_age(age);
    p.set_city(city);
    p.set_score(0);
    p.set_licence(false);
    p.set_unlocked(1);
    return p;
}

}  // namespace tto
