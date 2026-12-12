#include <alsa/asoundlib.h>
#include <fcntl.h>
#include <getopt.h>
#include <linux/uinput.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <thread>
#include <vector>

using Clock = std::chrono::steady_clock;
using Ms = std::chrono::milliseconds;

static volatile sig_atomic_t g_stop = 0;
static void on_signal(int) { g_stop = 1; }

static void sleep_ms(int v) {
    if (v > 0) std::this_thread::sleep_for(Ms(v));
}

static const char* kPianoRow = "1234567890qwertyuiopasdfghjklzxcvbnm";

static int key_for_char(int c) {
    static const int letters[26] = {KEY_A, KEY_B, KEY_C, KEY_D, KEY_E, KEY_F, KEY_G,
                                    KEY_H, KEY_I, KEY_J, KEY_K, KEY_L, KEY_M, KEY_N,
                                    KEY_O, KEY_P, KEY_Q, KEY_R, KEY_S, KEY_T, KEY_U,
                                    KEY_V, KEY_W, KEY_X, KEY_Y, KEY_Z};
    static const int digits[10] = {KEY_0, KEY_1, KEY_2, KEY_3, KEY_4,
                                   KEY_5, KEY_6, KEY_7, KEY_8, KEY_9};
    if (c >= 'a' && c <= 'z') return letters[c - 'a'];
    if (c >= '0' && c <= '9') return digits[c - '0'];
    return -1;
}

static std::string key_name(int code) {
    for (int c = 'a'; c <= 'z'; ++c)
        if (key_for_char(c) == code) return std::string(1, (char)c);
    for (int c = '0'; c <= '9'; ++c)
        if (key_for_char(c) == code) return std::string(1, (char)c);
    if (code == KEY_SPACE) return "space";
    if (code >= KEY_F1 && code <= KEY_F10) return "f" + std::to_string(code - KEY_F1 + 1);
    if (code == KEY_F11) return "f11";
    if (code == KEY_F12) return "f12";
    return "key" + std::to_string(code);
}

static int parse_key(std::string s) {
    for (auto& ch : s) ch = (char)std::tolower((unsigned char)ch);
    if (s.size() == 1) return key_for_char(s[0]);
    if (s.size() >= 2 && s[0] == 'f') {
        int n = std::atoi(s.c_str() + 1);
        if (n >= 1 && n <= 10) return KEY_F1 + n - 1;
        if (n == 11) return KEY_F11;
        if (n == 12) return KEY_F12;
    }
    static const std::map<std::string, int> named = {
        {"space", KEY_SPACE}, {"tab", KEY_TAB},     {"enter", KEY_ENTER},
        {"esc", KEY_ESC},     {"minus", KEY_MINUS}, {"equal", KEY_EQUAL},
        {"grave", KEY_GRAVE}, {"comma", KEY_COMMA}, {"dot", KEY_DOT},
        {"slash", KEY_SLASH}, {"semicolon", KEY_SEMICOLON}};
    auto it = named.find(s);
    return it == named.end() ? -1 : it->second;
}

enum class Mod : uint8_t { None = 0, Shift = 1, Ctrl = 2 };

struct Combo {
    int key = -1;
    Mod mod = Mod::None;
};

using NoteMap = std::array<Combo, 128>;

static NoteMap build_map(int layout) {
    NoteMap m{};

    static const int white_idx[12] = {0, -1, 1, -1, 2, 3, -1, 4, -1, 5, -1, 6};

    for (int n = 36; n <= 96; ++n) {
        int s = (n - 36) % 12, o = (n - 36) / 12;
        if (white_idx[s] >= 0) {
            m[n] = {key_for_char(kPianoRow[o * 7 + white_idx[s]]), Mod::None};
        } else {
            m[n] = {key_for_char(kPianoRow[o * 7 + white_idx[s - 1]]), Mod::Shift};
        }
    }
    if (layout == 88) {

        for (int n = 21; n <= 35; ++n)
            m[n] = {key_for_char(kPianoRow[n - 21]), Mod::Ctrl};
        for (int n = 97; n <= 108; ++n)
            m[n] = {key_for_char(kPianoRow[15 + (n - 97)]), Mod::Ctrl};
    }
    return m;
}

