// File Manager: browse the SD card, copy / move / delete / rename and edit text files line by line.
// Own UI on top of the Breeze framework (nanovg + libnx), no other Breeze menus are used.
#include "air.hpp"
#include "ui_util.hpp"
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cerrno>
#include <cstdarg>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>
#include <usbhsfs.h>

namespace air {
    u64 PadButtonsDown();
    u64 PadButtonsHeld();
    void ScreenSize(u32 *w, u32 *h);
    bool requestKeyboardLine(const char *header, const char *sub, const char *initial, char *out, size_t maxLength);

    extern char g_nro_path[512];  // set in main()

    namespace {
        // <nro folder>/debug.log (falls back to /switch/FileManager)
        std::string nro_dir() {
            std::string p = g_nro_path;
            if (p.compare(0, 5, "sdmc:") == 0) p = p.substr(5);
            const size_t sl = p.find_last_of('/');
            if (p.empty() || p[0] != '/' || sl == std::string::npos || sl == 0) return "/switch/FileManager";
            return p.substr(0, sl);
        }
        void dlog(const char *fmt, ...) {
            static const std::string path = nro_dir() + "/debug.log";
            FILE *f = fopen(path.c_str(), "ab");
            if (!f) return;
            va_list a;
            va_start(a, fmt);
            vfprintf(f, fmt, a);
            va_end(a);
            fputc('\n', f);
            fclose(f);
        }
        const char *const kFont = "switch-standard";
        constexpr float kW = 1280.0f, kH = 720.0f;

        // ---- helpers ------------------------------------------------------------------------------
        // Paths on the SD card start with "/", paths on a USB drive with its mount name ("ums0:/").
        size_t root_len(const std::string &p) {
            const size_t c = p.find(':'), sl = p.find('/');
            if (c != std::string::npos && (sl == std::string::npos || c < sl)) return std::min(p.size(), c + 2);
            return 1;
        }
        bool is_root(const std::string &p) { return p.size() <= root_len(p); }
        bool on_usb(const std::string &p) { return root_len(p) > 1; }
        std::string join(const std::string &dir, const std::string &name) {
            if (dir.empty()) return "/" + name;
            if (dir.back() == '/') return dir + name;
            return dir + "/" + name;
        }
        std::string parent_of(const std::string &p) {
            const size_t rl = root_len(p);
            if (p.size() <= rl) return p;
            const size_t s = p.find_last_of('/');
            if (s == std::string::npos || s < rl) return p.substr(0, rl);
            return p.substr(0, s);
        }
        std::string base_of(const std::string &p) {
            const size_t s = p.find_last_of('/');
            return s == std::string::npos ? p : p.substr(s + 1);
        }
        bool exists(const std::string &p) {
            struct stat st;
            return stat(p.c_str(), &st) == 0;
        }
        bool is_dir(const std::string &p) {
            struct stat st;
            if (stat(p.c_str(), &st) == 0) return S_ISDIR(st.st_mode);
            if (is_root(p)) {  // the top of a drive often has no stat(), opening it is the real test
                DIR *d = opendir(p.c_str());
                if (d) { closedir(d); return true; }
            }
            return false;
        }
        std::string lower(std::string s) {
            for (auto &c : s) c = (char)tolower((unsigned char)c);
            return s;
        }
        std::string ext_of(const std::string &name) {
            const size_t d = name.find_last_of('.');
            if (d == std::string::npos || d == 0) return "";
            return lower(name.substr(d + 1));
        }
        bool is_text_ext(const std::string &e) {
            static const char *const k[] = {"txt", "ini", "toml", "cfg", "conf", "config", "json", "xml", "yml", "yaml", "log", "md", "csv", "lua", "py", "c",
                                            "h", "cpp", "hpp", "cc", "cs", "js", "ts", "sh", "bat", "cmd", "html", "htm", "css", "properties", "env", "lst",
                                            "list", "tsv", "sql", "rc", "inf", "reg", "ps1", "gitignore", "cht", "pchtxt", "asm", "s", "mk", "cmake", "rs",
                                            "go", "java", "kt", "swift", "php", "rb", "pl", "tex", "srt", "ass", "vtt", "lng", "lang", "dat_txt"};
            for (const char *x : k)
                if (e == x) return true;
            return false;
        }
        std::string fmt_size(u64 b) {
            char t[32];
            if (b < 1024) snprintf(t, sizeof(t), "%llu B", (unsigned long long)b);
            else if (b < 1024ULL * 1024) snprintf(t, sizeof(t), "%.1f KB", b / 1024.0);
            else if (b < 1024ULL * 1024 * 1024) snprintf(t, sizeof(t), "%.1f MB", b / 1048576.0);
            else snprintf(t, sizeof(t), "%.2f GB", b / 1073741824.0);
            return t;
        }
        std::string fmt_date(time_t t) {
            if (t <= 0) return "";
            struct tm tmv;
            struct tm *p = localtime(&t);
            if (!p) return "";
            tmv = *p;
            char b[32];
            strftime(b, sizeof(b), "%Y-%m-%d %H:%M", &tmv);
            return b;
        }
        std::string unique_path(const std::string &dir, const std::string &name, bool dir_item) {
            std::string p = join(dir, name);
            if (!exists(p)) return p;
            std::string stem = name, ext;
            if (!dir_item) {
                const size_t d = name.find_last_of('.');
                if (d != std::string::npos && d != 0) { stem = name.substr(0, d); ext = name.substr(d); }
            }
            for (int i = 1; i < 10000; i++) {
                p = join(dir, stem + " (" + std::to_string(i) + ")" + ext);
                if (!exists(p)) return p;
            }
            return p;
        }
        // True when pasting src onto dst would overwrite something: a file with the same name, or a folder that
        // holds a file with the same relative name. Two folders with the same name alone are only merged.
        bool has_conflict(const std::string &src, const std::string &dst) {
            if (!exists(dst)) return false;
            if (!(is_dir(src) && is_dir(dst))) return true;
            DIR *d = opendir(src.c_str());
            if (!d) return false;
            bool c = false;
            struct dirent *e;
            while (!c && (e = readdir(d)) != nullptr) {
                if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
                c = has_conflict(join(src, e->d_name), join(dst, e->d_name));
            }
            closedir(d);
            return c;
        }
        bool name_ok(const char *n) {
            if (!n[0]) return false;
            if (!strcmp(n, ".") || !strcmp(n, "..")) return false;
            return !strpbrk(n, "/\\:*?\"<>|");
        }
        // Skips to the first byte of the code point at least `col` code points from the start.
        size_t utf8_offset(const std::string &s, size_t col) {
            size_t i = 0;
            while (col > 0 && i < s.size()) {
                i++;
                while (i < s.size() && ((unsigned char)s[i] & 0xC0) == 0x80) i++;
                col--;
            }
            return i;
        }

