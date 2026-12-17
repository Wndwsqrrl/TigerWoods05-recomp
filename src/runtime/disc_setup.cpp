// disc_setup.cpp - unpacks the player's disc image on the first start.
//
// The image's game partition is XDVDFS: a volume descriptor at sector 32 and
// directories that are binary trees of entries. An .xiso has only that
// partition; a full image has the video partition before it. default.xbe is
// written last, so a folder that has it is complete, and an interrupted copy
// carries on with the files still missing. (Android's is DiscImage.java.)

#include "disc_setup.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace {

constexpr const char *kTitle = "Tiger Woods PGA TOUR 2005", *kMain = "default.xbe";
constexpr uint64_t kSector = 2048, kBlock = 4u << 20;
constexpr char kMagic[] = "MICROSOFT*XBOX*MEDIA";
constexpr size_t kMagicSize = sizeof kMagic - 1;
constexpr uint64_t kStarts[] = {0, 0x18300000, 0x0FD90000, 0x02080000};

struct Error : std::runtime_error { using std::runtime_error::runtime_error; };
[[noreturn]] void damaged() { throw Error("That disc image is damaged or incomplete."); }

uint32_t le16(const char *p) { return static_cast<uint8_t>(p[0]) | static_cast<uint32_t>(static_cast<uint8_t>(p[1])) << 8; }
uint32_t le32(const char *p) { return le16(p) | le16(p + 2) << 16; }

std::string text_of(const fs::path &p) {
    const std::u8string s = p.u8string();
    return {s.begin(), s.end()};
}

bool is_main(const std::string &name) { return SDL_strcasecmp(name.c_str(), kMain) == 0; }

class Disc {
public:
    struct File { std::string path; uint64_t at, size; };
    std::vector<File> files;   // in disc order, default.xbe last

    explicit Disc(const fs::path &image) : in_(image, std::ios::binary | std::ios::ate) {
        if (!in_) throw Error("That file cannot be opened.");
        length_ = static_cast<uint64_t>(in_.tellg());
        std::vector<char> head;
        for (const uint64_t s : kStarts) {
            if (s + 33 * kSector > length_) continue;
            std::vector<char> b = read(s + 32 * kSector, kSector);
            if (std::memcmp(b.data(), kMagic, kMagicSize) || std::memcmp(&b[kSector - kMagicSize], kMagic, kMagicSize)) continue;
            base_ = s;
            head = std::move(b);
            break;
        }
        if (head.empty())
            throw Error(ps2() ? "That is a PlayStation 2 disc. This needs the Original Xbox version of the game."
                              : "That is not an Original Xbox disc image.");
        list(le32(&head[20]), le32(&head[24]));
        std::sort(files.begin(), files.end(), [](const File &a, const File &b) { return a.at < b.at; });
        const auto xbe = std::find_if(files.begin(), files.end(), [](const File &f) { return is_main(f.path); });
        if (xbe == files.end()) throw Error("That disc image has no game on it.");
        std::rotate(xbe, xbe + 1, files.end());
    }

    uint64_t total() const {
        uint64_t n = 0;
        for (const File &f : files) n += f.size;
        return n;
    }

    uint64_t main_hash() {
        uint64_t h = kTwFnvStart;
        const File &f = files.back();
        for (uint64_t at = 0; at < f.size; at += kBlock) {
            const std::vector<char> b = read(f.at + at, std::min(kBlock, f.size - at));
            h = tw_fnv1a(b.data(), b.size(), h);
        }
        return h;
    }

    static bool present(const fs::path &dir, const File &f) {
        std::error_code ec;
        return fs::is_regular_file(dir / f.path, ec) && fs::file_size(dir / f.path, ec) == f.size;
    }

    // False if stopped.
    bool unpack(const fs::path &dir, std::atomic<uint64_t> &done, const std::atomic<bool> &stop) {
        fs::create_directories(dir);
        uint64_t need = 64u << 20;   // left free for saves and shaders
        for (const File &f : files)
            if (!present(dir, f)) need += f.size;
        if (const uint64_t have = fs::space(dir).available; have < need) {
            char b[96];
            std::snprintf(b, sizeof b, "Not enough free space: another %.1f GB is needed.", static_cast<double>(need - have) / 1e9 + 0.05);
            throw Error(b);
        }
        for (const File &f : files) {
            if (stop) return false;
            if (present(dir, f)) {
                done += f.size;
                continue;
            }
            const fs::path out = dir / f.path;
            fs::path part = out;
            part += ".part";
            fs::create_directories(out.parent_path());
            {
                std::ofstream o(part, std::ios::binary | std::ios::trunc);
                for (uint64_t at = 0; at < f.size && o && !stop; at += kBlock) {
                    const std::vector<char> b = read(f.at + at, std::min(kBlock, f.size - at));
                    o.write(b.data(), static_cast<std::streamsize>(b.size()));
                    done += b.size();
                }
                o.close();
                std::error_code ec;
                if (stop) {
                    fs::remove(part, ec);
                    return false;
                }
                if (!o) {
                    fs::remove(part, ec);
                    throw Error("Cannot write " + text_of(out) + ".");
                }
            }
            fs::rename(part, out);
        }
        return true;
    }

private:
    std::ifstream in_;
    uint64_t length_ = 0, base_ = 0;