static std::string note_name(int n) {
    static const char* names[12] = {"C", "C#", "D", "D#", "E", "F",
                                    "F#", "G", "G#", "A", "A#", "B"};
    return std::string(names[n % 12]) + std::to_string(n / 12 - 1);
}

static std::string combo_name(const Combo& c) {
    std::string s;
    if (c.mod == Mod::Shift) s = "shift+";
    if (c.mod == Mod::Ctrl) s = "ctrl+";
    return s + key_name(c.key);
}

class VirtualKeyboard {
public:
    ~VirtualKeyboard() {
        if (fd_ >= 0) {
            ioctl(fd_, UI_DEV_DESTROY);
            close(fd_);
        }
    }

    bool open(std::string& err) {
        const char* paths[] = {"/dev/uinput", "/dev/input/uinput"};
        int last_errno = ENOENT;
        for (const char* p : paths) {
            fd_ = ::open(p, O_WRONLY | O_NONBLOCK);
            if (fd_ >= 0) break;
            last_errno = errno;
        }
        if (fd_ < 0) {
            err = std::string("cannot open /dev/uinput: ") + strerror(last_errno) +
                  "\n  Load the module:  sudo modprobe uinput"
                  "\n  Permissions:      run this program with sudo, or give the 'input' group access:"
                  "\n    echo 'KERNEL==\"uinput\", MODE=\"0660\", GROUP=\"input\", OPTIONS+=\"static_node=uinput\"' | sudo tee /etc/udev/rules.d/99-uinput.rules"
                  "\n    sudo usermod -aG input \"$USER\"   (then log out and back in)"
                  "\n    sudo udevadm control --reload && sudo udevadm trigger";
            return false;
        }
        ioctl(fd_, UI_SET_EVBIT, EV_KEY);
        ioctl(fd_, UI_SET_EVBIT, EV_SYN);

        for (int k = 1; k <= 88; ++k) ioctl(fd_, UI_SET_KEYBIT, k);

        struct uinput_setup us;
        std::memset(&us, 0, sizeof us);
        us.id.bustype = BUS_USB;
        us.id.vendor = 0x1209;
        us.id.product = 0x7101;
        us.id.version = 1;
        std::strncpy(us.name, "miditoqwerty virtual keyboard", UINPUT_MAX_NAME_SIZE - 1);
        if (ioctl(fd_, UI_DEV_SETUP, &us) < 0 || ioctl(fd_, UI_DEV_CREATE) < 0) {
            err = std::string("uinput device setup failed: ") + strerror(errno);
            return false;
        }

        sleep_ms(500);
        return true;
    }

    void key(int code, bool down) { emit(EV_KEY, code, down ? 1 : 0); }
    void sync() { emit(EV_SYN, SYN_REPORT, 0); }

private:
    void emit(int type, int code, int value) {
        struct input_event ie;
        std::memset(&ie, 0, sizeof ie);
        ie.type = (uint16_t)type;
        ie.code = (uint16_t)code;
        ie.value = value;
        ssize_t r = ::write(fd_, &ie, sizeof ie);
        (void)r;
    }
    int fd_ = -1;
};

struct Config {
    int layout = 88;
    bool fold = false;
    int channel = -1;
    int transpose = 0;
    int min_velocity = 1;
    double vel_curve = 1.0;
    std::vector<int> vel_keys;
    int sustain_key = KEY_SPACE;
    int mod_lead_ms = 3;
    int mod_hold_ms = 20;
    int min_hold_ms = 20;
    int retrigger_ms = 5;
    int chord_ms = 2;
    bool verbose = false;
};

class Engine {
public:
    Engine(VirtualKeyboard& kb, const Config& cfg)
        : kb_(kb), cfg_(cfg), map_(build_map(cfg.layout)) {
        owner_.fill(-1);
    }