        // ---- drawing helpers ----------------------------------------------------------------------
        void text(NVGcontext *vg, float x, float y, float size, NVGcolor c, const char *s, int align = NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE) {
            nvgFontFace(vg, kFont);
            nvgFontSize(vg, size);
            nvgTextAlign(vg, align);
            nvgFillColor(vg, c);
            nvgText(vg, x, y, s, nullptr);
        }
        void clip_text(NVGcontext *vg, float x, float y, float w, float size, NVGcolor c, const char *s) {
            nvgSave(vg);
            nvgScissor(vg, x, y - size, w, size * 2.0f);
            text(vg, x, y, size, c, s);
            nvgRestore(vg);
        }
        void panel_bg(NVGcontext *vg) {
            NVGpaint p = nvgLinearGradient(vg, 0, 0, 0, kH, nvgRGB(30, 33, 44), nvgRGB(14, 15, 21));
            nvgBeginPath(vg);
            nvgRect(vg, 0, 0, kW, kH);
            nvgFillPaint(vg, p);
            nvgFill(vg);
        }
        void line(NVGcontext *vg, float y) {
            nvgBeginPath(vg);
            nvgRect(vg, 30, y, kW - 60, 1.5f);
            nvgFillColor(vg, nvgRGBA(255, 255, 255, 45));
            nvgFill(vg);
        }
        void select_bar(NVGcontext *vg, float x, float y, float w, float h, u64 ns) {
            const float t = 0.5f + 0.5f * sinf((float)(ns / 1000000ULL % 2000) / 2000.0f * 6.2831853f);
            NVGpaint p = nvgLinearGradient(vg, x, y, x + w, y, nvgRGB(83, 71, 185), nvgRGB((unsigned char)(50 + 30 * t), (unsigned char)(130 + 30 * t), 220));
            nvgBeginPath(vg);
            nvgRoundedRect(vg, x, y, w, h, 8.0f);
            nvgFillPaint(vg, p);
            nvgFill(vg);
        }
        void draw_folder_icon(NVGcontext *vg, float x, float y) {
            nvgBeginPath(vg);
            nvgRoundedRect(vg, x, y + 4, 18, 8, 3);
            nvgFillColor(vg, nvgRGB(224, 163, 46));
            nvgFill(vg);
            nvgBeginPath(vg);
            nvgRoundedRect(vg, x, y + 8, 36, 24, 4);
            nvgFillColor(vg, nvgRGB(247, 192, 74));
            nvgFill(vg);
        }
        void draw_file_icon(NVGcontext *vg, float x, float y, bool is_text) {
            nvgBeginPath(vg);
            nvgRoundedRect(vg, x + 6, y, 24, 32, 3);
            nvgFillColor(vg, is_text ? nvgRGB(120, 170, 235) : nvgRGB(190, 195, 205));
            nvgFill(vg);
            if (is_text) {
                for (int i = 0; i < 4; i++) {
                    nvgBeginPath(vg);
                    nvgRect(vg, x + 10, y + 8 + i * 6, 16, 2);
                    nvgFillColor(vg, nvgRGB(245, 248, 255));
                    nvgFill(vg);
                }
            }
        }

        struct Repeat {
            int cnt = 0;
            bool step(bool down, bool held) {
                if (down) { cnt = 0; return true; }
                if (held) { cnt++; return cnt > 18 && (cnt % 3 == 0); }
                cnt = 0;
                return false;
            }
        };

        void show_message(const char *title, const std::string &msg) {
            dlog("message: %s - %s", title, msg.c_str());
            ChangeMenu(std::make_shared<MessageMenu>(get_current_menu(), title, msg.c_str()));
        }

        // ---- popup list (options, confirmations) ---------------------------------------------------
        class PopupMenu : public Menu {
            std::string m_title;
            std::vector<std::string> m_msg;
            std::vector<std::string> m_items;
            std::vector<bool> m_enabled;
            std::function<void(int)> m_done;
            int m_cur = 0;
            Repeat m_up, m_down;
            bool horiz() const { return m_items.size() >= 2 && m_items.size() <= 3; }  // confirmations: side by side, Cancel first (left)  // confirmations: buttons side by side

