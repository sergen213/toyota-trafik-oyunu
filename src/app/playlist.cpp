// Music list editor (TfrmPlaylister, DFM TFRMPLAYLISTER): folder browser with *.mp3 files on the
// left, the radio playlist on the right. The native port saves to <save dir>/playlist.m3u and
// never writes into the original install.
#include <algorithm>
#include <chrono>
#include <fstream>
#include <sstream>
#include <string_view>
#include <utility>

#include "app/app.hpp"
#include "core/log.hpp"

namespace tto {
namespace {
constexpr glm::vec2 kForm{144, 85};  // 736 x 597 client area centred on the 1024 x 768 canvas
constexpr glm::vec3 kFormBg{0.0f, 0.25f, 0.5f};  // Color = 8404992 (BGR 0x804000)
constexpr float kItem = 16;
struct Btn {
    const char* text;
    float x, y, w, h;
};
const Btn kBtns[] = {{"Yeni", 304, 560, 57, 25},  {"Yükle", 368, 560, 57, 25}, {"Ekle", 432, 560, 57, 25}, {"Çıkar", 496, 560, 57, 25},
                     {"Kaydet", 560, 560, 57, 25}, {"Kapat", 624, 560, 57, 25}, {"^", 688, 216, 41, 49},     {"v", 688, 272, 41, 49}};
const glm::vec4 kDirBox{8, 32, 289, 233}, kFileBox{8, 272, 289, 313}, kListBox{304, 8, 377, 545};
bool in(glm::vec2 p, glm::vec4 r) { return p.x >= r.x && p.y >= r.y && p.x < r.x + r.z && p.y < r.y + r.w; }

// M3U entries and UI labels are UTF-8 even on Windows.
#ifdef _WIN32
std::string path_text(const std::filesystem::path& path) {
    const auto s = path.u8string();
    return {reinterpret_cast<const char*>(s.data()), s.size()};
}
std::filesystem::path native_path(const std::string& s) { return std::u8string(s.begin(), s.end()); }
#else
const std::string& path_text(const std::filesystem::path& path) { return path.native(); }
std::filesystem::path native_path(const std::string& s) { return s; }
#endif

constexpr std::string_view clip_utf8(std::string_view s, std::size_t bytes, bool tail) {
    std::size_t cut = tail ? s.size() - bytes : bytes;
    while (cut > 0 && cut < s.size() && (s[cut] & 0xc0) == 0x80) {
        if (tail) ++cut;
        else --cut;
    }
    return tail ? s.substr(cut) : s.substr(0, cut);
}
static_assert(clip_utf8("Müzik", 2, false) == "M");
static_assert(clip_utf8("Müzik", 4, true) == "zik");
}  // namespace

void App::PlEditor::scan() {
    dirs = {".."};
    files.clear();
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator(dir, std::filesystem::directory_options::skip_permission_denied, ec)) {
        std::string n = path_text(e.path().filename());
        if (n.empty() || n[0] == '.') continue;
        if (e.is_directory(ec)) dirs.push_back(std::move(n));
        else if (to_lower_ascii(path_text(e.path().extension())) == ".mp3") files.push_back(std::move(n));
    }
    std::sort(dirs.begin() + 1, dirs.end());
    std::sort(files.begin(), files.end());
    dirSel = fileSel = -1;
    dirScroll = fileScroll = 0;
}

std::optional<std::filesystem::path> App::track_path(const std::string& entry) const {
    // Absolute native paths from the editor, or install-relative Windows paths (playlist\x.mp3).
    std::error_code ec;
    const auto path = native_path(entry);
    if (path.is_absolute() && std::filesystem::exists(path, ec)) return path;
    if (auto p = fs_->find(entry)) return p;
    const auto slash = entry.find_last_of("\\/");  // C:\...\playlist\x.mp3 from another machine
    if (slash != std::string::npos)
        if (auto p = fs_->find("playlist\\" + entry.substr(slash + 1))) return p;
    return std::nullopt;
}

void App::playlist_load() {
    std::string text;
    const auto own = userDataPath_.parent_path() / "playlist.m3u";
    try {
        if (std::filesystem::exists(own)) text = read_text(own);
        else if (auto pl = fs_->find("playlist.m3u")) text = cp1254_to_utf8(read_text(*pl));
    } catch (const std::exception& e) {
        log_warn("playlist: {}", e.what());
        return;
    }
    playlist_.clear();
    std::istringstream in(std::move(text));
    for (std::string l; std::getline(in, l);) {
        if (!l.empty() && l.back() == '\r') l.pop_back();
        if (!l.empty() && l[0] != '#' && l.find_first_of("\r\0", 0, 2) == std::string::npos)
            playlist_.push_back(std::move(l));
    }
}