    std::vector<char> read(uint64_t at, uint64_t n) {
        if (at > length_ || n > length_ - at) damaged();
        std::vector<char> b(static_cast<size_t>(n));
        in_.clear();
        in_.seekg(static_cast<std::streamoff>(at));
        if (!in_.read(b.data(), static_cast<std::streamsize>(n))) throw Error("The disc image could not be read.");
        return b;
    }

    bool ps2() {
        if (length_ < 17 * kSector) return false;
        const std::vector<char> b = read(16 * kSector, kSector);
        return !std::memcmp(&b[1], "CD001", 5) && !std::memcmp(&b[8], "PLAYSTATION", 11);
    }

    // An entry: left and right child (in 4-byte units), sector, size,
    // attributes, name length, name.
    void list(uint32_t root, uint32_t root_size) {
        struct Dir { std::string prefix; uint32_t sector, size; };
        std::deque<Dir> dirs{{"", root, root_size}};
        std::set<uint32_t> seen_dirs;
        while (!dirs.empty()) {
            const Dir d = dirs.front();
            dirs.pop_front();
            if (!d.size) continue;
            if (d.size > 16u << 20 || !seen_dirs.insert(d.sector).second) damaged();
            const std::vector<char> b = read(base_ + d.sector * kSector, d.size);
            std::deque<size_t> todo{0};
            std::set<size_t> seen;
            while (!todo.empty()) {
                const size_t at = todo.front();
                todo.pop_front();
                if (at + 14 > b.size() || !seen.insert(at).second) damaged();
                const uint32_t left = le16(&b[at]), right = le16(&b[at + 2]);
                if (left == 0xFFFF) continue;   // padding: an empty directory
                if (left) todo.push_back(size_t{left} * 4);
                if (right && right != 0xFFFF) todo.push_back(size_t{right} * 4);
                const uint32_t sector = le32(&b[at + 4]), size = le32(&b[at + 8]);
                const size_t n = static_cast<uint8_t>(b[at + 13]);
                if (!n || at + 14 + n > b.size()) damaged();
                const std::string name(&b[at + 14], n);
                // One path element: nothing may land outside the folder.
                if (name == "." || name == ".." || name.find_first_of(std::string("/\\:\0", 4)) != std::string::npos) damaged();
                if (b[at + 12] & 0x10) {
                    dirs.push_back({d.prefix + name + "/", sector, size});
                    continue;
                }
                const uint64_t start = base_ + sector * kSector;
                if (start > length_ || size > length_ - start || files.size() > 100000) damaged();
                files.push_back({d.prefix + name, start, size});
            }
        }
    }
};

bool headless() {
    const char *v = std::getenv("RECOMP_HEADLESS");
    return v && *v && *v != '0';
}

// A message with one or two buttons; true for the first.
bool ask(SDL_MessageBoxFlags kind, const std::string &text, const char *yes, const char *no) {
    std::fprintf(stderr, "[SETUP] %s\n", text.c_str());
    if (headless()) return false;
    const SDL_MessageBoxButtonData b[] = {{SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, no},
                                          {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, yes}};
    const SDL_MessageBoxData m{kind, nullptr, kTitle, text.c_str(), 2, b, nullptr};
    int hit = 0;
    return SDL_ShowMessageBox(&m, &hit) && hit == 1;
}

struct Picked {
    std::mutex mu;
    std::atomic<bool> done{false};
    std::string path;   // empty: cancelled
    bool failed = false;
};
void SDLCALL on_picked(void *user, const char *const *list, int) {
    auto &p = *static_cast<Picked *>(user);
    {
        std::lock_guard lk(p.mu);
        if (!list) p.failed = true;
        else if (*list) p.path = *list;
    }
    p.done = true;
}

fs::path pick() {
    static const SDL_DialogFileFilter filters[] = {{"Xbox disc image", "iso;xiso"}, {"All files", "*"}};
    static Picked p;   // outlives a late answer
    p.done = p.failed = false;
    p.path.clear();
    SDL_ShowOpenFileDialog(on_picked, &p, nullptr, filters, 2, nullptr, false);
    while (!p.done) {
        SDL_PumpEvents();
        SDL_Delay(15);
    }
    std::lock_guard lk(p.mu);
    if (p.failed)
        ask(SDL_MESSAGEBOX_ERROR, "This system has no file window. Put your .iso or .xiso next to the program and start it again.",
            "OK", "Quit");
    return p.path.empty() ? fs::path() : fs::path(std::u8string(p.path.begin(), p.path.end()));
}