    void note_on(int ch, int raw, int vel) {
        if (cfg_.channel >= 0 && ch != cfg_.channel) return;
        if (vel < cfg_.min_velocity) {
            if (cfg_.verbose)
                std::printf("skip  %-4s vel %3d (below --min-velocity)\n",
                            note_name(raw).c_str(), vel);
            return;
        }
        int n = fit(raw + cfg_.transpose);
        if (n < 0) {
            if (cfg_.verbose)
                std::printf("skip  %-4s (outside the %d-key range)\n",
                            note_name(raw + cfg_.transpose).c_str(), cfg_.layout);
            return;
        }

        pending_.erase(std::remove_if(pending_.begin(), pending_.end(),
                                      [n](const Pending& p) { return p.note == n; }),
                       pending_.end());
        pending_.push_back({n, map_[n], bucket(vel), vel});
    }

    void note_off(int ch, int raw) {
        if (cfg_.channel >= 0 && ch != cfg_.channel) return;
        int n = fit(raw + cfg_.transpose);
        if (n < 0) return;
        flush();
        auto it = held_.find(n);
        if (it == held_.end()) return;
        std::this_thread::sleep_until(it->second.since + Ms(cfg_.min_hold_ms));
        int key = it->second.key;
        kb_.key(key, false);
        kb_.sync();
        owner_[key] = -1;
        held_.erase(it);
        if (cfg_.verbose) std::printf("off   %-4s\n", note_name(n).c_str());
    }

    void pedal(int value) {
        if (cfg_.sustain_key < 0) return;
        flush();
        bool down = value >= 64;
        if (down == sustain_down_) return;
        kb_.key(cfg_.sustain_key, down);
        kb_.sync();
        sustain_down_ = down;
        if (down) last_down_ = Clock::now();
        if (cfg_.verbose) std::printf("pedal %s\n", down ? "down" : "up");
    }

    void release_all_notes() {
        pending_.clear();
        for (auto& kv : held_) kb_.key(kv.second.key, false);
        held_.clear();
        owner_.fill(-1);
        kb_.sync();
    }

    void flush() {
        if (pending_.empty()) return;
        std::stable_sort(pending_.begin(), pending_.end(), [](const Pending& a, const Pending& b) {
            if (a.kc.mod != b.kc.mod) return a.kc.mod < b.kc.mod;
            return a.bucket < b.bucket;
        });

        bool lifted = false;
        for (const auto& p : pending_) {
            int prev = owner_[p.kc.key];
            if (prev >= 0) {
                held_.erase(prev);
                kb_.key(p.kc.key, false);
                owner_[p.kc.key] = -1;
                lifted = true;
            }
        }
        if (lifted) {
            kb_.sync();
            sleep_ms(cfg_.retrigger_ms);
        }

        size_t i = 0;
        while (i < pending_.size()) {
            size_t j = i;
            while (j < pending_.size() && pending_[j].kc.mod == pending_[i].kc.mod &&
                   pending_[j].bucket == pending_[i].bucket)
                ++j;
            press_group(i, j);
            i = j;
        }
        pending_.clear();
    }

    void shutdown() {
        pending_.clear();
        for (auto& kv : held_) kb_.key(kv.second.key, false);
        held_.clear();
        owner_.fill(-1);
        if (sustain_down_ && cfg_.sustain_key >= 0) kb_.key(cfg_.sustain_key, false);
        sustain_down_ = false;
        kb_.key(KEY_LEFTSHIFT, false);
        kb_.key(KEY_LEFTCTRL, false);
        kb_.sync();
    }

private:
    struct Pending {
        int note;
        Combo kc;
        int bucket;
        int vel;
    };
    struct Held {
        int key;
        Clock::time_point since;
    };

    int fit(int n) const {
        int lo = cfg_.layout == 88 ? 21 : 36;
        int hi = cfg_.layout == 88 ? 108 : 96;
        if (n >= lo && n <= hi) return n;
        if (!cfg_.fold) return -1;
        while (n < lo) n += 12;
        while (n > hi) n -= 12;
        return n;
    }