           public:
            PopupMenu(std::shared_ptr<Menu> prev, std::string title, std::vector<std::string> msg, std::vector<std::string> items,
                      std::vector<bool> enabled, std::function<void(int)> done)
                : Menu(prev), m_title(std::move(title)), m_msg(std::move(msg)), m_items(std::move(items)), m_enabled(std::move(enabled)),
                  m_done(std::move(done)) {
                m_enabled.resize(m_items.size(), true);
                while (m_cur < (int)m_items.size() - 1 && !m_enabled[m_cur]) m_cur++;
            }
            void move(int d) {
                const int n = (int)m_items.size();
                if (n == 0) return;
                for (int i = 0; i < n; i++) {
                    m_cur = (m_cur + d + n) % n;
                    if (m_enabled[m_cur]) break;
                }
            }
            virtual void Update(u64 ns) override {
                const u64 kd = PadButtonsDown(), kh = PadButtonsHeld();
                const u64 pv = horiz() ? HidNpadButton_Left : HidNpadButton_Up;
                const u64 nx = horiz() ? HidNpadButton_Right : HidNpadButton_Down;
                if (m_up.step(kd & pv, kh & pv)) move(-1);
                if (m_down.step(kd & nx, kh & nx)) move(1);
                if (kd & HidNpadButton_B) {
                    auto f = m_done;
                    ReturnToPreviousMenu();
                    if (f) f(-1);
                    return;
                }
                if ((kd & HidNpadButton_A) && m_cur < (int)m_items.size() && m_enabled[m_cur]) {
                    auto f = m_done;
                    const int c = m_cur;
                    ReturnToPreviousMenu();
                    if (f) f(c);
                }
            }
            virtual void Draw(NVGcontext *vg, u64 ns) override {
                if (m_prev_menu) m_prev_menu->Draw(vg, ns);
                nvgBeginPath(vg);
                nvgRect(vg, 0, 0, kW, kH);
                nvgFillColor(vg, nvgRGBA(0, 0, 0, 150));
                nvgFill(vg);
                const float rowh = 46.0f;
                float w = 560.0f;
                if (horiz()) {  // wide enough for the longest label on every button
                    size_t longest = 0;
                    for (auto &i : m_items) longest = std::max(longest, i.size());
                    w = std::min(1180.0f, std::max(560.0f, (float)m_items.size() * ((float)longest * 14.0f + 48.0f) + 36.0f));
                }
                const float msgh = m_msg.empty() ? 0.0f : m_msg.size() * 30.0f + 10.0f;
                const float visible = horiz() ? 1.0f : std::min<float>((float)m_items.size(), 9.0f);
                const float h = 74.0f + msgh + visible * rowh + 16.0f;
                const float x = kW / 2 - w / 2, y = kH / 2 - h / 2;
                nvgBeginPath(vg);
                nvgRoundedRect(vg, x, y, w, h, 14.0f);
                nvgFillColor(vg, nvgRGB(36, 39, 52));
                nvgFill(vg);
                nvgBeginPath(vg);
                nvgRoundedRect(vg, x + 0.5f, y + 0.5f, w - 1.0f, h - 1.0f, 14.0f);
                nvgStrokeColor(vg, nvgRGBA(255, 255, 255, 60));
                nvgStrokeWidth(vg, 1.5f);
                nvgStroke(vg);
                text(vg, x + w / 2, y + 36, 28, nvgRGB(255, 255, 255), m_title.c_str(), NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
                float yy = y + 74;
                for (auto &m : m_msg) {
                    text(vg, x + w / 2, yy + 14, 20, nvgRGB(200, 205, 220), m.c_str(), NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
                    yy += 30;
                }
                if (!m_msg.empty()) yy += 10;
                if (horiz()) {
                    const int n = (int)m_items.size();
                    const float gap = 14.0f, bw = (w - 36.0f - gap * (n - 1)) / n;
                    for (int i = 0; i < n; i++) {
                        const float bx = x + 18 + i * (bw + gap);
                        if (i == m_cur) select_bar(vg, bx, yy, bw, rowh - 4, ns);
                        else {
                            nvgBeginPath(vg);
                            nvgRoundedRect(vg, bx, yy, bw, rowh - 4, 8.0f);
                            nvgStrokeColor(vg, nvgRGBA(255, 255, 255, 70));
                            nvgStrokeWidth(vg, 1.5f);
                            nvgStroke(vg);
                        }
                        text(vg, bx + bw / 2, yy + rowh / 2 - 2, 24, m_enabled[i] ? nvgRGB(255, 255, 255) : nvgRGBA(255, 255, 255, 90), m_items[i].c_str(),
                             NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
                    }
                    return;
                }
                int first = 0;
                if ((int)m_items.size() > 9) first = std::max(0, std::min(m_cur - 4, (int)m_items.size() - 9));
                for (int i = first; i < (int)m_items.size() && i < first + 9; i++) {
                    if (i == m_cur) select_bar(vg, x + 18, yy, w - 36, rowh - 4, ns);
                    text(vg, x + 44, yy + rowh / 2 - 2, 24, m_enabled[i] ? nvgRGB(255, 255, 255) : nvgRGBA(255, 255, 255, 90), m_items[i].c_str());
                    yy += rowh;
                }
            }
        };

        // ---- progress window for long jobs ---------------------------------------------------------
        class ProgressMenu : public Menu {
            std::string m_title;
            std::function<bool(float &, std::string &)> m_step;  // true when finished
            std::function<void(bool)> m_finish;                    // argument: cancelled
            float m_pct = 0;
            std::string m_info;
            bool m_awake = false;  // screen dimming / auto sleep held off while the job runs

            void keep_awake(bool on) {
                if (m_awake == on) return;
                m_awake = on;
                appletSetMediaPlaybackState(on);
            }

           public:
            ProgressMenu(std::shared_ptr<Menu> prev, std::string title, std::function<bool(float &, std::string &)> step, std::function<void(bool)> finish)
                : Menu(prev), m_title(std::move(title)), m_step(std::move(step)), m_finish(std::move(finish)) {
                keep_awake(true);
            }
            ~ProgressMenu() { keep_awake(false); }
            virtual void Update(u64 ns) override {
                if (PadButtonsDown() & (HidNpadButton_B | HidNpadButton_X)) {
                    auto f = m_finish;
                    keep_awake(false);
                    ReturnToPreviousMenu();
                    if (f) f(true);
                    return;
                }
                if (m_step(m_pct, m_info)) {
                    auto f = m_finish;
                    keep_awake(false);
                    ReturnToPreviousMenu();
                    if (f) f(false);
                }
            }
            virtual void Draw(NVGcontext *vg, u64 ns) override {
                if (m_prev_menu) m_prev_menu->Draw(vg, ns);
                nvgBeginPath(vg);
                nvgRect(vg, 0, 0, kW, kH);
                nvgFillColor(vg, nvgRGBA(0, 0, 0, 150));
                nvgFill(vg);
                const float w = 700, h = 250, x = kW / 2 - w / 2, y = kH / 2 - h / 2;
                nvgBeginPath(vg);
                nvgRoundedRect(vg, x, y, w, h, 14.0f);
                nvgFillColor(vg, nvgRGB(36, 39, 52));
                nvgFill(vg);
                text(vg, x + w / 2, y + 40, 28, nvgRGB(255, 255, 255), m_title.c_str(), NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
                char t[40];
                snprintf(t, sizeof(t), "%d%%", (int)(m_pct * 100.0f));
                text(vg, x + w / 2, y + 85, 22, nvgRGB(200, 205, 220), t, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
                nvgBeginPath(vg);
                nvgRoundedRect(vg, x + 40, y + 110, w - 80, 22, 6);
                nvgFillColor(vg, nvgRGBA(255, 255, 255, 40));
                nvgFill(vg);
                nvgBeginPath(vg);
                nvgRoundedRect(vg, x + 40, y + 110, std::max(2.0f, (w - 80) * m_pct), 22, 6);
                nvgFillColor(vg, nvgRGB(76, 190, 120));
                nvgFill(vg);
                clip_text(vg, x + 40, y + 165, w - 80, 20, nvgRGB(200, 205, 220), m_info.c_str());
                text(vg, x + w / 2, y + 215, 18, nvgRGBA(255, 255, 255, 140), "B / X: cancel", NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
            }
        };

        // ---- jobs: copy / move and delete ----------------------------------------------------------
        struct CopyJob {
            struct Item { std::string src, dst; bool dir; u64 size; };
            std::vector<Item> todo;
            size_t idx = 0;
            FILE *in = nullptr, *out = nullptr;
            u64 total = 1, done = 0;
            bool move = false, failed = false;
            std::string err, cur;
            std::vector<std::pair<std::string, std::string>> scan;  // folders/files still to look at (src, dst)
            bool scanning = true, deleting = false;
            size_t del = 0;  // move by copying: source items still to remove (children first)
            size_t scanned = 0;
            float pct_shown = 0.0f;
            bool started = false;
            u64 cur_size = 1, cur_done = 0;  // the file being copied
            // Work units for the single overall bar: every item costs kItem units plus its bytes, so a pile of small files moves the bar too.
            static constexpr u64 kItem = 32768;
            u64 total_work = 0, done_work = 0;
            u64 small_done = 0;  // finished files under kBig, for the sweeping bar
            static constexpr u64 kBig = 1ULL << 20;
            std::vector<unsigned char> buf = std::vector<unsigned char>(0x40000);
            ~CopyJob() { if (in) fclose(in); if (out) fclose(out); }
        };

        // Only queues the item; the real walk happens a little per frame inside the job so large folders never freeze the UI.
        void expand(CopyJob &j, const std::string &src, const std::string &dst) { j.scan.emplace_back(src, dst); }

        // Walks queued items for a limited time. Parents are added to j.todo before their children.
        void scan_some(CopyJob &j, const std::function<bool()> &over) {
            while (!j.scan.empty() && !over()) {
                auto cur = j.scan.back();
                j.scan.pop_back();
                struct stat st;
                if (stat(cur.first.c_str(), &st) != 0) continue;
                j.scanned++;
                if (S_ISDIR(st.st_mode)) {
                    j.todo.push_back({cur.first, cur.second, true, 0});
                    j.total_work += CopyJob::kItem;
                    DIR *d = opendir(cur.first.c_str());
                    if (!d) continue;
                    while (dirent *e = readdir(d)) {
                        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
                        j.scan.emplace_back(join(cur.first, e->d_name), join(cur.second, e->d_name));
                    }
                    closedir(d);
                } else {
                    j.todo.push_back({cur.first, cur.second, false, (u64)st.st_size});
                    j.total_work += CopyJob::kItem + (u64)st.st_size;
                    j.total += (u64)st.st_size;
                }
            }
        }

        void collect_delete(std::vector<std::string> &out, const std::string &p) {
            struct stat st;
            if (lstat(p.c_str(), &st) != 0) return;
            if (S_ISDIR(st.st_mode)) {
                DIR *d = opendir(p.c_str());
                if (d) {
                    std::vector<std::string> names;
                    while (dirent *e = readdir(d)) {
                        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
                        names.push_back(e->d_name);
                    }
                    closedir(d);
                    for (auto &n : names) collect_delete(out, join(p, n));
                }
            }
            out.push_back(p);  // children first, then the folder itself
        }

        bool remove_one(const std::string &p) {
            struct stat st;
            if (lstat(p.c_str(), &st) != 0) return true;
            return S_ISDIR(st.st_mode) ? rmdir(p.c_str()) == 0 : unlink(p.c_str()) == 0;
        }

        // ---- USB drives (libusbhsfs) -----------------------------------------------------------------
        std::vector<UsbHsFsDevice> usb_devices() {
            static UsbHsFsDevice devs[0x20];
            const u32 n = usbHsFsListMountedDevices(devs, 0x20);
            return std::vector<UsbHsFsDevice>(devs, devs + n);
        }
        std::string usb_root(const UsbHsFsDevice &d) { return std::string(d.name) + (d.name[0] && d.name[strlen(d.name) - 1] == '/' ? "" : "/"); }
        bool usb_read_only(const UsbHsFsDevice &d) { return d.write_protect || (d.flags & UsbHsFsMountFlags_ReadOnly); }
        // the drive that a path belongs to (nullptr: SD card or unknown)
        bool usb_find(const std::string &path, UsbHsFsDevice &out) {
            if (!on_usb(path)) return false;
            const std::string r = path.substr(0, root_len(path));
            for (auto &d : usb_devices())
                if (usb_root(d) == r) { out = d; return true; }
            return false;
        }

        struct Entry {
            std::string name;
            bool dir = false;
            u64 size = 0;
            time_t mtime = 0;
        };

        // ---- text editor (one line at a time) -----------------------------------------------------
        class TextEditorMenu : public Menu {
            struct Op { int kind; size_t idx; std::string text; };  // 0 edit (old text), 1 insert (undo = erase), 2 delete (undo = insert)
            std::string m_path, m_name, m_ext;
            std::vector<std::string> m_lines;
            bool m_crlf = false, m_bom = false, m_final_nl = true;
            size_t m_cur = 0, m_top = 0, m_hx = 0;
            std::vector<Op> m_undo;
            size_t m_saved_depth = 0;
            std::function<void()> m_on_close;
            Repeat m_up, m_down, m_left, m_right;
            static constexpr int kRows = 13;
            static constexpr size_t kMaxKeyboard = 480;

            bool modified() const { return m_undo.size() != m_saved_depth; }
            void keep_visible() {
                if (m_cur < m_top) m_top = m_cur;
                if (m_cur >= m_top + kRows) m_top = m_cur - kRows + 1;
            }
            bool ask(const char *header, const std::string &initial, std::string &out) {
                char buf[2048];
                if (!requestKeyboardLine(header, "UTF-8 text", initial.c_str(), buf, kMaxKeyboard)) return false;
                out = buf;
                return true;
            }
            void edit_line() {
                if (m_lines[m_cur].size() > kMaxKeyboard) {
                    show_message("Edit line", "This line is too long for the keyboard (max 480 bytes).");
                    return;
                }
                std::string r;
                if (!ask(("Edit line " + std::to_string(m_cur + 1)).c_str(), m_lines[m_cur], r)) return;
                if (r == m_lines[m_cur]) return;
                m_undo.push_back({0, m_cur, m_lines[m_cur]});
                m_lines[m_cur] = r;
            }
            void insert_below() {
                std::string r;
                if (!ask("New line below", "", r)) return;
                m_lines.insert(m_lines.begin() + (long)m_cur + 1, r);
                m_cur++;
                m_undo.push_back({1, m_cur, ""});
                keep_visible();
            }
            void delete_line() {
                m_undo.push_back({2, m_cur, m_lines[m_cur]});
                m_lines.erase(m_lines.begin() + (long)m_cur);
                if (m_lines.empty()) m_lines.push_back("");
                if (m_cur >= m_lines.size()) m_cur = m_lines.size() - 1;
                keep_visible();
            }
            void undo() {
                if (m_undo.empty()) return;
                const Op op = m_undo.back();
                m_undo.pop_back();
                if (op.kind == 0 && op.idx < m_lines.size()) m_lines[op.idx] = op.text;
                else if (op.kind == 1 && op.idx < m_lines.size()) {
                    m_lines.erase(m_lines.begin() + (long)op.idx);
                    if (m_lines.empty()) m_lines.push_back("");
                } else if (op.kind == 2) {
                    m_lines.insert(m_lines.begin() + (long)std::min(op.idx, m_lines.size()), op.text);
                }
                m_cur = std::min(op.idx, m_lines.size() - 1);
                keep_visible();
            }
            bool save() {
                std::string data;
                if (m_bom) data += "\xEF\xBB\xBF";
                const char *eol = m_crlf ? "\r\n" : "\n";
                for (size_t i = 0; i < m_lines.size(); i++) {
                    data += m_lines[i];
                    if (i + 1 < m_lines.size() || m_final_nl) data += eol;
                }
                const std::string tmp = m_path + ".tmp";
                FILE *f = fopen(tmp.c_str(), "wb");
                if (!f) { show_message("Save", "Cannot write " + tmp); return false; }
                const bool ok = fwrite(data.data(), 1, data.size(), f) == data.size();
                fclose(f);
                if (!ok) { remove(tmp.c_str()); show_message("Save", "Writing failed (SD card full?)."); return false; }
                remove(m_path.c_str());
                if (rename(tmp.c_str(), m_path.c_str()) != 0) {
                    show_message("Save", "Could not replace the file. The new data is in " + tmp);
                    return false;
                }
                m_saved_depth = m_undo.size();
                dlog("saved: %s (%u lines)", m_path.c_str(), (u32)m_lines.size());
                return true;
            }
            void close() {
                auto f = m_on_close;
                ReturnToPreviousMenu();
                if (f) f();
            }
            void ask_close() {
                if (!modified()) { close(); return; }
                auto self = std::static_pointer_cast<TextEditorMenu>(get_current_menu());
                ChangeMenu(std::make_shared<PopupMenu>(get_current_menu(), "Unsaved changes", std::vector<std::string>{base_of(m_path)},
                                                       std::vector<std::string>{"Keep editing", "Save and close", "Close without saving"}, std::vector<bool>{},
                                                       [self](int c) {
                                                           if (c == 1) { if (self->save()) self->close(); }
                                                           else if (c == 2) self->close();
                                                       }));
            }
            NVGcolor color_for(const std::string &l, bool &key_part, size_t &eq) const {
                key_part = false;
                eq = std::string::npos;
                size_t i = 0;
                while (i < l.size() && (l[i] == ' ' || l[i] == '\t')) i++;
                if (i >= l.size()) return nvgRGB(235, 238, 245);
                const bool cfg = (m_ext == "ini" || m_ext == "toml" || m_ext == "cfg" || m_ext == "conf" || m_ext == "config" || m_ext == "properties" ||
                                  m_ext == "env" || m_ext == "txt" || m_ext == "cht" || m_ext == "yml" || m_ext == "yaml");
                if (l[i] == ';' || l[i] == '#' || (l[i] == '/' && i + 1 < l.size() && l[i + 1] == '/')) return nvgRGB(110, 190, 120);
                if (cfg && l[i] == '[') return nvgRGB(250, 200, 90);
                if (cfg) {
                    eq = l.find('=');
                    if (eq != std::string::npos) key_part = true;
                }
                return nvgRGB(235, 238, 245);
            }

           public:
            std::string error;  // set when the file could not be loaded
            TextEditorMenu(std::shared_ptr<Menu> prev, const std::string &path, std::function<void()> on_close) : Menu(prev), m_path(path), m_on_close(std::move(on_close)) {
                m_name = base_of(path);
                m_ext = ext_of(m_name);
                struct stat st;
                if (stat(path.c_str(), &st) != 0) { error = "Cannot open the file."; return; }
                if (st.st_size > 2 * 1024 * 1024) { error = "The file is larger than 2 MB."; return; }
                std::string data((size_t)st.st_size, '\0');
                FILE *f = fopen(path.c_str(), "rb");
                if (!f) { error = "Cannot open the file."; return; }
                const size_t n = fread(&data[0], 1, data.size(), f);
                fclose(f);
                data.resize(n);
                if (memchr(data.data(), 0, std::min<size_t>(n, 4096))) { error = "This looks like a binary file, not text."; return; }
                size_t pos = 0;
                if (data.size() >= 3 && !memcmp(data.data(), "\xEF\xBB\xBF", 3)) { m_bom = true; pos = 3; }
                m_crlf = data.find("\r\n") != std::string::npos;
                m_final_nl = data.empty() || data.back() == '\n';
                while (pos < data.size()) {
                    size_t e = data.find('\n', pos);
                    if (e == std::string::npos) e = data.size();
                    size_t len = e - pos;
                    if (len > 0 && data[pos + len - 1] == '\r') len--;
                    m_lines.emplace_back(data.substr(pos, len));
                    pos = e + 1;
                }
                if (m_lines.empty()) m_lines.push_back("");
            }
            virtual void Update(u64 ns) override {
                const u64 kd = PadButtonsDown(), kh = PadButtonsHeld();
                if (m_up.step(kd & HidNpadButton_Up, kh & HidNpadButton_Up) && m_cur > 0) { m_cur--; keep_visible(); }
                if (m_down.step(kd & HidNpadButton_Down, kh & HidNpadButton_Down) && m_cur + 1 < m_lines.size()) { m_cur++; keep_visible(); }
                if (m_left.step(kd & HidNpadButton_Left, kh & HidNpadButton_Left) && m_hx > 0) m_hx = m_hx > 4 ? m_hx - 4 : 0;
                if (m_right.step(kd & HidNpadButton_Right, kh & HidNpadButton_Right)) m_hx += 4;
                if (kd & HidNpadButton_L) { m_cur = m_cur > kRows ? m_cur - kRows : 0; keep_visible(); }
                if (kd & HidNpadButton_R) { m_cur = std::min(m_lines.size() - 1, m_cur + kRows); keep_visible(); }
                if (kd & HidNpadButton_ZL) { m_cur = 0; m_hx = 0; keep_visible(); }
                if (kd & HidNpadButton_ZR) { m_cur = m_lines.size() - 1; keep_visible(); }
                if (kd & HidNpadButton_A) edit_line();
                else if (kd & HidNpadButton_X) insert_below();
                else if (kd & HidNpadButton_Y) delete_line();
                else if (kd & HidNpadButton_Minus) undo();
                else if (kd & HidNpadButton_Plus) { if (save()) show_message("Save", "Saved " + m_name); }
                else if (kd & HidNpadButton_B) ask_close();
            }
            virtual void Draw(NVGcontext *vg, u64 ns) override {
                panel_bg(vg);
                text(vg, 40, 38, 28, nvgRGB(255, 255, 255), (m_name + (modified() ? "  *" : "")).c_str());
                char t[64];
                snprintf(t, sizeof(t), "Line %u / %u", (u32)m_cur + 1, (u32)m_lines.size());
                text(vg, kW - 40, 38, 22, nvgRGB(170, 176, 195), t, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
                line(vg, 72);
                const float y0 = 84, rowh = 40, gx = 40, tx = 120;
                for (int r = 0; r < kRows; r++) {
                    const size_t i = m_top + (size_t)r;
                    if (i >= m_lines.size()) break;
                    const float y = y0 + r * rowh;
                    if (i == m_cur) select_bar(vg, 30, y, kW - 60, rowh - 4, ns);
                    snprintf(t, sizeof(t), "%u", (u32)i + 1);
                    text(vg, gx + 56, y + rowh / 2 - 2, 20, nvgRGBA(255, 255, 255, i == m_cur ? 230 : 110), t, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
                    const std::string &l = m_lines[i];
                    const size_t off = utf8_offset(l, m_hx);
                    bool key = false;
                    size_t eq = 0;
                    const NVGcolor c = color_for(l, key, eq);
                    nvgSave(vg);
                    nvgScissor(vg, tx, y, kW - tx - 40, rowh);
                    if (key && eq >= off) {
                        const std::string k = l.substr(off, eq - off + 1), v = l.substr(eq + 1);
                        text(vg, tx, y + rowh / 2 - 2, 22, nvgRGB(130, 200, 255), k.c_str());
                        nvgFontSize(vg, 22);
                        const float kw = nvgTextBounds(vg, 0, 0, k.c_str(), nullptr, nullptr);
                        text(vg, tx + kw, y + rowh / 2 - 2, 22, nvgRGB(235, 238, 245), v.c_str());
                    } else {
                        text(vg, tx, y + rowh / 2 - 2, 22, c, l.c_str() + off);
                    }
                    nvgRestore(vg);
                }
                line(vg, 640);
                text(vg, kW / 2, 678, 19, nvgRGBA(255, 255, 255, 170), "A Edit line   X Insert below   Y Delete line   - Undo   + Save   B Close   L/R Page   ZL/ZR Top/End   < > Scroll",
                     NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
            }
        };

        // ---- the file browser ---------------------------------------------------------------------
        class BrowserMenu : public Menu {
            std::string m_path = "/";
            std::vector<Entry> m_list;
            size_t m_cur = 0, m_top = 0;
            std::set<std::string> m_marked;  // names inside m_path
            int m_sort = 0;                  // 0 name, 1 size, 2 date
            struct Clip { std::vector<std::string> paths; bool move = false; } m_clip;
            Repeat m_up, m_down;
            u32 m_usb_tick = 0;
            static constexpr int kRows = 12;  // rows are 80% as tall, so two more fit

            void reload(const std::string &select = "") {
                m_list.clear();
                DIR *d = opendir(m_path.c_str());
                if (!d) dlog("opendir failed: %s (errno %d)", m_path.c_str(), errno);
                if (d) {
                    while (dirent *e = readdir(d)) {
                        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
                        Entry en;
                        en.name = e->d_name;
                        struct stat st;
                        if (stat(join(m_path, en.name).c_str(), &st) == 0) {
                            en.dir = S_ISDIR(st.st_mode);
                            en.size = en.dir ? 0 : (u64)st.st_size;
                            en.mtime = st.st_mtime;
                        } else {
                            en.dir = e->d_type == DT_DIR;
                        }
                        m_list.push_back(en);
                    }
                    closedir(d);
                }
                const int sort = m_sort;
                std::sort(m_list.begin(), m_list.end(), [sort](const Entry &a, const Entry &b) {
                    if (a.dir != b.dir) return a.dir;
                    if (sort == 1 && !a.dir && a.size != b.size) return a.size > b.size;
                    if (sort == 2 && a.mtime != b.mtime) return a.mtime > b.mtime;
                    return lower(a.name) < lower(b.name);
                });
                // drop marks of items that are gone
                for (auto it = m_marked.begin(); it != m_marked.end();) {
                    bool found = false;
                    for (auto &e : m_list) if (e.name == *it) { found = true; break; }
                    if (found) ++it; else it = m_marked.erase(it);
                }
                if (!select.empty())
                    for (size_t i = 0; i < m_list.size(); i++)
                        if (m_list[i].name == select) { m_cur = i; break; }
                if (m_cur >= m_list.size()) m_cur = m_list.empty() ? 0 : m_list.size() - 1;
                keep_visible();
            }
            void keep_visible() {
                if (m_cur < m_top) m_top = m_cur;
                if (m_cur >= m_top + kRows) m_top = m_cur - kRows + 1;
                if (m_top + kRows > m_list.size()) m_top = m_list.size() > (size_t)kRows ? m_list.size() - kRows : 0;
            }
            void enter_dir(const std::string &p, const std::string &select = "") {
                m_path = p;
                m_marked.clear();
                m_cur = m_top = 0;
                reload(select);
            }
            void go_up() {
                if (is_root(m_path)) { m_home = true; refresh_home(); return; }  // top of a storage: back to the storage list
                const std::string child = base_of(m_path);
                enter_dir(parent_of(m_path), child);
            }
            std::vector<std::string> targets() const {  // marked items, or the one under the cursor
                std::vector<std::string> v;
                if (!m_marked.empty()) {
                    for (auto &e : m_list) if (m_marked.count(e.name)) v.push_back(join(m_path, e.name));
                } else if (m_cur < m_list.size()) {
                    v.push_back(join(m_path, m_list[m_cur].name));
                }
                return v;
            }
            void open_current() {
                if (m_cur >= m_list.size()) return;
                const Entry &e = m_list[m_cur];
                const std::string p = join(m_path, e.name);
                if (e.dir) { enter_dir(p); return; }
                if (is_text_ext(ext_of(e.name))) { open_editor(p); return; }
                show_message(e.name.c_str(), fmt_size(e.size) + "  " + fmt_date(e.mtime) + "\nNot a known text type. Use + > Edit as text to open it anyway.");
            }
            void open_editor(const std::string &p) {
                dlog("edit: %s", p.c_str());
                auto self = std::static_pointer_cast<BrowserMenu>(get_current_menu());
                auto ed = std::make_shared<TextEditorMenu>(get_current_menu(), p, [self]() { self->reload(); });
                if (!ed->error.empty()) { show_message(base_of(p).c_str(), ed->error); return; }
                ChangeMenu(ed);
            }

            // -- operations --
            // Paste: when an item with the same name is already here, ask first: Replace or Cancel.
            void do_paste() {
                if (m_clip.paths.empty()) return;
                std::vector<std::string> clash;
                for (auto &src : m_clip.paths) {
                    if (!exists(src)) continue;
                    if (m_clip.move && parent_of(src) == m_path) continue;
                    const std::string dst = join(m_path, base_of(src));
                    if (dst == src || !exists(dst)) continue;
                    if (src.compare(0, dst.size() + 1, dst + "/") == 0) {
                        show_message("Paste", "Cannot paste into a folder that contains the item being pasted.");
                        return;
                    }
                    if (!has_conflict(src, dst)) continue;  // same folder name alone is not a clash
                    clash.push_back(base_of(src));
                }
                if (clash.empty()) { run_paste(false); return; }
                auto self = std::static_pointer_cast<BrowserMenu>(get_current_menu());
                ChangeMenu(std::make_shared<PopupMenu>(get_current_menu(), "File already exists!", std::vector<std::string>{"Overwrite file?"},
                                                       std::vector<std::string>{"Cancel", "Replace"}, std::vector<bool>{},
                                                       [self](int c) { if (c == 1) self->run_paste(true); }));
            }
            void run_paste(bool replace) {
                if (m_clip.paths.empty()) return;
                dlog("%s %u item(s) -> %s%s", m_clip.move ? "move" : "copy", (u32)m_clip.paths.size(), m_path.c_str(), replace ? " (replace)" : "");
                auto job = std::make_shared<CopyJob>();
                job->move = m_clip.move;
                for (auto &src : m_clip.paths) {
                    if (!exists(src)) continue;
                    const bool d = is_dir(src);
                    if (d && (m_path == src || m_path.compare(0, src.size() + 1, src + "/") == 0)) {
                        show_message("Paste", "A folder cannot be pasted into itself.");
                        return;
                    }
                    if (m_clip.move && parent_of(src) == m_path) continue;  // already here
                    std::string dst = join(m_path, base_of(src));
                    if (dst == src) {
                        continue;  // pasting into the folder it already is in: nothing to do
                    } else if (exists(dst)) {
                        if (!replace && !(d && is_dir(dst))) continue;
                        if (d && is_dir(dst)) {
                            // folder onto folder: merge. Files with the same name are replaced, other files stay.
                        } else {
                            std::vector<std::string> all;  // file onto file (or a different kind): the old item goes first
                            collect_delete(all, dst);
                            for (auto &q : all) remove_one(q);
                        }
                    }
                    if (m_clip.move && rename(src.c_str(), dst.c_str()) == 0) continue;  // same card: instant
                    expand(*job, src, dst);
                }
                if (m_clip.move) m_clip.paths.clear();
                if (job->scan.empty()) { reload(); return; }
                auto self = std::static_pointer_cast<BrowserMenu>(get_current_menu());
                auto step = [job](float &pct, std::string &info) -> bool {
                    auto t0 = std::chrono::steady_clock::now();
                    auto over = [&t0]() { return std::chrono::steady_clock::now() - t0 > std::chrono::milliseconds(20); };
                    // The scan runs in the background of the copy: a few ms of every frame look for more items, the rest copies
                    // what has been found so far. Items are queued parents first, so copying never gets ahead of the folders.
                    // Balance: while few items are waiting to be copied the scan gets most of the frame, once enough are queued the
                    // copy gets most of it. The very first frames scan a head start so the copy has something to chew on.
                    if (job->scanning) {
                        const size_t backlog = job->todo.size() - job->idx;
                        const bool starter = !job->started && backlog < 60;
                        const int ms = starter ? 120 : (backlog < 60 ? 18 : 8);
                        const auto ts = std::chrono::steady_clock::now();
                        scan_some(*job, [&ts, ms, starter, job]() {
                            if (starter && job->todo.size() >= 60) return true;
                            return std::chrono::steady_clock::now() - ts > std::chrono::milliseconds(ms);
                        });
                        if (job->scan.empty()) job->scanning = false;
                        if (!starter) job->started = true;
                        else if (job->todo.size() >= 60) job->started = true;
                    }
                    t0 = std::chrono::steady_clock::now();  // the copy gets its own slice, whatever the scan used
                    if (job->failed) return true;
                    // Keep a lead of found files ahead of the copy while scanning, so the overall bar has a real total to follow.
                    if (job->scanning && job->idx >= job->todo.size()) {
                        pct = job->pct_shown;
                        info = "Scanning...   " + std::to_string(job->scanned) + " items";
                        return false;
                    }
                    if (!job->scanning && job->idx >= job->todo.size()) {
                        // move across cards: the copy is done, now remove the sources (children first)
                        if (!job->move) return true;
                        if (!job->deleting) { job->deleting = true; job->del = job->todo.size(); }
                        while (job->del > 0 && !over()) { job->del--; remove_one(job->todo[job->del].src); }
                        pct = 1.0f;
                        info = "Removing source...   " + std::to_string(job->del) + " left";
                        return job->del == 0;
                    }
                    while (job->idx < job->todo.size() && !job->failed && !over()) {
                        auto &it = job->todo[job->idx];
                        if (it.dir) {
                            if (mkdir(it.dst.c_str(), 0777) != 0 && !is_dir(it.dst)) { job->failed = true; job->err = "Cannot create " + it.dst; break; }
                            job->idx++;
                            job->done_work += CopyJob::kItem;
                            continue;
                        }
                        if (!job->in) {
                            job->in = fopen(it.src.c_str(), "rb");
                            job->out = fopen(it.dst.c_str(), "wb");
                            if (!job->in || !job->out) { job->failed = true; job->err = "Cannot open " + (job->in ? it.dst : it.src); break; }
                            job->cur = base_of(it.src);
                            job->cur_size = std::max<u64>(1, it.size);
                            job->cur_done = 0;
                        }
                        const size_t n = fread(job->buf.data(), 1, job->buf.size(), job->in);
                        if (n > 0 && fwrite(job->buf.data(), 1, n, job->out) != n) { job->failed = true; job->err = "Writing failed (SD card full?)"; break; }
                        job->done += n;
                        job->cur_done += n;
                        job->done_work += n;
                        if (n < job->buf.size()) {
                            fclose(job->in); fclose(job->out);
                            job->in = job->out = nullptr;
                            if (it.size < CopyJob::kBig) job->small_done++;
                            job->idx++;
                            job->done_work += CopyJob::kItem;
                        }
                    }
                    // One bar that follows the files. A big file (1 MB or more) gets the whole bar for itself, 0-100% by its own progress.
                    // Small files sweep it 0-100% once per kSweep files, so a pile of tiny files keeps it moving instead of sitting at 100%.
                    {
                        constexpr double kSweep = 10.0;
                        if (job->in && job->cur_size >= CopyJob::kBig) {
                            pct = std::min(1.0f, (float)((double)job->cur_done / (double)job->cur_size));
                        } else {
                            const double phase = (double)job->small_done / kSweep;
                            pct = (float)(phase - std::floor(phase));
                        }
                    }
                    info = job->cur + "   (" + std::to_string(job->idx) + " / " + std::to_string(job->todo.size()) + (job->scanning ? " files found" : " files") + ")";
                    return job->failed;
                };
                auto finish = [self, job](bool cancelled) {
                    if (job->in) { fclose(job->in); job->in = nullptr; }
                    if (job->out) { fclose(job->out); job->out = nullptr; }
                    self->reload();
                    if (job->failed) show_message("Paste", job->err);
                };
                ChangeMenu(std::make_shared<ProgressMenu>(get_current_menu(), m_clip.move ? "Moving" : "Copying", step, finish));
            }
            void do_delete() {
                const auto t = targets();
                if (t.empty()) return;
                dlog("delete: %u item(s) in %s", (u32)t.size(), m_path.c_str());
                std::vector<std::string> msg;
                if (t.size() == 1) msg.push_back(base_of(t[0]));
                else msg.push_back(std::to_string(t.size()) + " items");
                msg.push_back("This cannot be undone.");
                auto self = std::static_pointer_cast<BrowserMenu>(get_current_menu());
                ChangeMenu(std::make_shared<PopupMenu>(get_current_menu(), "Delete?", msg, std::vector<std::string>{"Cancel", "Delete"}, std::vector<bool>{},
                                                       [self, t](int c) {
                                                           if (c != 1) return;
                                                           // Files are removed as soon as the walk finds them; folders are kept and removed
                                                           // afterwards, last found first, so a folder is always empty by then.
                                                           auto job = std::make_shared<std::vector<std::string>>();  // folders, parents first
                                                           auto stack = std::make_shared<std::vector<std::string>>(t.rbegin(), t.rend());
                                                           auto idx = std::make_shared<size_t>(0);
                                                           auto nfiles = std::make_shared<size_t>(0);
                                                           auto fail = std::make_shared<std::string>();
                                                           auto started = std::make_shared<bool>(false);
                                                           auto step = [job, stack, idx, nfiles, fail, started](float &pct, std::string &info) -> bool {
                                                               const auto t0 = std::chrono::steady_clock::now();
                                                               auto over = [&t0]() { return std::chrono::steady_clock::now() - t0 > std::chrono::milliseconds(25); };
                                                               while (!stack->empty() && !over()) {
                                                                   const std::string p = stack->back();
                                                                   stack->pop_back();
                                                                   struct stat st;
                                                                   if (lstat(p.c_str(), &st) != 0) continue;
                                                                   if (!S_ISDIR(st.st_mode)) {
                                                                       if (!remove_one(p) && fail->empty()) *fail = "Could not delete " + p;
                                                                       (*nfiles)++;
                                                                       info = base_of(p);
                                                                       continue;
                                                                   }
                                                                   job->push_back(p);
                                                                   DIR *d = opendir(p.c_str());
                                                                   if (!d) continue;
                                                                   while (dirent *e = readdir(d)) {
                                                                       if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
                                                                       stack->push_back(join(p, e->d_name));
                                                                   }
                                                                   closedir(d);
                                                               }
                                                               if (!stack->empty()) {
                                                                   pct = 0.0f;
                                                                   info = "Deleting...   " + std::to_string(*nfiles) + " files, still scanning";
                                                                   return false;
                                                               }
                                                               if (!*started) { *started = true; *idx = job->size(); }
                                                               const size_t total = job->size();
                                                               while (*idx > 0 && !over()) {
                                                                   (*idx)--;
                                                                   if (!remove_one((*job)[*idx])) {
                                                                       if (fail->empty()) *fail = "Could not delete " + (*job)[*idx];
                                                                   }
                                                               }
                                                               pct = total == 0 ? 1.0f : (float)(total - *idx) / (float)total;
                                                               info = *idx > 0 ? base_of((*job)[*idx - 1]) : "";
                                                               return *idx == 0;
                                                           };
                                                           ChangeMenu(std::make_shared<ProgressMenu>(get_current_menu(), "Deleting", step, [self, fail](bool) {
                                                               self->m_marked.clear();
                                                               self->reload();
                                                               if (!fail->empty()) show_message("Delete", *fail);
                                                           }));
                                                       }));
            }
            void do_rename() {
                if (m_cur >= m_list.size()) return;
                const std::string old = m_list[m_cur].name;
                char buf[2048];
                if (!requestKeyboardLine("Rename", "New name", old.c_str(), buf, 200)) return;
                if (!name_ok(buf)) { show_message("Rename", "That name is not valid."); return; }
                if (old == buf) return;
                const std::string np = join(m_path, buf);
                if (exists(np)) { show_message("Rename", "That name already exists."); return; }
                if (rename(join(m_path, old).c_str(), np.c_str()) != 0) { show_message("Rename", "Rename failed."); return; }
                reload(buf);
            }
            void do_new(bool folder) {
                char buf[2048];
                if (!requestKeyboardLine(folder ? "New folder" : "New file", "Name", "", buf, 200)) return;
                if (!name_ok(buf)) { show_message("New", "That name is not valid."); return; }
                const std::string np = join(m_path, buf);
                if (exists(np)) { show_message("New", "That name already exists."); return; }
                if (folder) {
                    if (mkdir(np.c_str(), 0777) != 0) { show_message("New folder", "Could not create the folder."); return; }
                } else {
                    FILE *f = fopen(np.c_str(), "wb");
                    if (!f) { show_message("New file", "Could not create the file."); return; }
                    fclose(f);
                }
                reload(buf);
            }
            void do_goto() {
                char buf[2048];
                if (!requestKeyboardLine("Go to path", "Folder on the SD card", m_path.c_str(), buf, 400)) return;
                std::string p = buf;
                if (p.compare(0, 5, "sdmc:") == 0) p = p.substr(5);
                if (p.find(':') == std::string::npos && (p.empty() || p[0] != '/')) p = "/" + p;
                if (p.find(':') != std::string::npos && p.back() == ':') p += "/";
                { const size_t rl = root_len(p); while (p.size() > rl && p.back() == '/') p.pop_back(); }
                if (!is_dir(p)) { show_message("Go to path", "That folder does not exist."); return; }
                enter_dir(p);
            }
            // ---- start screen: SD card and USB drives (like DBI), refreshed when a drive is plugged in or removed ----
            struct HomeItem { std::string label, sub, root; bool usb; };
            std::vector<HomeItem> m_homeItems;
            size_t m_hcur = 0;
            bool m_home = true;
            u32 m_home_tick = 0;

            void refresh_home() {
                std::string keep = m_hcur < m_homeItems.size() ? m_homeItems[m_hcur].root : "";
                m_homeItems.clear();
                m_homeItems.push_back({"SD Card", "sdmc:", "/", false});
                for (auto &d : usb_devices()) {
                    char b[256];
                    snprintf(b, sizeof(b), "%s - %s - %u GB%s", LIBUSBHSFS_FS_TYPE_STR(d.fs_type), d.name, (u32)(d.capacity / 1024 / 1024 / 1024),
                             usb_read_only(d) ? " - read-only" : "");
                    std::string label = std::string("USB drive (") + (d.product_name[0] ? d.product_name : d.manufacturer[0] ? d.manufacturer : "storage") + ")";
                    m_homeItems.push_back({label, b, usb_root(d), true});
                }
                m_hcur = 0;
                for (size_t i = 0; i < m_homeItems.size(); i++)
                    if (m_homeItems[i].root == keep) m_hcur = i;
            }
            void open_home_item() {
                if (m_hcur >= m_homeItems.size()) return;
                const HomeItem it = m_homeItems[m_hcur];
                if (it.usb) {
                    DIR *t = opendir(it.root.c_str());
                    const int err = errno;
                    if (t) closedir(t);
                    dlog("open drive %s: %s (errno %d)", it.root.c_str(), t ? "ok" : "failed", t ? 0 : err);
                    if (!t) { show_message("USB drive", "Cannot open this drive (error " + std::to_string(err) + ", see debug.log)."); return; }
                }
                m_home = false;
                enter_dir(it.root);
            }
            void update_home(u64 kd, u64 kh) {
                if ((++m_home_tick % 30) == 0) refresh_home();
                if (m_up.step(kd & HidNpadButton_Up, kh & HidNpadButton_Up) && !m_homeItems.empty()) m_hcur = m_hcur > 0 ? m_hcur - 1 : m_homeItems.size() - 1;
                if (m_down.step(kd & HidNpadButton_Down, kh & HidNpadButton_Down) && !m_homeItems.empty()) m_hcur = (m_hcur + 1) % m_homeItems.size();
                if (kd & HidNpadButton_A) open_home_item();
                else if ((kd & HidNpadButton_X) && m_hcur < m_homeItems.size() && m_homeItems[m_hcur].usb) {  // eject
                    const std::string root = m_homeItems[m_hcur].root;
                    for (auto &d : usb_devices())
                        if (usb_root(d) == root) {
                            dlog("eject %s", d.name);
                            usbHsFsUnmountDevice(&d, true);
                            show_message("Eject", "The drive was unmounted. You can unplug it now.");
                        }
                    refresh_home();
                } else if (kd & HidNpadButton_Minus) refresh_home();
                else if (kd & HidNpadButton_Plus) request_exit();
            }
            void draw_home(NVGcontext *vg, u64 ns) {
                panel_bg(vg);
                text(vg, 40, 38, 28, nvgRGB(255, 255, 255), "File Manager");
                text(vg, kW - 40, 38, 20, nvgRGB(170, 176, 195), "Storage", NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
                line(vg, 72);
                const float y0 = 100, rowh = 84;
                for (size_t i = 0; i < m_homeItems.size() && i < 6; i++) {
                    const HomeItem &it = m_homeItems[i];
                    const float y = y0 + i * rowh;
                    if (i == m_hcur) select_bar(vg, 30, y, kW - 60, rowh - 8, ns);
                    // icon: SD card or USB plug
                    nvgBeginPath(vg);
                    if (!it.usb) {
                        nvgRoundedRect(vg, 56, y + 14, 38, 48, 5);
                        nvgFillColor(vg, nvgRGB(90, 150, 240));
                        nvgFill(vg);
                        for (int k = 0; k < 4; k++) {
                            nvgBeginPath(vg);
                            nvgRect(vg, 62 + k * 7, y + 18, 4, 10);
                            nvgFillColor(vg, nvgRGB(240, 220, 120));
                            nvgFill(vg);
                        }
                    } else {
                        nvgRoundedRect(vg, 50, y + 22, 56, 30, 5);
                        nvgFillColor(vg, nvgRGB(200, 205, 215));
                        nvgFill(vg);
                        nvgBeginPath(vg);
                        nvgRect(vg, 106, y + 30, 12, 14);
                        nvgFillColor(vg, nvgRGB(240, 220, 120));
                        nvgFill(vg);
                    }
                    text(vg, 140, y + 26, 28, nvgRGB(255, 255, 255), it.label.c_str());
                    text(vg, 140, y + 56, 20, nvgRGB(190, 196, 215), it.sub.c_str());
                }
                if (m_homeItems.size() == 1) text(vg, kW / 2, 330, 22, nvgRGBA(255, 255, 255, 120), "Plug in a USB drive and it appears here.", NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
                line(vg, 640);
                text(vg, kW / 2, 678, 19, nvgRGBA(255, 255, 255, 170), "A Open   X Eject USB drive   - Refresh   + Exit", NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
            }
            void do_eject() {
                UsbHsFsDevice d;
                if (!usb_find(m_path, d)) return;
                dlog("eject %s", d.name);
                usbHsFsUnmountDevice(&d, true);
                m_home = true;
                refresh_home();
                show_message("Eject", "The drive was unmounted. You can unplug it now.");
            }
            void options() {
                const auto t = targets();
                const bool any = !t.empty() && !m_list.empty();
                const bool one = m_cur < m_list.size();
                static const char *const sortn[] = {"Name", "Size", "Date"};
                std::vector<std::string> items = {
                    "Copy", "Cut", "Paste", "Delete", "Rename",
                    "New folder", "New file", "Edit as text", "Select all", "Clear selection", std::string("Sort: ") + sortn[m_sort], "Go to path", "Storage list", "Eject USB drive", "Exit"};
                UsbHsFsDevice cur_dev;
                const bool on_dev = usb_find(m_path, cur_dev);
                std::vector<bool> en = {any, any, !m_clip.paths.empty(), any, one, true, true, one && !m_list[m_cur].dir, !m_list.empty(), !m_marked.empty(), true, true, true, on_dev, true};
                auto self = std::static_pointer_cast<BrowserMenu>(get_current_menu());
                std::string title = m_marked.empty() ? "Options" : "Options (" + std::to_string(m_marked.size()) + " marked)";
                ChangeMenu(std::make_shared<PopupMenu>(get_current_menu(), title, std::vector<std::string>{}, items, en, [self, t](int c) {
                    switch (c) {
                        case 0: self->m_clip.paths = t; self->m_clip.move = false; break;
                        case 1: self->m_clip.paths = t; self->m_clip.move = true; break;
                        case 2: self->do_paste(); break;
                        case 3: self->do_delete(); break;
                        case 4: self->do_rename(); break;
                        case 5: self->do_new(true); break;
                        case 6: self->do_new(false); break;
                        case 7: if (self->m_cur < self->m_list.size()) self->open_editor(join(self->m_path, self->m_list[self->m_cur].name)); break;
                        case 8: for (auto &e : self->m_list) self->m_marked.insert(e.name); break;
                        case 9: self->m_marked.clear(); break;
                        case 10: {
                            const std::string keep = self->m_cur < self->m_list.size() ? self->m_list[self->m_cur].name : "";
                            self->m_sort = (self->m_sort + 1) % 3;
                            self->reload(keep);
                            break;
                        }
                        case 11: self->do_goto(); break;
                        case 12: self->m_home = true; self->refresh_home(); break;
                        case 13: self->do_eject(); break;
                        case 14: request_exit(); break;
                        default: break;
                    }
                }));
            }

           public:
            BrowserMenu() : Menu(nullptr) {
                dlog("File Manager started");
                refresh_home();
                m_path = "/switch";
                if (!is_dir(m_path)) m_path = "/";
                reload();
            }
            virtual void Update(u64 ns) override {
                const u64 kd = PadButtonsDown(), kh = PadButtonsHeld();
                if (m_home) { update_home(kd, kh); return; }
                if (m_up.step(kd & HidNpadButton_Up, kh & HidNpadButton_Up) && !m_list.empty()) {
                    m_cur = m_cur > 0 ? m_cur - 1 : m_list.size() - 1;
                    keep_visible();
                }
                if (m_down.step(kd & HidNpadButton_Down, kh & HidNpadButton_Down) && !m_list.empty()) {
                    m_cur = m_cur + 1 < m_list.size() ? m_cur + 1 : 0;
                    keep_visible();
                }
                if ((kd & HidNpadButton_L) && !m_list.empty()) { m_cur = m_cur > (size_t)kRows ? m_cur - kRows : 0; keep_visible(); }
                if ((kd & HidNpadButton_R) && !m_list.empty()) { m_cur = std::min(m_list.size() - 1, m_cur + kRows); keep_visible(); }
                if ((kd & HidNpadButton_ZL) && !m_list.empty()) { m_cur = 0; keep_visible(); }
                if ((kd & HidNpadButton_ZR) && !m_list.empty()) { m_cur = m_list.size() - 1; keep_visible(); }
                if (on_usb(m_path) && (++m_usb_tick % 60) == 0) {
                    UsbHsFsDevice d;
                    if (!usb_find(m_path, d)) { dlog("drive removed: %s", m_path.c_str()); m_home = true; refresh_home(); show_message("Drive", "The USB drive was removed."); return; }
                }
                if (kd & HidNpadButton_A) open_current();
                else if (kd & HidNpadButton_B) go_up();
                else if ((kd & HidNpadButton_X) && m_cur < m_list.size()) {
                    const std::string &n = m_list[m_cur].name;
                    if (!m_marked.erase(n)) m_marked.insert(n);
                } else if (kd & HidNpadButton_Plus) options();  // + opens Options (Exit is inside it)
                else if (kd & HidNpadButton_Minus) reload();
            }
            virtual void Draw(NVGcontext *vg, u64 ns) override {
                if (m_home) { draw_home(vg, ns); return; }
                panel_bg(vg);
                clip_text(vg, 40, 38, 900, 26, nvgRGB(255, 255, 255), (on_usb(m_path) ? m_path : "sdmc:" + m_path).c_str());
                char t[96];
                snprintf(t, sizeof(t), "%u items%s", (u32)m_list.size(), m_marked.empty() ? "" : ("   " + std::to_string(m_marked.size()) + " marked").c_str());
                text(vg, kW - 40, 38, 20, nvgRGB(170, 176, 195), t, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
                line(vg, 72);
                const float y0 = 84, rowh = 54.0f * 0.8f;
                if (m_list.empty()) text(vg, kW / 2, 340, 28, nvgRGBA(255, 255, 255, 120), "Empty folder", NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
                for (int r = 0; r < kRows; r++) {
                    const size_t i = m_top + (size_t)r;
                    if (i >= m_list.size()) break;
                    const Entry &e = m_list[i];
                    const float y = y0 + r * rowh;
                    const bool marked = m_marked.count(e.name) != 0;
                    if (marked) {
                        nvgBeginPath(vg);
                        nvgRoundedRect(vg, 30, y, kW - 60, rowh - 4, 8);
                        nvgFillColor(vg, nvgRGBA(40, 190, 90, 130));
                        nvgFill(vg);
                    }
                    if (i == m_cur) {
                        select_bar(vg, 30, y, kW - 60, rowh - 4, ns);
                        if (marked) {
                            nvgBeginPath(vg);
                            nvgRoundedRect(vg, 31, y + 1, kW - 62, rowh - 6, 8);
                            nvgStrokeColor(vg, nvgRGB(120, 235, 160));
                            nvgStrokeWidth(vg, 2.5f);
                            nvgStroke(vg);
                        }
                    }
                    const float iy = y + (rowh - 4.0f - 32.0f) / 2.0f;  // icon centred in the row
                    if (e.dir) draw_folder_icon(vg, 48, iy);
                    else draw_file_icon(vg, 48, iy, is_text_ext(ext_of(e.name)));
                    clip_text(vg, 104, y + rowh / 2 - 2, 700, 24 * 0.9f, nvgRGB(255, 255, 255), e.name.c_str());
                    if (!e.dir) text(vg, 1020, y + rowh / 2 - 2, 20 * 0.9f, nvgRGB(200, 205, 220), fmt_size(e.size).c_str(), NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
                    else text(vg, 1020, y + rowh / 2 - 2, 20 * 0.9f, nvgRGBA(200, 205, 220, 130), "folder", NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
                    text(vg, kW - 50, y + rowh / 2 - 2, 18 * 0.9f, nvgRGB(160, 166, 185), fmt_date(e.mtime).c_str(), NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
                }
                if (m_list.size() > (size_t)kRows) {  // scroll bar
                    const float th = kRows * rowh - 4;
                    const float bh = std::max(30.0f, th * kRows / (float)m_list.size());
                    const float by = y0 + (th - bh) * (float)m_top / (float)(m_list.size() - kRows);
                    nvgBeginPath(vg);
                    nvgRoundedRect(vg, kW - 24, by, 6, bh, 3);
                    nvgFillColor(vg, nvgRGBA(255, 255, 255, 110));
                    nvgFill(vg);
                }
                line(vg, 640);
                std::string hint = "A Open   B Up   X Mark   + Options   - Refresh   L/R Page";
                if (!m_clip.paths.empty()) hint = std::string(m_clip.move ? "Cut" : "Copied") + ": " + std::to_string(m_clip.paths.size()) + " item(s) - open Options to paste        " + hint;
                clip_text(vg, 40, 678, kW - 80, 19, nvgRGBA(255, 255, 255, 170), hint.c_str());
            }
        };
    }  // namespace

    std::shared_ptr<Menu> CreateFileManager() { return std::make_shared<BrowserMenu>(); }
}  // namespace air