void draw(SDL_Renderer *r, uint64_t done, uint64_t total) {
    const float at = total ? static_cast<float>(static_cast<double>(done) / static_cast<double>(total)) : 0.0f;
    char line[96];
    std::snprintf(line, sizeof line, "%d%%   %.1f of %.1f GB", static_cast<int>(at * 100), static_cast<double>(done) / 1e9,
                  static_cast<double>(total) / 1e9);
    SDL_SetRenderDrawColor(r, 15, 61, 38, 255);
    SDL_RenderClear(r);
    SDL_SetRenderDrawColor(r, 255, 255, 255, 255);
    SDL_SetRenderScale(r, 2, 2);
    SDL_RenderDebugText(r, 20, 18, "Unpacking your game...");
    SDL_RenderDebugText(r, 20, 62, line);
    SDL_SetRenderScale(r, 1, 1);
    SDL_RenderDebugText(r, 40, 168, "This is done once. Close this window to stop; it carries on next time.");
    const SDL_FRect box{40, 76, 560, 30}, bar{44, 80, 552 * at, 22};
    SDL_RenderRect(r, &box);
    SDL_SetRenderDrawColor(r, 242, 194, 48, 255);
    SDL_RenderFillRect(r, &bar);
    SDL_RenderPresent(r);
}

// Unpacks on a thread while this one keeps a window up. False if stopped.
bool unpack(Disc &disc, const fs::path &dir) {
    std::atomic<uint64_t> done{0};
    std::atomic<bool> stop{false}, over{false};
    bool ok = false;
    std::string error;
    SDL_Window *w = nullptr;
    SDL_Renderer *r = nullptr;
    if (!headless()) SDL_CreateWindowAndRenderer(kTitle, 640, 200, 0, &w, &r);
    if (r) SDL_SetRenderVSync(r, 1);
    const uint64_t total = disc.total();
    std::thread t([&] {
        try {
            ok = disc.unpack(dir, done, stop);
        } catch (const std::exception &e) {
            error = e.what();
        }
        over = true;
    });
    for (int last = -1; !over;) {
        for (SDL_Event ev; w && SDL_PollEvent(&ev);)
            if (ev.type == SDL_EVENT_QUIT || ev.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED ||
                (ev.type == SDL_EVENT_KEY_DOWN && ev.key.key == SDLK_ESCAPE)) stop = true;
        if (r) draw(r, done, total);
        if (const int now = static_cast<int>(done * 10 / std::max<uint64_t>(total, 1)); now != last)
            std::printf("[SETUP] %d%%\n", (last = now) * 10);
        SDL_Delay(30);
    }
    t.join();
    if (r) SDL_DestroyRenderer(r);
    if (w) SDL_DestroyWindow(w);
    if (!error.empty()) throw Error(error);
    return ok;
}

// The image's game into dir. False if the player stopped or declined.
bool install(const fs::path &image, const fs::path &dir) {
    std::printf("[SETUP] %s -> %s\n", text_of(image).c_str(), text_of(dir).c_str());
    Disc disc(image);
    if (disc.main_hash() != kTwXbeHash &&
        !ask(SDL_MESSAGEBOX_WARNING, "This is not the North American (NTSC-U) disc this was made for, or it was modified. "
                                     "The game will probably crash.\n\nUnpack it anyway?", "Unpack", "Cancel")) return false;
    return unpack(disc, dir);
}

// The game's own image among those next to the program.
fs::path nearby() {
    std::error_code ec;
    for (const auto &e : fs::directory_iterator(fs::current_path(ec), ec)) {
        std::string ext = text_of(e.path().extension());
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if ((ext != ".iso" && ext != ".xiso") || !e.is_regular_file(ec)) continue;
        try {
            if (Disc(e.path()).main_hash() == kTwXbeHash) return e.path();
        } catch (const std::exception &) {   // another disc
        }
    }
    return {};
}

}  // namespace

uint64_t tw_fnv1a(const void *data, size_t n, uint64_t h) {
    const auto *p = static_cast<const uint8_t *>(data);
    for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 0x100000001B3ull;
    return h;
}

bool tw_disc_setup(const fs::path &game_dir, const fs::path &given) {
    const bool video = !headless() && SDL_InitSubSystem(SDL_INIT_VIDEO);
    fs::path image = given.empty() ? nearby() : given;
    bool ok = false;
    std::string why;
    for (;;) {
        if (image.empty()) {
            const std::string text =
                (why.empty() ? std::string() : why + "\n\n") +
                "Choose the disc image of your own Original Xbox copy of the game (North American): an .iso or .xiso file.\n\n"
                "It is unpacked once, into\n" + text_of(game_dir) + "\nand takes about 3 GB.";
            if (!ask(why.empty() ? SDL_MESSAGEBOX_INFORMATION : SDL_MESSAGEBOX_WARNING, text, "Choose disc image", "Quit")) break;
            why.clear();
            image = pick();
            if (image.empty()) continue;
        }
        try {
            ok = install(image, game_dir);
            if (ok) break;
            why = "Stopped. Choose the same image again to carry on from there.";
        } catch (const std::exception &e) {
            why = e.what();
        }
        image.clear();
    }
    if (video) SDL_QuitSubSystem(SDL_INIT_VIDEO);
    return ok;
}