    int bucket(int vel) const {
        int nb = (int)cfg_.vel_keys.size();
        if (nb == 0) return 0;
        double x = std::pow(vel / 127.0, cfg_.vel_curve);
        int b = (int)(x * nb);
        return std::min(std::max(b, 0), nb - 1);
    }

    void tap(int key) {
        kb_.key(key, true);
        kb_.sync();
        last_down_ = Clock::now();
        sleep_ms(10);
        kb_.key(key, false);
        kb_.sync();
        sleep_ms(3);
    }

    void press_group(size_t i, size_t j) {
        const Mod mod = pending_[i].kc.mod;
        const int b = pending_[i].bucket;

        if (!cfg_.vel_keys.empty() && b != cur_bucket_) {
            tap(cfg_.vel_keys[(size_t)b]);
            cur_bucket_ = b;
        }

        int modkey = mod == Mod::Shift ? KEY_LEFTSHIFT : mod == Mod::Ctrl ? KEY_LEFTCTRL : -1;
        if (modkey >= 0) {

            std::this_thread::sleep_until(last_down_ + Ms(cfg_.mod_hold_ms));
            kb_.key(modkey, true);
            kb_.sync();
            sleep_ms(cfg_.mod_lead_ms);
        }

        for (size_t k = i; k < j; ++k) {
            const Pending& p = pending_[k];
            int prev = owner_[p.kc.key];
            if (prev >= 0) {

                held_.erase(prev);
                kb_.key(p.kc.key, false);
                kb_.sync();
                sleep_ms(cfg_.retrigger_ms);
            }
            kb_.key(p.kc.key, true);
            owner_[p.kc.key] = p.note;
            held_[p.note] = {p.kc.key, Clock::now()};
            last_down_ = Clock::now();
            if (cfg_.verbose)
                std::printf("on    %-4s vel %3d -> %s%s\n", note_name(p.note).c_str(), p.vel,
                            combo_name(p.kc).c_str(),
                            cfg_.vel_keys.empty()
                                ? ""
                                : (" [bucket " + std::to_string(p.bucket + 1) + "]").c_str());
        }
        kb_.sync();

        if (modkey >= 0) {

            std::this_thread::sleep_until(last_down_ + Ms(cfg_.mod_hold_ms));
            kb_.key(modkey, false);
            kb_.sync();
        }
    }

    VirtualKeyboard& kb_;
    const Config& cfg_;
    NoteMap map_;
    std::vector<Pending> pending_;
    std::map<int, Held> held_;
    std::array<int, 256> owner_;
    bool sustain_down_ = false;
    int cur_bucket_ = -1;
    Clock::time_point last_down_{};
};

class MidiIn {
public:
    ~MidiIn() {
        if (seq_) snd_seq_close(seq_);
    }

