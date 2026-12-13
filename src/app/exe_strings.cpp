#include "app/exe_strings.hpp"

#include <stdexcept>
#include <utility>

#include "core/fs.hpp"

namespace tto {
namespace {
std::uint32_t rd32(std::span<const std::uint8_t> d, std::size_t o) {
    if (o + 4 > d.size()) return 0;
    return d[o] | d[o + 1] << 8 | d[o + 2] << 16 | static_cast<std::uint32_t>(d[o + 3]) << 24;
}
std::uint16_t rd16(const std::vector<std::uint8_t>& d, std::size_t o) {
    if (o + 2 > d.size()) return 0;
    return static_cast<std::uint16_t>(d[o] | d[o + 1] << 8);
}
}  // namespace

ExeStrings::ExeStrings(const std::filesystem::path& exe) {
    try {
        d_ = read_file(exe);
    } catch (const std::runtime_error&) {
        return;
    }
    if (d_.size() < 0x200 || d_[0] != 'M' || d_[1] != 'Z') return;
    const std::size_t pe = rd32(d_, 0x3C);
    if (pe > d_.size() - 0xF8 || rd32(d_, pe) != 0x4550 || rd16(d_, pe + 24) != 0x10B) return;
    const std::uint16_t nsec = rd16(d_, pe + 6), optSize = rd16(d_, pe + 20);
    base_ = rd32(d_, pe + 24 + 28);
    std::size_t s = pe + 24 + optSize;
    if (optSize < 32 || s > d_.size() || nsec > (d_.size() - s) / 40) return;
    for (int i = 0; i < nsec; ++i, s += 40) {
        const auto raw = rd32(d_, s + 20), size = rd32(d_, s + 16);
        if (raw > d_.size() || size > d_.size() - raw) {
            secs_.clear();
            return;
        }
        if (size) secs_.push_back({rd32(d_, s + 12), raw, size});
    }
    // In v1 even well-formed literals at v2 addresses can have unrelated meanings.
    if (ansi(exe_va::kLoaderTitle) != "Harita Yükleniyor") secs_.clear();
}

std::span<const std::uint8_t> ExeStrings::section_tail(std::uint32_t va) const {
    if (va < base_) return {};
    const std::uint32_t rva = va - base_;
    for (const auto& s : secs_)
        if (rva >= s.va && rva - s.va < s.rsize)
            return std::span(d_).subspan(s.raw, s.rsize).subspan(rva - s.va);
    return {};
}

std::optional<std::string> ExeStrings::ansi(std::uint32_t va) const {
    if (va < 4) return std::nullopt;
    const auto bytes = section_tail(va - 4);
    const auto n = rd32(bytes, 0);
    if (!n || n > 4096 || 4 + n >= bytes.size() || bytes[4 + n]) return std::nullopt;
    return cp1254_to_utf8({reinterpret_cast<const char*>(bytes.data() + 4), n});
}

std::string ExeStrings::ansi_or(std::uint32_t va, std::string_view fb) const {
    if (auto s = ansi(va)) return std::move(*s);
    return std::string(fb);
}

std::string ExeStrings::short_or(std::uint32_t va, std::string_view fb) const {
    const auto bytes = section_tail(va);
    if (bytes.empty() || !bytes[0] || bytes[0] >= bytes.size()) return std::string(fb);
    return cp1254_to_utf8({reinterpret_cast<const char*>(bytes.data() + 1), bytes[0]});
}

std::string ExeStrings::pchar_or(std::uint32_t va, std::string_view fb) const {
    const auto bytes = section_tail(va);
    std::size_t n = 0;
    while (n < bytes.size() && n < 4096 && bytes[n]) ++n;
    if (!n || n == bytes.size() || bytes[n]) return std::string(fb);
    return cp1254_to_utf8({reinterpret_cast<const char*>(bytes.data()), n});
}

}  // namespace tto
