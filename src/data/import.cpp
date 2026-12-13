#include "data/import.hpp"

#include <archive.h>
#include <archive_entry.h>

#ifdef __linux__
#include <fcntl.h>
#include <cerrno>
#include <cstdio>
#endif

#include <fstream>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include "core/fs.hpp"
#include "data/validate.hpp"

namespace tto {
namespace fs = std::filesystem;
namespace {

// "…/program files/ToyotaSA/Toyota Trafik Oyunu[ v2]" prefix of a setup-media path, if any.
std::optional<fs::path> game_root(const fs::path& rel) {
    const std::vector<fs::path> c(rel.begin(), rel.end());
    for (size_t i = 0; i + 2 < c.size(); ++i)
        if (to_lower_ascii(c[i].string()) == "program files" && to_lower_ascii(c[i + 1].string()) == "toyotasa" &&
            to_lower_ascii(c[i + 2].string()).starts_with("toyota trafik oyunu")) {
            fs::path r;
            for (size_t j = 0; j <= i + 2; ++j) r /= c[j];
            return r;
        }
    return std::nullopt;
}

// v2 (Kurulum2, "Toyota Trafik Oyunu v2") wins over v1.
fs::path pick(const std::set<fs::path>& roots, const fs::path& source) {
    if (roots.empty()) throw std::runtime_error("no 'program files/ToyotaSA/Toyota Trafik Oyunu' folder in " + source.string());
    for (const auto& r : roots)
        if (to_lower_ascii(r.filename().string()).ends_with("v2")) return r;
    return *roots.begin();
}

using Archive = std::unique_ptr<archive, decltype(&archive_read_free)>;

[[noreturn]] void archive_failure(archive* a, const fs::path& file, const char* operation) {
    const char* message = archive_error_string(a);
    throw std::runtime_error(file.string() + ": " + operation + ": " + (message ? message : "unknown archive error"));
}

archive_entry* next_header(archive* a, const fs::path& file) {
    archive_entry* e;
    const int rc = archive_read_next_header(a, &e);
    if (rc == ARCHIVE_EOF) return nullptr;
    if (rc != ARCHIVE_OK) archive_failure(a, file, "archive header");
    return e;
}

Archive open_archive(const fs::path& file) {
    Archive a(archive_read_new(), &archive_read_free);
    archive_read_support_format_all(a.get());
    archive_read_support_filter_all(a.get());
#ifdef _WIN32
    const int rc = archive_read_open_filename_w(a.get(), file.c_str(), 1 << 16);
#else
    const int rc = archive_read_open_filename(a.get(), file.c_str(), 1 << 16);
#endif
    if (rc != ARCHIVE_OK) archive_failure(a.get(), file, "open");
    return a;
}

fs::path entry_path(archive_entry* e) {
    const char* p = archive_entry_pathname_utf8(e);
    if (!p) p = archive_entry_pathname(e);
    return fs::path(reinterpret_cast<const char8_t*>(p ? p : "")).relative_path();
}

void extract_archive(const fs::path& file, const fs::path& out) {
    std::set<fs::path> roots;
    {
        Archive a = open_archive(file);
        while (auto* e = next_header(a.get(), file))
            if (auto r = game_root(entry_path(e))) roots.insert(*r);
    }
    const fs::path root = pick(roots, file);
    Archive a = open_archive(file);
    std::vector<char> buf(1 << 16);
    while (auto* e = next_header(a.get(), file)) {
        if (archive_entry_filetype(e) != AE_IFREG) continue;
        const fs::path rel = entry_path(e).lexically_normal().lexically_relative(root);
        if (rel.empty() || *rel.begin() == ".." || rel.has_root_path()) continue;  // outside the game tree (or a traversal)
        const fs::path target = out / rel;
        fs::create_directories(target.parent_path());
        std::ofstream os(target, std::ios::binary);
        for (la_ssize_t n; (n = archive_read_data(a.get(), buf.data(), buf.size())) != 0;) {
            if (n < 0) archive_failure(a.get(), file, "archive data");
            os.write(buf.data(), n);
        }
        os.close();
        if (!os) throw std::runtime_error("cannot write " + target.string());
    }
}

bool inside(const fs::path& path, const fs::path& parent) {
    const auto rel = fs::weakly_canonical(fs::absolute(path)).lexically_relative(fs::weakly_canonical(fs::absolute(parent)));
    return !rel.empty() && *rel.begin() != "..";
}

void copy_folder(const fs::path& dir, const fs::path& out) {
    std::set<fs::path> roots;
    // The tree sits at most at <CD>/Kurulum2/program files/ToyotaSA/<game>; don't walk a whole disk.
    for (auto it = fs::recursive_directory_iterator(dir, fs::directory_options::skip_permission_denied); it != fs::end(it); ++it) {
        if (it.depth() >= 3) it.disable_recursion_pending();
        if (it->is_directory() && !it->is_symlink())
            if (auto r = game_root(it->path().lexically_relative(dir))) roots.insert(*r);
    }
    const auto root = dir / pick(roots, dir);
    if (inside(out, root)) throw std::runtime_error("cannot import into the source game folder");
    fs::copy(root, out, fs::copy_options::recursive | fs::copy_options::skip_symlinks);
}

struct Staging {
    fs::path path;
    ~Staging() {
        std::error_code ec;
        if (!path.empty()) fs::remove_all(path, ec);
    }
};

void replace_game(Staging& stage, const fs::path& dest) {
    const auto next = stage.path / "new";
    if (!fs::exists(dest)) {
        fs::rename(next, dest);
        return;
    }
#ifdef __linux__
    if (::renameat2(AT_FDCWD, next.c_str(), AT_FDCWD, dest.c_str(), RENAME_EXCHANGE) == 0) return;
    if (errno != ENOSYS && errno != EINVAL && errno != EOPNOTSUPP)
        throw fs::filesystem_error("cannot exchange game folders", next, dest, {errno, std::generic_category()});
#endif
    const auto old = stage.path / "previous";
    fs::rename(dest, old);
    std::error_code ec;
    fs::rename(next, dest, ec);
    if (ec) {
        std::error_code restore;
        fs::rename(old, dest, restore);
        if (restore) {
            stage.path.clear();  // The only copy of the previous installation is still here.
            throw fs::filesystem_error("restore failed; previous installation retained", old, restore);
        }
        throw fs::filesystem_error("cannot install game", next, dest, ec);
    }
}

}  // namespace

void import_game(const fs::path& source, const fs::path& dest) {
    if (dest.empty() || inside(source, dest)) throw std::runtime_error("cannot replace the source media");
    if (fs::exists(dest) && !fs::is_directory(dest)) throw std::runtime_error("import destination is not a directory");
    if (dest.has_parent_path()) fs::create_directories(dest.parent_path());
    const auto scratch = dest.parent_path() / ("game.import-" + std::to_string(std::random_device{}()));
    if (!fs::create_directory(scratch)) throw std::runtime_error("cannot create import staging folder");
    Staging stage{scratch};
    const auto next = stage.path / "new";
    if (fs::is_directory(source)) copy_folder(source, next);
    else extract_archive(source, next);
    const auto report = validate_game_dir(GameFs(next));
    if (!report.ok()) throw std::runtime_error(report.text());
    replace_game(stage, dest);
}

}  // namespace tto