    bool open(std::string& err) {
        int rc = snd_seq_open(&seq_, "default", SND_SEQ_OPEN_INPUT, SND_SEQ_NONBLOCK);
        if (rc < 0) {
            seq_ = nullptr;
            err = std::string("cannot open the ALSA sequencer: ") + snd_strerror(rc);
            return false;
        }
        snd_seq_set_client_name(seq_, "miditoqwerty");
        port_ = snd_seq_create_simple_port(
            seq_, "MIDI In", SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE,
            SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
        if (port_ < 0) {
            err = std::string("cannot create the ALSA port: ") + snd_strerror(port_);
            return false;
        }
        client_ = snd_seq_client_id(seq_);
        return true;
    }

    void list() const {
        std::printf("Available MIDI input ports:\n");
        int count = 0;
        each_port([&](int c, const char* cname, int p, const char* pname) {
            std::printf("  %3d:%-2d  %s : %s\n", c, p, cname, pname);
            ++count;
        });
        if (!count)
            std::printf("  (none - is the keyboard plugged in? check `aconnect -l`)\n");
    }

    bool connect_spec(const std::string& spec, std::string& err) {
        snd_seq_addr_t addr;
        int rc = snd_seq_parse_address(seq_, &addr, spec.c_str());
        if (rc < 0) {
            err = "no MIDI port matches '" + spec + "' (try --list)";
            return false;
        }
        rc = snd_seq_connect_from(seq_, port_, addr.client, addr.port);
        if (rc < 0 && rc != -EBUSY) {
            err = "cannot connect to '" + spec + "': " + snd_strerror(rc);
            return false;
        }
        std::printf("Connected to MIDI port %d:%d\n", addr.client, addr.port);
        return true;
    }

    int connect_all() {
        int n = 0;
        each_port([&](int c, const char* cname, int p, const char* pname) {
            if (std::strcmp(cname, "Midi Through") == 0) return;
            if (snd_seq_connect_from(seq_, port_, c, p) == 0) {
                std::printf("Connected to %d:%d  %s : %s\n", c, p, cname, pname);
                ++n;
            }
        });
        return n;
    }

    void watch_hotplug() {
        snd_seq_connect_from(seq_, port_, SND_SEQ_CLIENT_SYSTEM, SND_SEQ_PORT_SYSTEM_ANNOUNCE);
    }

    void on_new_port(int c, int p) {
        if (c == SND_SEQ_CLIENT_SYSTEM || c == client_) return;
        snd_seq_client_info_t* ci;
        snd_seq_port_info_t* pi;
        snd_seq_client_info_alloca(&ci);
        snd_seq_port_info_alloca(&pi);
        if (snd_seq_get_any_client_info(seq_, c, ci) < 0) return;
        if (snd_seq_get_any_port_info(seq_, c, p, pi) < 0) return;
        unsigned caps = snd_seq_port_info_get_capability(pi);
        if ((caps & SND_SEQ_PORT_CAP_NO_EXPORT) || !(caps & SND_SEQ_PORT_CAP_READ) ||
            !(caps & SND_SEQ_PORT_CAP_SUBS_READ))
            return;
        const char* cname = snd_seq_client_info_get_name(ci);
        if (std::strcmp(cname, "Midi Through") == 0) return;
        if (snd_seq_connect_from(seq_, port_, c, p) == 0)
            std::printf("Connected to new port %d:%d  %s : %s\n", c, p, cname,
                        snd_seq_port_info_get_name(pi));
    }

    snd_seq_t* seq() const { return seq_; }

private:
    template <class F>
    void each_port(F&& f) const {
        snd_seq_client_info_t* ci;
        snd_seq_port_info_t* pi;
        snd_seq_client_info_alloca(&ci);
        snd_seq_port_info_alloca(&pi);
        snd_seq_client_info_set_client(ci, -1);
        while (snd_seq_query_next_client(seq_, ci) >= 0) {
            int c = snd_seq_client_info_get_client(ci);
            if (c == SND_SEQ_CLIENT_SYSTEM || c == client_) continue;
            snd_seq_port_info_set_client(pi, c);
            snd_seq_port_info_set_port(pi, -1);
            while (snd_seq_query_next_port(seq_, pi) >= 0) {
                unsigned caps = snd_seq_port_info_get_capability(pi);
                if (caps & SND_SEQ_PORT_CAP_NO_EXPORT) continue;
                if (!(caps & SND_SEQ_PORT_CAP_READ) || !(caps & SND_SEQ_PORT_CAP_SUBS_READ))
                    continue;
                f(c, snd_seq_client_info_get_name(ci), snd_seq_port_info_get_port(pi),
                  snd_seq_port_info_get_name(pi));
            }
        }
    }

    snd_seq_t* seq_ = nullptr;
    int port_ = -1;
    int client_ = -1;
};

static void usage(const char* argv0) {
    std::printf(
        "Usage: %s [options]\n"
        "\n"
        "Turns a MIDI keyboard into key presses for Roblox piano games. A key stays\n"
        "held down for as long as you hold the MIDI key.\n"
        "\n"
        "Input / mapping:\n"
        "  -l, --list               list MIDI input ports and exit\n"
        "  -p, --port SPEC          connect to a port: 'client:port' or part of a client name\n"
        "                           (default: all hardware ports, hot-plug aware)\n"
        "  -c, --channel N          only listen to MIDI channel N (1-16), default all\n"
        "  -t, --transpose N        shift all notes by N semitones\n"
        "  -L, --layout 61|88       key layout of the piano (default 88)\n"
        "      --fold               fold out-of-range notes by octaves instead of dropping them\n"
        "      --sustain-key KEY    key held while the sustain pedal is down (default space,\n"
        "                           'none' disables the pedal)\n"
        "\n"
        "Velocity:\n"
        "      --min-velocity N     ignore notes with velocity below N (default 1)\n"
        "      --vel-keys K1,K2,..  tap Kx before a note, one key per velocity bucket, softest\n"
        "                           first, e.g. f1,f2,f3,f4. For games with velocity hotkeys.\n"
        "      --vel-curve G        velocity^G before bucketing (G<1 favours loud buckets,\n"
        "                           G>1 favours soft ones; default 1.0)\n"
        "\n"
        "Timing (milliseconds), raise if the game misbehaves:\n"
        "      --mod-hold MS        keep Shift/Ctrl down this long after a key press (default 20)\n"
        "                           -> raise if sharps/outer octaves sound like the plain note\n"
        "      --mod-lead MS        modifier down before the key (default 3)\n"
        "      --min-hold MS        shortest time a key stays down (default 20)\n"
        "                           -> raise if very short notes vanish\n"
        "      --retrigger MS       gap when a key must be released and struck again (default 5)\n"
        "                           -> raise if repeated notes only sound once\n"
        "      --chord-window MS    batch events arriving within this window (default 2)\n"
        "\n"
        "Other:\n"
        "      --test               play a test scale (plain, sharps, outer octaves) into the\n"
        "                           focused window after 3 seconds, then exit\n"
        "  -v, --verbose            print every note with its velocity and key combo\n"
        "  -h, --help               this :p\n",
        argv0);
}

static bool parse_int(const char* s, int lo, int hi, int& out, const char* what) {
    char* end = nullptr;
    long v = std::strtol(s, &end, 10);
    if (!s[0] || *end || v < lo || v > hi) {
        std::fprintf(stderr, "invalid value for %s: '%s' (expected %d..%d)\n", what, s, lo, hi);
        return false;
    }
    out = (int)v;
    return true;
}

static void run_self_test(Engine& e) {
    std::printf("Self-test starts in 3 seconds - click into the Roblox piano now.\n");
    std::fflush(stdout);
    for (int i = 0; i < 30 && !g_stop; ++i) sleep_ms(100);

    struct Step {
        const char* label;
        std::vector<int> notes;
    };
    const std::vector<Step> steps = {
        {"C major scale (plain keys)", {60, 62, 64, 65, 67, 69, 71, 72}},
        {"sharps (Shift)", {61, 63, 66, 68, 70}},
        {"low outer octave (Ctrl)", {21, 24, 28, 35}},
        {"high outer octave (Ctrl)", {97, 101, 104, 108}},
        {"chord C4 E4 G4 + C#4 F#4", {60, 64, 67, 61, 66}},
    };
    for (const auto& st : steps) {
        if (g_stop) break;
        std::printf("  %s\n", st.label);
        std::fflush(stdout);
        bool chord = std::strncmp(st.label, "chord", 5) == 0;
        if (chord) {
            for (int n : st.notes) e.note_on(0, n, 100);
            e.flush();
            sleep_ms(800);
            for (int n : st.notes) e.note_off(0, n);
        } else {
            for (int n : st.notes) {
                if (g_stop) break;
                e.note_on(0, n, 100);
                e.flush();
                sleep_ms(350);
                e.note_off(0, n);
                sleep_ms(120);
            }
        }
        sleep_ms(500);
    }
    std::printf("Self-test done.\n");
}

int main(int argc, char** argv) {
    Config cfg;
    std::string port_spec;
    bool list_only = false, self_test = false;

    enum {
        OPT_FOLD = 1000, OPT_SUSTAIN, OPT_MINVEL, OPT_VELKEYS, OPT_VELCURVE, OPT_MODHOLD,
        OPT_MODLEAD, OPT_MINHOLD, OPT_RETRIGGER, OPT_CHORD, OPT_TEST
    };
    static const struct option longopts[] = {
        {"list", no_argument, nullptr, 'l'},
        {"port", required_argument, nullptr, 'p'},
        {"channel", required_argument, nullptr, 'c'},
        {"transpose", required_argument, nullptr, 't'},
        {"layout", required_argument, nullptr, 'L'},
        {"fold", no_argument, nullptr, OPT_FOLD},
        {"sustain-key", required_argument, nullptr, OPT_SUSTAIN},
        {"min-velocity", required_argument, nullptr, OPT_MINVEL},
        {"vel-keys", required_argument, nullptr, OPT_VELKEYS},
        {"vel-curve", required_argument, nullptr, OPT_VELCURVE},
        {"mod-hold", required_argument, nullptr, OPT_MODHOLD},
        {"mod-lead", required_argument, nullptr, OPT_MODLEAD},
        {"min-hold", required_argument, nullptr, OPT_MINHOLD},
        {"retrigger", required_argument, nullptr, OPT_RETRIGGER},
        {"chord-window", required_argument, nullptr, OPT_CHORD},
        {"test", no_argument, nullptr, OPT_TEST},
        {"verbose", no_argument, nullptr, 'v'},
        {"help", no_argument, nullptr, 'h'},
        {nullptr, 0, nullptr, 0}};

    int opt;
    while ((opt = getopt_long(argc, argv, "lp:c:t:L:vh", longopts, nullptr)) != -1) {
        int v = 0;
        switch (opt) {
            case 'l': list_only = true; break;
            case 'p': port_spec = optarg; break;
            case 'c':
                if (!parse_int(optarg, 1, 16, v, "--channel")) return 2;
                cfg.channel = v - 1;
                break;
            case 't':
                if (!parse_int(optarg, -96, 96, cfg.transpose, "--transpose")) return 2;
                break;
            case 'L':
                if (!parse_int(optarg, 61, 88, cfg.layout, "--layout")) return 2;
                if (cfg.layout != 61 && cfg.layout != 88) {
                    std::fprintf(stderr, "--layout must be 61 or 88\n");
                    return 2;
                }
                break;
            case OPT_FOLD: cfg.fold = true; break;
            case OPT_SUSTAIN: {
                std::string s = optarg;
                if (s == "none") {
                    cfg.sustain_key = -1;
                } else {
                    cfg.sustain_key = parse_key(s);
                    if (cfg.sustain_key < 0) {
                        std::fprintf(stderr, "unknown key '%s' for --sustain-key\n", optarg);
                        return 2;
                    }
                }
                break;
            }
            case OPT_MINVEL:
                if (!parse_int(optarg, 1, 127, cfg.min_velocity, "--min-velocity")) return 2;
                break;
            case OPT_VELKEYS: {
                std::string s = optarg, tok;
                cfg.vel_keys.clear();
                for (size_t i = 0; i <= s.size(); ++i) {
                    if (i == s.size() || s[i] == ',') {
                        int k = parse_key(tok);
                        if (k < 0) {
                            std::fprintf(stderr, "unknown key '%s' in --vel-keys\n", tok.c_str());
                            return 2;
                        }
                        cfg.vel_keys.push_back(k);
                        tok.clear();
                    } else {
                        tok += s[i];
                    }
                }
                break;
            }
            case OPT_VELCURVE:
                cfg.vel_curve = std::atof(optarg);
                if (cfg.vel_curve <= 0.0) {
                    std::fprintf(stderr, "--vel-curve must be > 0\n");
                    return 2;
                }
                break;
            case OPT_MODHOLD:
                if (!parse_int(optarg, 0, 500, cfg.mod_hold_ms, "--mod-hold")) return 2;
                break;
            case OPT_MODLEAD:
                if (!parse_int(optarg, 0, 500, cfg.mod_lead_ms, "--mod-lead")) return 2;
                break;
            case OPT_MINHOLD:
                if (!parse_int(optarg, 0, 500, cfg.min_hold_ms, "--min-hold")) return 2;
                break;
            case OPT_RETRIGGER:
                if (!parse_int(optarg, 0, 500, cfg.retrigger_ms, "--retrigger")) return 2;
                break;
            case OPT_CHORD:
                if (!parse_int(optarg, 0, 100, cfg.chord_ms, "--chord-window")) return 2;
                break;
            case OPT_TEST: self_test = true; break;
            case 'v': cfg.verbose = true; break;
            case 'h': usage(argv[0]); return 0;
            default: usage(argv[0]); return 2;
        }
    }

    setvbuf(stdout, nullptr, _IOLBF, 0);

    struct sigaction sa;
    std::memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);