bool App::playlist_save() {
    const auto own = userDataPath_.parent_path() / "playlist.m3u";
    std::error_code ec;
    if (std::filesystem::equivalent(own.parent_path(), fs_->root(), ec) || ec) return false;
    for (const auto& entry : pl_.list)
        if (entry.find_first_of("\r\n\0", 0, 3) != std::string::npos) return false;

    auto tmp = own;
    tmp += ".tmp." + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    std::ofstream f(tmp, std::ios::binary | std::ios::noreplace);
    if (!f) return false;
    for (const auto& entry : pl_.list) f << entry << "\r\n";
    f.close();
    if (f) std::filesystem::rename(tmp, own, ec);
    if (!f || ec) {
        std::filesystem::remove(tmp, ec);
        return false;
    }
    playlist_ = pl_.list;
    radioTrack_ = 0;
    return true;
}

void App::playlist_open() {
    pl_.list = playlist_;
    if (pl_.dir.empty()) {
        const char* h = SDL_GetUserFolder(SDL_FOLDER_HOME);
        pl_.dir = h ? std::filesystem::path(reinterpret_cast<const char8_t*>(h)) : std::filesystem::current_path();
        if (auto m = pl_.dir / "Music"; std::filesystem::is_directory(m)) pl_.dir = m;
    }
    pl_.scan();
    pl_.listSel = pl_.list.empty() ? -1 : 0;
    goto_screen(Screen::Playlist);
}

void App::playlist_wheel(float dy) {
    const glm::vec2 p = mouse_ - kForm;
    auto scroll = [&](float& s, std::size_t n, float h) { s = std::clamp(s - dy * 3, 0.0f, std::max(0.0f, static_cast<float>(n) - h / kItem)); };
    if (in(p, kDirBox)) scroll(pl_.dirScroll, pl_.dirs.size(), kDirBox.w);
    else if (in(p, kFileBox)) scroll(pl_.fileScroll, pl_.files.size(), kFileBox.w);
    else if (in(p, kListBox)) scroll(pl_.listScroll, pl_.list.size(), kListBox.w);
}

void App::playlist_click(glm::vec2 abs, bool) {
    const glm::vec2 p = abs - kForm;
    const bool dbl = clock_ - pl_.lastClick < 0.4 && glm::length(abs - pl_.lastPos) < 4;
    pl_.lastClick = clock_;
    pl_.lastPos = abs;
    auto row = [&](glm::vec4 box, float scroll) { return static_cast<int>((p.y - box.y - 2) / kItem + scroll); };
    auto add = [&](int i) {
        if (i < 0 || i >= static_cast<int>(pl_.files.size())) return;
        pl_.list.push_back(path_text(pl_.dir / native_path(pl_.files[static_cast<std::size_t>(i)])));
        pl_.listSel = static_cast<int>(pl_.list.size()) - 1;
    };
    if (in(p, kDirBox)) {
        const int i = row(kDirBox, pl_.dirScroll);
        if (i >= 0 && i < static_cast<int>(pl_.dirs.size())) {
            if (dbl && i == pl_.dirSel) {  // TDirectoryListBox: double click opens
                pl_.dir = i == 0 ? pl_.dir.parent_path() : pl_.dir / native_path(pl_.dirs[static_cast<std::size_t>(i)]);
                pl_.scan();
            } else {
                pl_.dirSel = i;
            }
        }
        return;
    }
    if (in(p, kFileBox)) {
        const int i = row(kFileBox, pl_.fileScroll);
        if (dbl && i == pl_.fileSel) add(i);  // flb1DblClick: add the file with its full path
        else if (i >= 0 && i < static_cast<int>(pl_.files.size())) pl_.fileSel = i;
        return;
    }
    if (in(p, kListBox)) {
        const int i = row(kListBox, pl_.listScroll);
        if (i >= 0 && i < static_cast<int>(pl_.list.size())) pl_.listSel = i;
        return;
    }
    for (int b = 0; b < 8; ++b) {
        const Btn& k = kBtns[b];
        if (!in(p, {k.x, k.y, k.w, k.h})) continue;
        const int sel = pl_.listSel;
        switch (b) {
            case 0: pl_.list.clear(); pl_.listSel = -1; break;  // Yeni
            case 1: playlist_load(); pl_.list = playlist_; pl_.listSel = -1; break;  // Yükle
            case 2: add(pl_.fileSel); break;  // Ekle
            case 3:  // Çıkar
                if (sel >= 0 && sel < static_cast<int>(pl_.list.size())) {
                    pl_.list.erase(pl_.list.begin() + sel);
                    pl_.listSel = std::min(sel, static_cast<int>(pl_.list.size()) - 1);
                }
                break;
            case 4:  // Kaydet (only when the list is not empty, as SpeedButton4Click)
                if (!pl_.list.empty())
                    message_box(playlist_save() ? "Müzik listesi kaydedildi." : "Müzik listesi kaydedilemedi.", "Bilgi");
                break;
            case 5: goto_screen(Screen::Main); break;  // Kapat
            case 6:  // move up (SpeedButton8Click)
                if (sel > 0) {
                    std::swap(pl_.list[static_cast<std::size_t>(sel)], pl_.list[static_cast<std::size_t>(sel - 1)]);
                    pl_.listSel = sel - 1;
                }
                break;
            case 7:  // move down (SpeedButton9Click)
                if (sel >= 0 && sel + 1 < static_cast<int>(pl_.list.size())) {
                    std::swap(pl_.list[static_cast<std::size_t>(sel)], pl_.list[static_cast<std::size_t>(sel + 1)]);
                    pl_.listSel = sel + 1;
                }
                break;
        }
        return;
    }
}

void App::playlist_draw() {
    using F = TextRenderer::Font;
    const glm::vec2 o = kForm;
    r_->quad(o.x - 3, o.y - 22, 742, 622, nullptr, {0.3f, 0.3f, 0.3f, 1});
    r_->quad(o.x - 2, o.y - 21, 740, 20, nullptr, {0.04f, 0.14f, 0.42f, 1});
    text_.draw("Müzik Listesi Hazırlama", o.x + 4, o.y - 19, F::UiBold, {1, 1, 1, 1});
    r_->quad(o.x, o.y, 736, 597, nullptr, glm::vec4(kFormBg, 1));
    std::string clipped;
    auto fit = [&](const std::string& s, float width, bool tail) -> const std::string& {
        if (text_.width(s, F::Ui) <= width) return s;
        std::size_t lo = 0, hi = s.size();
        while (hi - lo > 1) {
            const auto mid = lo + (hi - lo) / 2;
            clipped = clip_utf8(s, mid, tail);
            if (text_.width(clipped, F::Ui) <= width) lo = mid;
            else hi = mid;
        }
        clipped = clip_utf8(s, lo, tail);
        return clipped;
    };
    enum class Item { Directory, File, Track };
    auto box = [&](glm::vec4 b, const std::vector<std::string>& items, int sel, float scroll, Item kind) {
        r_->quad(o.x + b.x, o.y + b.y, b.z, b.w, nullptr, {0.5f, 0.5f, 0.5f, 1});
        r_->quad(o.x + b.x + 1, o.y + b.y + 1, b.z - 2, b.w - 2, nullptr, {1, 1, 1, 1});
        const int first = static_cast<int>(scroll), rows = static_cast<int>((b.w - 4) / kItem);
        const float nameWidth = b.z - 10 - (kind == Item::Directory ? text_.width("[]", F::Ui) : 0.0f);
        for (int i = first; i < static_cast<int>(items.size()) && i < first + rows; ++i) {
            const float y = o.y + b.y + 2 + kItem * static_cast<float>(i - first);
            if (i == sel) r_->quad(o.x + b.x + 2, y, b.z - 4, kItem, nullptr, {0, 0, 0.5f, 1});
            const auto& item = items[static_cast<std::size_t>(i)];
            const auto color = i == sel ? glm::vec4(1) : glm::vec4(0, 0, 0, 1);
            if (kind == Item::Directory && i > 0)
                text_.draw("[" + fit(item, nameWidth, false) + "]", o.x + b.x + 4, y, F::Ui, color);
            else
                text_.draw(fit(item, nameWidth, kind == Item::Track), o.x + b.x + 4, y, F::Ui, color);
        }
    };
    r_->quad(o.x + 8, o.y + 8, 289, 19, nullptr, {1, 1, 1, 1});  // dcb1 (drive combo): current folder
    text_.draw(fit(path_text(pl_.dir), 280, true), o.x + 11, o.y + 9, F::Ui, {0, 0, 0, 1});
    box(kDirBox, pl_.dirs, pl_.dirSel, pl_.dirScroll, Item::Directory);
    box(kFileBox, pl_.files, pl_.fileSel, pl_.fileScroll, Item::File);
    box(kListBox, pl_.list, pl_.listSel, pl_.listScroll, Item::Track);
    for (const auto& b : kBtns) {
        const bool hover = in(mouse_ - o, {b.x, b.y, b.w, b.h});
        r_->quad(o.x + b.x, o.y + b.y, b.w, b.h, nullptr, {0.4f, 0.4f, 0.4f, 1});
        r_->quad(o.x + b.x + 1, o.y + b.y + 1, b.w - 2, b.h - 2, nullptr, hover ? glm::vec4(1, 1, 0.85f, 1) : glm::vec4(0.9f, 0.9f, 0.88f, 1));
        text_.draw(b.text, o.x + b.x + b.w / 2, o.y + b.y + b.h / 2 - 8, F::Ui, {0, 0, 0, 1}, 2);
    }
}

}  // namespace tto