    std::string err;
    MidiIn midi;
    if (!self_test || list_only) {
        if (!midi.open(err)) {
            std::fprintf(stderr, "error: %s\n", err.c_str());
            return 1;
        }
    }
    if (list_only) {
        midi.list();
        return 0;
    }

    VirtualKeyboard kb;
    if (!kb.open(err)) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    Engine engine(kb, cfg);

    if (self_test) {
        run_self_test(engine);
        engine.shutdown();
        return 0;
    }

    const bool auto_mode = port_spec.empty();
    if (auto_mode) {
        int n = midi.connect_all();
        if (n == 0)
            std::printf("No MIDI keyboard found yet - waiting for one to be plugged in "
                        "(or use --port).\n");
        midi.watch_hotplug();
    } else if (!midi.connect_spec(port_spec, err)) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }

    std::printf("Layout: %d keys%s | sustain: %s | velocity: %s\n", cfg.layout,
                cfg.fold ? " (folding)" : "",
                cfg.sustain_key < 0 ? "off" : key_name(cfg.sustain_key).c_str(),
                cfg.vel_keys.empty()
                    ? "no keystroke equivalent (use --vel-keys for games with hotkeys)"
                    : (std::to_string(cfg.vel_keys.size()) + " buckets").c_str());
    std::printf("Ready - click into the Roblox piano and play. Ctrl+C to quit.\n");

    snd_seq_t* seq = midi.seq();
    int npfd = snd_seq_poll_descriptors_count(seq, POLLIN);
    std::vector<pollfd> pfds((size_t)npfd);
    snd_seq_poll_descriptors(seq, pfds.data(), (unsigned)npfd, POLLIN);

    while (!g_stop) {
        int r = poll(pfds.data(), (nfds_t)npfd, 250);
        if (r < 0) {
            if (errno == EINTR) continue;
            std::perror("poll");
            break;
        }
        if (r == 0) continue;
        sleep_ms(cfg.chord_ms);

        for (;;) {
            snd_seq_event_t* ev = nullptr;
            int rc = snd_seq_event_input(seq, &ev);
            if (rc == -ENOSPC) {
                std::fprintf(stderr, "warning: ALSA input queue overrun, events were lost\n");
                engine.release_all_notes();
                continue;
            }
            if (rc < 0 || !ev) break;

            switch (ev->type) {
                case SND_SEQ_EVENT_NOTEON:
                    if (ev->data.note.velocity == 0)
                        engine.note_off(ev->data.note.channel, ev->data.note.note);
                    else
                        engine.note_on(ev->data.note.channel, ev->data.note.note,
                                       ev->data.note.velocity);
                    break;
                case SND_SEQ_EVENT_NOTEOFF:
                    engine.note_off(ev->data.note.channel, ev->data.note.note);
                    break;
                case SND_SEQ_EVENT_CONTROLLER:
                    if (ev->data.control.param == 64)
                        engine.pedal(ev->data.control.value);
                    else if (ev->data.control.param == 120 || ev->data.control.param == 123)
                        engine.release_all_notes();
                    break;
                case SND_SEQ_EVENT_PORT_START:
                    if (auto_mode) midi.on_new_port(ev->data.addr.client, ev->data.addr.port);
                    break;
                default: break;
            }
            if (snd_seq_event_input_pending(seq, 0) <= 0) break;
        }
        engine.flush();
    }

    engine.shutdown();
    std::printf("\nBye.\n");
    return 0;
}
