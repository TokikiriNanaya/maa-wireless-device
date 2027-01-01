// MaaWirelessDevice.cpp -- low-latency ControllerUnit DLL for MAA
//
// Replacement for MaaAdbControlUnit.dll that pulls JPEG frames from DroidCast
// (HTTP server on the phone, reached through `adb forward tcp:53516 tcp:53516`)
// and injects taps / swipes through an interactive minitouch agent
// (`adb shell su -c <minitouch> -i` — the reference MAA touch pipeline,
// spawned as root so its /dev/uinput device is trusted by the game).
// Touches are minitouch-only: no silent `adb shell input` fallback at
// runtime. If the agent cannot start the operation fails and the caller
// (MAA core) sees the error — exactly like upstream MinitouchController.
//
// vtable layout MUST match the MaaFramework ControlUnitAPI exactly — see
// src/MaaCore/Controller/MaaFwControlUnitInterface.h in the MAA source.
// Build target: x64, C++17, MSVC, links opencv_world4_maa (for cv::Mat only).

#include <opencv2/core/mat.hpp>     // cv::Mat (frames handed to MAA)
#include <opencv2/imgcodecs.hpp>    // cv::imdecode — libjpeg-turbo JPEG decode

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

// RCDATA resources embedded by resources.rc (DroidCast APK + minitouch).
#define IDR_DROIDCAST_APK 101
#define IDR_MINITOUCH_BIN 102

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

#pragma comment(lib, "Ws2_32.lib")

// ============================================================================
// 1. Interface declarations — MUST stay byte-for-byte identical to MAA's
//    src/MaaCore/Controller/MaaFwControlUnitInterface.h.
// ============================================================================
namespace asst
{
class MaaFwControlUnitAPI
{
public:
    virtual ~MaaFwControlUnitAPI() = default;

    virtual bool connect() = 0;
    virtual bool connected() const = 0;

    virtual bool request_uuid(std::string& uuid) = 0;
    virtual uint64_t get_features() const = 0;

    virtual bool start_app(const std::string& intent) = 0;
    virtual bool stop_app(const std::string& intent) = 0;

    virtual bool screencap(cv::Mat& image) = 0;

    virtual bool click(int x, int y) = 0;
    virtual bool swipe(int x1, int y1, int x2, int y2, int duration) = 0;

    virtual bool touch_down(int contact, int x, int y, int pressure) = 0;
    virtual bool touch_move(int contact, int x, int y, int pressure) = 0;
    virtual bool touch_up(int contact) = 0;

    virtual bool click_key(int key) = 0;
    virtual bool input_text(const std::string& text) = 0;

    virtual bool key_down(int key) = 0;
    virtual bool key_up(int key) = 0;

    virtual bool inactive() = 0;

    virtual void* get_info() const = 0;
};

class MaaFwAdbControlUnitAPI : public MaaFwControlUnitAPI
{
public:
    virtual ~MaaFwAdbControlUnitAPI() = default;

    virtual bool find_device(std::vector<std::string>& devices) = 0;
    virtual bool shell(
        const std::string& cmd,
        std::string& output,
        std::chrono::milliseconds timeout = std::chrono::milliseconds(20000)) = 0;
};
} // namespace asst

// ============================================================================
// 2. Constants & tunables.
// ============================================================================
namespace
{
constexpr int kDroidCastPort = 53516;
// Keep connect short: when the channel is dead MAA polls screencap in a loop,
// and a 3s connect timeout x2 attempts turned each poll into a 6s stall.
constexpr int kDroidCastConnectTimeoutMs = 1000;
constexpr int kJpegHttpTimeoutMs = 8000;

// Swipe pacing follows MAA's authoritative touch recipe for this pipeline —
// the minitouch controller (src/MaaCore/Controller/MinitouchController.cpp).
// Minitouch (and maatouch, its sibling protocol) execute the task duration
// VERBATIM: interpolated move events over `duration ? duration : 200` ms —
// no multiplier is ever applied. (The classic AdbController `input swipe`
// template's ×10 adbSwipeDurationMultiplier and its 0.8 X-distance shrink
// are adb-input-only compensation and are NOT used here — this unit speaks
// minitouch only.) Precise drags (battle deploy 300-450ms, facing
// flicks 150ms, scrolling) must keep their raw authored pace: a slow
// multi-second pull is exactly what made battle deploys drag and
// intermittently fail to land.
//
// Minitouch's anti-fling mechanism is NOT a slow pull: it lands fast at the
// target, dwells (minitouchSwipeExtraEndDelay=150ms), then drags ~100px up
// the -y axis (minitouchExtraSwipeDist=100 / minitouchExtraSwipeDuration=200)
// before lifting — killing residual list momentum. MaaFwAdbController drops
// the extra_swipe flag before it reaches us, so the DLL re-derives the brake
// from gesture shape for horizontal page flips only (see page_flip below).
constexpr int kExtraSwipeDistPx = 100;  // upstream minitouchExtraSwipeDist, in *display* px (1920x1080 space)
constexpr int kExtraSwipeDurMs = 200;   // upstream minitouchExtraSwipeDuration
constexpr int kExtraSwipeEndDwellMs = 150; // upstream minitouchSwipeExtraEndDelay (dwell at end before brake)
// Per-command pacing embedded in the minitouch wire protocol — these mirror
// Minitoucher::DefaultClickDelay / DefaultSwipeDelay in MinitouchController.h.
// Every down/move/up packet carries a trailing `w <ms>` so the on-device agent
// paces the gesture itself; the host then sleeps the accumulated total after
// the last write (official extra_sleep()). Skipping these makes a 200ms swipe
// arrive as an instant flick — the exact fling we are eliminating.
constexpr int kMinitouchClickDelayMs = 50;  // Minitoucher::DefaultClickDelay
constexpr int kMinitouchSwipeDelayMs = 2;   // Minitoucher::DefaultSwipeDelay (also the move interval)

// Official operator/barrier bar top edge in task space (1280x720). MAA
// deploys by dragging a unit out of the bottom bar; the official roi for that
// bar is BattleAvatarReMatch [0, 580, 1280, 140] (y 580..720). Upstream then
// drives the drag with BattleSwipeOper specialParams[2]=2 / [3]=0, i.e.
// slope_in=2 / slope_out=0 — decelerate to a full stop before release. The
// 5-param ControlUnit ABI cannot carry slope, so this DLL re-derives it from
// the gesture geometry (start inside the bar, end on the field < 580).
constexpr int kOperBarTopY = 580;

// ---------------------------------------------------------------------------
// minitouch on-device agent (embedded as IDR_MINITOUCH_BIN, arm64-v8a — the
// reference MAA touch pipeline). Upstream launches the agent INTERACTIVELY
// (`<path> -i`, config.json callMinitouch) and streams the protocol over that
// process's stdin/stdout — NOT the TCP:1111 listener (which binds once and
// then wedges before bind on every relaunch). We spawn
// `adb shell su -c <path> -i` — root because the /dev/uinput device it
// creates inherits its creator's trust level, and Arknights drops every
// touch from an untrusted (shell-created) uinput device — and reproduce MAA's
// MinitouchController event *sequence* (down -> fast interpolated move over
// `duration` ms -> optional dwell 150ms + L-shape brake 100px/200ms -> up)
// over that pipe, which is the only way to get bit-identical fling behaviour
// to the official binary.
// ---------------------------------------------------------------------------
constexpr auto kMinitouchRemotePath = "/data/local/tmp/maa-wireless-device-minitouch";
constexpr int kMinitouchHandshakeTimeoutMs = 5000;

// Horizontal page-flip handling, mirroring MAA's minitouch extra_swipe
// recipe (the only upstream task that needs it is the roguelike squad list,
// `Roguelike@SquadSlowlySwipeToTheRight`, specialParams=[200,1,3,0] where
// index 1 == extra_swipe=true — see ProcessTask.cpp special_params).
//
// MAA's GUI TouchModeTip says it verbatim:
//   "ADB Input 的滑动容易拖飞，为此滑动速度会设置得非常慢，且滑动距离
//    与其他模式不同… MaaFwAdb 不支持额外滑动，依赖额外滑动防止拖飞的
//    页面在该模式下会拖飞。额外滑动是主滑动结束后沿垂直方向追加一小段
//    的｢刹车｣滑动（轨迹类似拐 90° 的 L 形），用于抵消列表惯性。"
//
// Upstream minitouch recipe:
//   MinitouchController::swipe -> minitouch_move(x1,y1, x2,y2, rawDuration)
//     if (extra_swipe && minitouch_extra_swipe_duration > 0) {
//         wait(minitouch_swipe_extra_end_delay=150ms);      // dwell at end
//         minitouch_move(x2,y2, x2, y2 - extra_dist=100, extra_duration=200);
//     }
//     up();
// MaaFwAdbController::swipe discards extra_swipe entirely, so we re-derive
// the brake from gesture shape: horizontal page flips (|dx| dominant, >=2/5
// screen width, start point in the upper 3/4 of the screen) get the L-shape
// brake appended inside the same minitouch gesture; vertical scrolling /
// precise drags keep their exact 1:1 travel and raw duration like minitouch.

// Screencap self-heal: rate-limit channel repairs so we don't hammer the
// phone while it is genuinely unreachable.
constexpr long long kRepairMinIntervalMs = 10000;

// DroidCast resize semantics (verified on device): while the display is
// landscape, a *portrait-written* request (width=720&height=1280) comes back
// as a landscape 1280x720 frame — DroidCast maps the target onto the current
// surface rotation. 1280x720 equals MAA's WindowWidthDefault/HeightDefault:
// the smallest resolution ControlScaleProxy accepts AND the resolution MAA
// templates were authored for, so recognition needs no rescale. Measured
// ~94ms vs ~150ms for the native 2400x1080 capture at equal quality.
constexpr int kRequestW = 720;  // URL parameter (portrait write)
constexpr int kRequestH = 1280;
constexpr int kOutW = 1280;     // landscape frame we hand to MAA
constexpr int kOutH = 720;
#define MAA_WIRELESS_DEVICE_VERSION "2.0.12"

// Path where we stage DroidCast.apk on the device. Survives reconnects
// until reboot.
constexpr auto kDroidCastApkRemote = "/data/local/tmp/MaaWirelessDevice-DroidCast.apk";
constexpr auto kDroidCastLogRemote = "/data/local/tmp/MaaWirelessDevice-droidcast.log";

// HMODULE of this DLL. FindResource must receive *our* module handle —
// nullptr would look in the caller (MAA.exe), which never finds our RCDATA.
// Resolved from the address of a free function in this translation unit.
HMODULE self_module()
{
    static HMODULE h = [] {
        HMODULE m = nullptr;
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(&self_module), &m);
        return m;
    }();
    return h;
}

// ============================================================================
// 3. Plumbing: spawn adb.exe, socket helpers, time.
// ============================================================================
struct SpawnResult
{
    int exit_code = -1;
    std::string out;
};

bool spawn_capture(const std::string& cmd, SpawnResult& res, DWORD timeout_ms = 60000)
{
    SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, TRUE };
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return false;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOA si = { sizeof(si) };
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.hStdOutput = wr;
    si.hStdError  = wr;
    si.wShowWindow = SW_HIDE;

    PROCESS_INFORMATION pi = {};
    std::vector<char> cmdline(cmd.begin(), cmd.end());
    cmdline.push_back('\0');
    BOOL ok = CreateProcessA(nullptr, cmdline.data(), nullptr, nullptr, TRUE,
                             CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(wr);
    if (!ok) {
        CloseHandle(rd);
        return false;
    }

    // Read with timeout.
    std::string out;
    auto deadline = GetTickCount64() + timeout_ms;
    char chunk[4096];
    while (true) {
        DWORD avail = 0;
        if (!PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr)) break;
        if (avail > 0) {
            DWORD got = 0;
            if (!ReadFile(rd, chunk, sizeof(chunk), &got, nullptr) || got == 0) break;
            out.append(chunk, got);
            deadline = GetTickCount64() + timeout_ms;
            continue;
        }
        if (GetTickCount64() > deadline) {
            TerminateProcess(pi.hProcess, 1);
            CloseHandle(pi.hProcess); CloseHandle(pi.hThread); CloseHandle(rd);
            return false;
        }
        if (WaitForSingleObject(pi.hProcess, 0) == WAIT_OBJECT_0) {
            // Drain anything left.
            while (PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
                DWORD got = 0;
                if (!ReadFile(rd, chunk, sizeof(chunk), &got, nullptr) || got == 0) break;
                out.append(chunk, got);
            }
            break;
        }
        Sleep(5);
    }

    DWORD ec = 0;
    GetExitCodeProcess(pi.hProcess, &ec);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread); CloseHandle(rd);
    res.exit_code = (int)ec;
    res.out = std::move(out);
    return true;
}

std::string quote_arg(const std::string& a)
{
    if (a.find(' ') == std::string::npos) return a;
    std::string out = "\"";
    for (char c : a) {
        if (c == '"') out += "\\\"";
        else out += c;
    }
    out += "\"";
    return out;
}

class WsaInit
{
public:
    WsaInit()
    {
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) initialized = false;
        else initialized = true;
    }
    ~WsaInit() { if (initialized) WSACleanup(); }
    bool ok() const { return initialized; }
    bool initialized;
};

// Lazily initialized — DLL has no DllMain.
WsaInit& wsa()
{
    static WsaInit s;
    return s;
}

SOCKET connect_tcp(const char* host, int port, int timeout_ms)
{
    if (!wsa().ok()) return INVALID_SOCKET;
    addrinfo hints = {};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* ai = nullptr;
    if (getaddrinfo(host, std::to_string(port).c_str(), &hints, &ai) != 0 || !ai)
        return INVALID_SOCKET;

    SOCKET s = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (s == INVALID_SOCKET) { freeaddrinfo(ai); return INVALID_SOCKET; }

    // Non-blocking connect with timeout.
    u_long nb = 1;
    ioctlsocket(s, FIONBIO, &nb);
    int rc = ::connect(s, ai->ai_addr, (int)ai->ai_addrlen);
    if (rc == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK) {
        fd_set wfds; FD_ZERO(&wfds); FD_SET(s, &wfds);
        timeval tv = { timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
        rc = select(0, nullptr, &wfds, nullptr, &tv);
        if (rc <= 0) { closesocket(s); freeaddrinfo(ai); return INVALID_SOCKET; }
    } else if (rc == SOCKET_ERROR) {
        closesocket(s); freeaddrinfo(ai); return INVALID_SOCKET;
    }
    nb = 0; ioctlsocket(s, FIONBIO, &nb);
    freeaddrinfo(ai);
    return s;
}

int recv_until(SOCKET s, std::string& buf, const std::string& marker, int timeout_ms)
{
    auto deadline = GetTickCount64() + timeout_ms;
    char chunk[1024];
    while (true) {
        size_t pos = buf.find(marker);
        if (pos != std::string::npos) return (int)(pos + marker.size());
        if (GetTickCount64() > deadline) return -1;
        fd_set rfds; FD_ZERO(&rfds); FD_SET(s, &rfds);
        timeval tv = { 0, 50000 };
        if (select(0, &rfds, nullptr, nullptr, &tv) <= 0) continue;
        int n = ::recv(s, chunk, sizeof(chunk), 0);
        if (n <= 0) return -1;
        buf.append(chunk, n);
    }
}

bool send_all(SOCKET s, const char* data, size_t len)
{
    size_t sent = 0;
    while (sent < len) {
        int n = ::send(s, data + sent, (int)(len - sent), 0);
        if (n <= 0) return false;
        sent += n;
    }
    return true;
}

// ============================================================================
// 4. The unit implementation.
// ============================================================================
class WirelessDeviceUnit : public asst::MaaFwAdbControlUnitAPI
{
public:
    WirelessDeviceUnit(std::string adb, std::string serial)
        : m_adb(std::move(adb)), m_serial(std::move(serial))
    {
    }

    ~WirelessDeviceUnit() override { teardown(); }

    // ---- lifecycle -------------------------------------------------------

    bool connect() override
    {
        if (!wsa().ok()) { diag("wsa init failed"); return false; }
        if (!ensure_attached())  { diag("device not attached"); return false; }
        if (!parse_wm_size_override()) { diag("no valid 16:9 wm size override; run `adb shell wm size 1080x1920` first"); return false; }
        read_sdk();
        // Root is REQUIRED since v2.0.5: the minitouch agent must run as
        // uid 0 so its /dev/uinput device is trusted (uinput inherits its
        // creator's trust level; untrusted uinput touches are silently
        // dropped by the game). No root -> no trusted touch backend -> the
        // connection fails loudly instead of degrading to `input`.
        probe_root();
        if (!m_root) {
            diag("connect failed: su/root unavailable — minitouch agent needs root for a trusted uinput device");
            return false;
        }
        if (!ensure_droidcast()) { diag("droidcast not ready");  return false; }
        if (!request_uuid(m_uuid)) return false;
        // Bring the minitouch agent up eagerly so the first tap/swipe is
        // instant. minitouch IS the touch backend (upstream
        // MinitouchController semantics) — if it cannot come up the
        // connection is reported as failed rather than silently degrading
        // to `input` (which would mask real backend problems and reintroduce
        // the fling semantics the whole agent exists to avoid).
        if (!mt_ensure()) {
            m_mt_broken = false;  // let the next connect attempt retry fresh
            diag("connect failed: minitouch agent unavailable");
            return false;
        }
        m_connected = true;
        diag("connect OK, serial=" + m_serial + " out=1280x720 scale=" +
             std::to_string((double)m_override_w / kOutW) + " sdk=" + std::to_string(m_sdk) +
             " root=" + (m_root ? "1" : "0") +
             " minitouch=" + (mt_alive() ? "1" : "0"));
        return true;
    }

    bool connected() const override { return m_connected; }

    bool request_uuid(std::string& uuid) override
    {
        // Use `adb get-serialno` if available, fall back to a stable hash.
        SpawnResult r;
        if (!adb_call({"get-serialno"}, r, 5000) || r.out.empty()) {
            m_uuid = "wireless-device-local";
        } else {
            // strip trailing whitespace
            while (!r.out.empty() && (r.out.back() == '\n' || r.out.back() == '\r' || r.out.back() == ' '))
                r.out.pop_back();
            m_uuid = r.out;
        }
        uuid = m_uuid;
        return true;
    }

    uint64_t get_features() const override { return 0; }

    bool start_app(const std::string& intent) override
    {
        // MAA's MaaFwAdbController passes only the *package name* here (e.g.
        // "com.hypergryph.arknights"), NOT a package/activity component.
        // `am start -n <bare-package>` throws "Bad component name" and always
        // fails — which made 开始唤醒's 打开客户端 step fail every time.
        // Resolve the launcher activity first when no '/' is present.
        const std::string pkg = intent;
        std::string out;

        if (pkg.find('/') != std::string::npos) {
            bool ok = adb_shell("am start -n " + pkg, out);
            if (!ok) diag("am start -n " + pkg + " failed: " + out);
            return ok;
        }

        std::string component;
        if (resolve_launcher(pkg, component)) {
            if (adb_shell("am start -n " + component, out)) return true;
            diag("am start -n " + component + " failed: " + out);
        }
        else {
            diag("resolve-activity found no launcher for " + pkg);
        }

        // Last resort: let the system pick the main activity.
        return adb_shell("monkey -p " + pkg + " -c android.intent.category.LAUNCHER 1", out);
    }

    // Resolve "com.pkg/com.pkg.MainActivity" for a bare package via
    // `cmd package resolve-activity --brief`. Output lines look like
    //   com.hypergryph.arknights/com.u8.sdk.U8UnityContext
    // (some ROMs prepend a "priority=..." header line, so take the LAST
    // non-empty token that contains '/').
    bool resolve_launcher(const std::string& pkg, std::string& component)
    {
        std::string out;
        if (!adb_shell("cmd package resolve-activity --brief -c android.intent.category.LAUNCHER " + pkg,
                       out, 8000)) {
            return false;
        }
        std::istringstream iss(out);
        std::string line, best;
        while (std::getline(iss, line)) {
            // trailing \r
            while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' '))
                line.pop_back();
            if (line.find('/') == std::string::npos) continue;
            best = line; // keep the last component line (brief prints one)
        }
        if (best.empty()) return false;
        if (best.rfind(pkg, 0) != 0) {
            // Relative activity form "pkg/.Act" is handled below; anything else
            // that isn't our package is suspicious.
            if (best[0] == '.') best = pkg + best;
            else return false;
        }
        component = best;
        return true;
    }

    bool stop_app(const std::string& intent) override
    {
        std::string out;
        return adb_shell("am force-stop " + intent, out);
    }

    // ---- screencap via DroidCast ----------------------------------------

    // Case-insensitive "Content-Length: N" lookup in an HTTP response head.
    static bool http_content_length(const std::string& head, long long& out)
    {
        std::string lower;
        lower.reserve(head.size());
        for (char c : head) {
            lower.push_back((c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c);
        }
        const std::string key = "content-length:";
        size_t p = lower.find(key);
        if (p == std::string::npos) return false;
        p += key.size();
        while (p < lower.size() && (lower[p] == ' ' || lower[p] == '\t')) ++p;
        long long v = 0;
        bool any = false;
        while (p < lower.size() && lower[p] >= '0' && lower[p] <= '9') {
            v = v * 10 + (lower[p] - '0');
            ++p;
            any = true;
        }
        if (!any) return false;
        out = v;
        return true;
    }

    void cap_sock_close()
    {
        if (m_cap_sock != INVALID_SOCKET) {
            closesocket(m_cap_sock);
            m_cap_sock = INVALID_SOCKET;
        }
    }

    // One HTTP/1.1 round-trip over a PERSISTENT connection; returns the JPEG
    // body (empty on failure). Failures are logged so maa_wireless_device.log
    // explains WHY a screencap died (v1.5 silently returned false and left no
    // trace in the log).
    //
    // Why the socket stays open: on this device (wireless adb) a fresh TCP
    // connection per frame costs ~22 ms. The local connect() itself is only
    // 0.7 ms, but adb has to open a new stream to the device for every
    // host-side connection. Measured (25 frames each, Redmi K40 over wifi):
    //   new connection per frame : p50 84 ms, p90 106, max 185
    //   one connection reused    : p50 71 ms, p90  80, max  88
    // Stability verified before adopting: 200 consecutive requests on a single
    // connection with 0 failures, and the socket survives 20 s of idle (only
    // the first frame after a long idle is slower, which does not matter
    // between tasks). Any socket error drops the connection and retries once
    // on a fresh one — no silent degradation, failures still reach MAA.
    bool http_screenshot(std::string& body)
    {
        body.clear();
        std::lock_guard<std::mutex> lk(m_cap_mu);
        const auto t_http0 = GetTickCount64();   // phase timing (diagnostic)
        for (int attempt = 0; attempt < 2; ++attempt) {
            if (m_cap_sock == INVALID_SOCKET) {
                m_cap_sock = connect_tcp("127.0.0.1", kDroidCastPort, kDroidCastConnectTimeoutMs);
                if (m_cap_sock == INVALID_SOCKET) {
                    diag("screencap: connect 127.0.0.1:" + std::to_string(kDroidCastPort) +
                         " failed (forward/droidcast down?)");
                    return false;
                }
            }

            // Ask DroidCast to downscale to 1280x720 *on the device* (portrait
            // write -> landscape 720p frame, see constants above). This cuts
            // encode time + bytes on the wire vs the native 2400x1080 frame.
            // No `Connection: close` -> HTTP/1.1 keep-alive, socket reused.
            const std::string req =
                "GET /screenshot?format=jpeg&width=" + std::to_string(kRequestW) +
                "&height=" + std::to_string(kRequestH) +
                "&quality=85 HTTP/1.1\r\n"
                "Host: localhost\r\n\r\n";

            if (!send_all(m_cap_sock, req.data(), req.size())) {
                diag("screencap: send request failed");
                cap_sock_close();
                continue;
            }

            // Read the response head, then exactly Content-Length body bytes.
            // Unlike the old "read until the peer closes" loop this returns as
            // soon as the body is complete (the peer no longer closes it).
            std::string raw;
            raw.reserve(512 * 1024);
            char chunk[16 * 1024];
            auto deadline = GetTickCount64() + kJpegHttpTimeoutMs;
            size_t hdr_end = std::string::npos;
            long long content_len = -1;
            while (true) {
                if (hdr_end != std::string::npos && content_len >= 0 &&
                    (long long)(raw.size() - (hdr_end + 4)) >= content_len) {
                    break;  // body complete
                }
                fd_set rfds; FD_ZERO(&rfds); FD_SET(m_cap_sock, &rfds);
                timeval tv = { 0, 50000 };
                int sr = select(0, &rfds, nullptr, nullptr, &tv);
                if (sr <= 0) {
                    if (GetTickCount64() > deadline) break;
                    continue;
                }
                int n = ::recv(m_cap_sock, chunk, sizeof(chunk), 0);
                if (n <= 0) break;  // peer closed / error
                raw.append(chunk, n);
                deadline = GetTickCount64() + kJpegHttpTimeoutMs;
                if (hdr_end == std::string::npos) {
                    hdr_end = raw.find("\r\n\r\n");
                    if (hdr_end != std::string::npos &&
                        !http_content_length(raw.substr(0, hdr_end), content_len)) {
                        diag("screencap: response without Content-Length");
                        break;
                    }
                }
            }

            if (hdr_end == std::string::npos || content_len < 0) {
                diag("screencap: malformed http response");
                cap_sock_close();
                continue;
            }
            if ((long long)(raw.size() - (hdr_end + 4)) < content_len) {
                diag("screencap: no response from droidcast (hung?)");
                cap_sock_close();
                continue;
            }
            body.assign(raw, hdr_end + 4, (size_t)content_len);
            // A valid JPEG always starts with FFD8.
            if (body.size() < 4 || (uint8_t)body[0] != 0xFF || (uint8_t)body[1] != 0xD8) {
                diag("screencap: response is not a jpeg (size=" + std::to_string(body.size()) + ")");
                cap_sock_close();
                continue;
            }
            m_last_http_ms = (int)(GetTickCount64() - t_http0);   // phase timing
            return true;
        }
        return false;
    }

    // Decode JPEG body into image. Returns false when the frame itself is
    // unusable (bad jpeg / portrait orientation) — these are NOT channel
    // failures and must not trigger a repair.
    //
    // Decoding goes through cv::imdecode (the same libjpeg-turbo build the
    // MAA client already ships in opencv_world4_maa.dll): measured ~2-3x
    // faster than the bundled stb_image on 1280x720 frames, and it returns
    // BGR directly so the per-pixel R/B swap loop is gone entirely.
    // IMREAD_IGNORE_ORIENTATION pins the semantics to stb's (no EXIF
    // rotation — DroidCast writes raw screen captures with no EXIF).
    // The input Mat is a header over `body` (no copy); imdecode reads it
    // synchronously and allocates a fresh output buffer per call.
    bool decode_screenshot(const std::string& body, cv::Mat& image)
    {
        const auto t_dec0 = GetTickCount64();   // phase timing (diagnostic)
        cv::Mat buf(1, (int)body.size(), CV_8UC1, const_cast<char*>(body.data()));
        cv::Mat decoded = cv::imdecode(buf, cv::IMREAD_COLOR | cv::IMREAD_IGNORE_ORIENTATION);
        if (decoded.empty()) return false;

        // MAA (ControlScaleProxy) only accepts 16:9 *landscape* frames, and
        // the smallest one it takes is 1280x720 (WindowWidthDefault/Height).
        // DroidCast already downscales on the device when asked (see the URL
        // above); this block is a safety net for the rare case DroidCast
        // ignores the params and returns the native frame (e.g. 2400x1080):
        // squash it back into 1280x720 here. A portrait frame (h > w) means
        // the device/game is not in landscape; the official channel fails
        // there too (screencap returns 9:16 and ControlScaleProxy rejects
        // it), so refuse with a hint instead of handing MAA a 9:16 image.
        if (decoded.rows > decoded.cols) {
            diag("portrait frame " + std::to_string(decoded.cols) + "x" +
                 std::to_string(decoded.rows) +
                 "; hold the device landscape / enter an in-game landscape screen (MAA needs 16:9)");
            return false;
        }
        const int w = decoded.cols;
        const int h = decoded.rows;
        const int target_w = kOutW;   // 1280
        const int target_h = kOutH;   // 720

        if (target_w == w && target_h == h) {
            // Same size — BGR straight out of imdecode, zero copy (the
            // decoded buffer is freshly allocated per call, so sharing it
            // with the caller is safe).
            image = decoded;
            m_last_dec_ms = (int)(GetTickCount64() - t_dec0);   // phase timing
            return true;
        }

        // Pre-compute source-pixel maps so the inner loop is a single
        // dependent load + 3 byte writes (nearest neighbour, same mapping
        // as before — source is already BGR so no channel swap).
        image.create(target_h, target_w, CV_8UC3);
        uint8_t* dst = image.ptr<uint8_t>();
        const uint8_t* rgb = decoded.ptr<uint8_t>();
        {
            std::vector<int> row_map(target_h);
            std::vector<int> col_map(target_w);
            for (int y = 0; y < target_h; ++y) row_map[y] = (int)((long long)y * h / target_h);
            for (int x = 0; x < target_w; ++x) col_map[x] = (int)((long long)x * w / target_w);

            for (int y = 0; y < target_h; ++y) {
                const uint8_t* src_row = rgb + (size_t)row_map[y] * w * 3;
                uint8_t* dst_row = dst + (size_t)y * target_w * 3;
                for (int x = 0; x < target_w; ++x) {
                    const uint8_t* s = src_row + (size_t)col_map[x] * 3;
                    uint8_t* d = dst_row + (size_t)x * 3;
                    d[0] = s[0];
                    d[1] = s[1];
                    d[2] = s[2];
                }
            }
        }
        m_last_dec_ms = (int)(GetTickCount64() - t_dec0);   // phase timing
        return !image.empty();
    }

    bool adb_forward_remove(int port)
    {
        std::ostringstream cmd;
        cmd << quote_arg(m_adb);
        if (!m_serial.empty()) cmd << " -s " << m_serial;
        cmd << " forward --remove tcp:" << port;
        SpawnResult r;
        return spawn_capture(cmd.str(), r, 3000) && r.exit_code == 0;
    }

    // Rebuild the whole chain (adb attach -> DroidCast -> forward) after a
    // screencap failure, rate-limited. Caller retries once after this.
    void repair_channel()
    {
        std::lock_guard<std::mutex> lk(m_chan_mu);
        const auto now = GetTickCount64();
        if (now - m_last_repair_ms < kRepairMinIntervalMs) return;
        m_last_repair_ms = now;
        diag("repairing screenshot channel (droidcast/forward)");

        // The rebuilt forward invalidates any cached screencap socket.
        cap_sock_close();
        ensure_attached();
        // Kill stale DroidCast and drop a possibly zombie forward first.
        adb_shell("pkill -f com.rayworks.droidcast.Main");
        adb_forward_remove(kDroidCastPort);
        if (ensure_droidcast()) {
            diag("channel repaired");
        }
        else {
            diag("channel repair FAILED (device offline?)");
        }
    }

    bool screencap(cv::Mat& image) override
    {
        std::string body;
        if (http_screenshot(body)) {
            if (!decode_screenshot(body, image)) return false;
        }
        else {
            // Channel-level failure: try to self-heal once, then one more shot.
            repair_channel();
            if (!http_screenshot(body)) return false;
            if (!decode_screenshot(body, image)) return false;
        }
        diag_track_frame(body.size());
        return true;
    }

    // ---- screencap phase timing (diagnostic) -------------------------------
    // Rolling samples of the two phases so maa_wireless_device.log can answer
    // "where did the frame time go" without a profiler: HTTP round trip
    // (connect/reuse + transfer + device encode) vs host decode.
    void diag_track_frame(size_t body_bytes)
    {
        m_diag_http.push_back(m_last_http_ms);
        m_diag_dec.push_back(m_last_dec_ms);
        m_diag_bytes.push_back((long long)body_bytes);
        if (m_diag_http.size() > 512) m_diag_http.erase(m_diag_http.begin());
        if (m_diag_dec.size() > 512) m_diag_dec.erase(m_diag_dec.begin());
        if (m_diag_bytes.size() > 512) m_diag_bytes.erase(m_diag_bytes.begin());
        if (++m_diag_frames % 200 != 0) return;
        diag("screencap phases n=" + std::to_string(m_diag_frames) +
             " http p50=" + std::to_string(diag_p50(m_diag_http)) +
             " p90=" + std::to_string(diag_p90(m_diag_http)) +
             " dec p50=" + std::to_string(diag_p50(m_diag_dec)) +
             " p90=" + std::to_string(diag_p90(m_diag_dec)) +
             " bytes p50=" + std::to_string(diag_p50(m_diag_bytes)) +
             " p90=" + std::to_string(diag_p90(m_diag_bytes)));
    }
    static int diag_p50(std::vector<long long>& v)
    {
        if (v.empty()) return -1;
        std::vector<long long> s(v);
        std::sort(s.begin(), s.end());
        return (int)s[s.size() / 2];
    }
    static int diag_p90(std::vector<long long>& v)
    {
        if (v.empty()) return -1;
        std::vector<long long> s(v);
        std::sort(s.begin(), s.end());
        return (int)s[std::min<size_t>(s.size() - 1, (size_t)(s.size() * 0.9))];
    }

    // ---- touch via minitouch socket (minitouch-only) ---------------------
    //
    // Coordinate spaces: MAA's ControlScaleProxy converts task coordinates
    // into *our screencap Mat pixel space* (1280x720) before calling us.
    // Every touch therefore arrives in the 1280x720 task frame and is
    // converted straight to the touch panel's native coordinates inside
    // mt_xy() using the banner max_x/max_y over kOutW/kOutH (the exact
    // Minitoucher::scale() in upstream MinitouchController.h) — never via
    // the wm-size override (multiplying by override would exceed the
    // panel's native X axis and InputReader silently drops the event).

    // ---- minitouch backend ----------------------------------------------
    //
    // The reference MAA touch pipeline (MinitouchController.cpp) talks the
    // minitouch protocol to an interactive agent: upstream's callMinitouch
    // runs `<minitouch> -i` on an adb shell and streams `d`/`m`/`u`/`c`/`w`
    // commands into its stdin while reading the `^` banner from stdout.
    // This backend spawns the same interactive child under root (`su -c` —
    // a uinput device inherits the trust of its creator, and untrusted
    // uinput touches are silently dropped by the game) and reproduces the
    // official event sequence bit-for-bit (down -> interpolated move over
    // `duration` ms -> optional dwell 150ms + L-shape brake -> up).
    bool mt_send(const std::string& s)
    {
        if (!mt_alive()) {
            // A pipe that once worked means the agent CAN run: clear the
            // hard-failure latch so the next touch retries a full restart
            // (self-heal for a dropped adb transport / killed agent).
            mt_close();
            m_mt_broken = false;
            return false;
        }
        // Keep the agent's `$` echoes drained so its stdout pipe can never
        // fill and stall the agent mid-gesture.
        mt_consume_stdout();
        DWORD wrote = 0;
        if (!WriteFile(m_mt_stdin, s.data(), (DWORD)s.size(), &wrote, nullptr) ||
            wrote != s.size()) {
            diag("minitouch write failed -> restart agent on next touch");
            mt_close();
            m_mt_broken = false;
            return false;
        }
        return true;
    }

    // Try to bring the minitouch agent up. Returns true when a live
    // interactive process is ready. There is NO fallback: callers treat a
    // failure as a failed operation (upstream MinitouchController does the
    // same — its click/swipe just return false when the touch connection
    // is down), so a broken backend is always visible instead of silently
    // switching to `adb shell input`.
    bool mt_ensure()
    {
        if (mt_alive()) return true;
        if (m_mt_broken) return false;  // start already hard-failed this session
        if (!mt_start_agent()) {
            m_mt_broken = true;
            diag("minitouch agent start failed");
            return false;
        }
        if (!mt_handshake()) {
            mt_close();
            m_mt_broken = true;
            diag("minitouch handshake failed");
            return false;
        }
        diag("minitouch online: contacts=" + std::to_string(m_mt_contacts) +
             " max=" + std::to_string(m_mt_max_x) + "x" + std::to_string(m_mt_max_y) +
             " pressure=" + std::to_string(m_mt_max_pressure) +
             " orient=" + std::to_string(m_mt_orientation));
        return true;
    }

    // The adb shell child is alive as long as its process handle hasn't
    // signalled and both pipes are still open.
    bool mt_alive() const
    {
        return m_mt_proc != nullptr && m_mt_stdin != nullptr && m_mt_stdout != nullptr &&
               WaitForSingleObject(m_mt_proc, 0) == WAIT_TIMEOUT;
    }

    // Non-blocking drain of whatever the agent echoed (its `$` prompts and
    // any stderr), so the pipe never fills and the agent never blocks on
    // output. Called before every write.
    void mt_consume_stdout()
    {
        if (!m_mt_stdout) return;
        char chunk[512];
        for (;;) {
            DWORD avail = 0;
            if (!PeekNamedPipe(m_mt_stdout, nullptr, 0, nullptr, &avail, nullptr)) return;
            if (avail == 0) return;
            DWORD got = 0;
            if (!ReadFile(m_mt_stdout, chunk, sizeof(chunk), &got, nullptr) || got == 0) return;
        }
    }

    void mt_close()
    {
        // Graceful shutdown: closing our stdin handle makes the agent read
        // EOF and exit, which ends the adb shell child. Give it a moment,
        // then force-kill.
        if (m_mt_proc) {
            if (m_mt_stdin) { CloseHandle(m_mt_stdin); m_mt_stdin = nullptr; }
            if (WaitForSingleObject(m_mt_proc, 1000) == WAIT_TIMEOUT) {
                TerminateProcess(m_mt_proc, 1);
                WaitForSingleObject(m_mt_proc, 1000);
            }
            CloseHandle(m_mt_proc);
            m_mt_proc = nullptr;
        }
        if (m_mt_stdin) { CloseHandle(m_mt_stdin); m_mt_stdin = nullptr; }
        if (m_mt_stdout) { CloseHandle(m_mt_stdout); m_mt_stdout = nullptr; }
    }

    // Stage the embedded minitouch binary and spawn `adb shell <path> -i` —
    // the exact interactive invocation upstream uses (config.json
    // callMinitouch). Commands flow into the child's stdin; the `^` banner
    // arrives on stdout. No su, no adb forward, no on-device cleanup: the
    // agent's lifetime is bound to our child process.
    bool mt_start_agent()
    {
        if (!push_resource(IDR_MINITOUCH_BIN, kMinitouchRemotePath)) {
            diag("push minitouch binary failed");
            return false;
        }
        // Best-effort exec bit. The pushed file is owned by the shell user,
        // so this needs no root; tolerate failure (adb push files already
        // run, but an explicit chmod matches upstream's ChmodBin).
        adb_shell(std::string("chmod 700 ") + kMinitouchRemotePath);

        SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, TRUE };
        HANDLE in_rd = nullptr, in_wr = nullptr;   // child stdin:  we write
        HANDLE out_rd = nullptr, out_wr = nullptr; // child stdout: we read
        if (!CreatePipe(&in_rd, &in_wr, &sa, 0)) return false;
        if (!CreatePipe(&out_rd, &out_wr, &sa, 0)) {
            CloseHandle(in_rd);
            CloseHandle(in_wr);
            return false;
        }
        // Only the child's ends may be inherited; if the parent-held ends
        // leaked into the child, EOF signalling would never fire (the child
        // would keep a duplicate of the write end alive).
        SetHandleInformation(in_wr, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(out_rd, HANDLE_FLAG_INHERIT, 0);

        STARTUPINFOA si = { sizeof(si) };
        si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
        si.hStdInput = in_rd;
        si.hStdOutput = out_wr;
        si.hStdError = out_wr;  // merge stderr so a failed start is visible
        si.wShowWindow = SW_HIDE;

        std::ostringstream cmd;
        cmd << quote_arg(m_adb);
        if (!m_serial.empty()) cmd << " -s " << m_serial;
        // Spawn minitouch under root so the agent process runs as uid 0.
        // uinput devices inherit the trust level of the creating process:
        // when the agent runs as the unprivileged shell user (uid=2000) the
        // resulting /dev/uinput device is marked untrusted, and the Arknights
        // Unity front-end silently drops every touch routed through it
        // (live-device A/B on 2026-09-07: minitouch-as-shell 0% / 0.16% screen
        // delta on the squad list swipe and the stage-start "开始突袭"
        // button; minitouch-as-root 3.33% / 100% complete page flip; `input
        // tap` is unaffected because it dispatches through the system server's
        // InputManager, not through an uinput device). Starting as root
        // promotes the uinput device to trusted, restoring event-for-event
        // parity with upstream MAA's MinitouchController.
        //
        // NOTE: the command MUST be `su -c "<path> -i"` (not `su 0 <path> -i`).
        // On Magisk the bare `su 0 cmd` form spawns the target without wiring
        // its stdio, so minitouch never prints its banner and the handshake
        // times out (v2.0.4 field log: "minitouch handshake timeout; agent
        // said:" -> silent `adb shell input` fallback, which reintroduces the
        // input-swipe fling semantics the whole minitouch backend exists to
        // avoid — deploys visibly dragged but dropped short). `su -c` execs
        // the command through a shell that carries stdio across, verified
        // live on 2026-09-07 (banner "v 1" printed through the same pipe).
        cmd << " shell su -c " << quote_arg(std::string(kMinitouchRemotePath) + " -i");
        std::string c = cmd.str();
        std::vector<char> cmdline(c.begin(), c.end());
        cmdline.push_back('\0');

        PROCESS_INFORMATION pi = {};
        const BOOL ok = CreateProcessA(nullptr, cmdline.data(), nullptr, nullptr, TRUE,
                                       CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
        // Parent drops its copies of the child's ends.
        CloseHandle(in_rd);
        CloseHandle(out_wr);
        if (!ok) {
            diag("spawn minitouch shell failed: " + c);
            CloseHandle(in_wr);
            CloseHandle(out_rd);
            return false;
        }
        CloseHandle(pi.hThread);
        m_mt_proc = pi.hProcess;
        m_mt_stdin = in_wr;
        m_mt_stdout = out_rd;
        return true;
    }

    // Read the agent's banner line `^ max_contacts max_x max_y max_pressure`.
    // Per official MinitouchController::call_and_hup_minitouch: banner sizes
    // are taken "大者作 X" — max_x is the larger value, max_y the smaller.
    // Combined with screen_to_touch using kOutW/kOutH (NOT wm override) and
    // the banner-native orientation rotation, this matches the official
    // Minitoucher::scale() output for 1280x720 task coordinates.
    bool mt_handshake()
    {
        std::string buf;
        auto deadline = GetTickCount64() + kMinitouchHandshakeTimeoutMs;
        while (GetTickCount64() < deadline) {
            size_t pos = buf.find('^');
            if (pos != std::string::npos) {
                size_t eol = buf.find('\n', pos);
                if (eol != std::string::npos) {
                    int c = 0, x = 0, y = 0, p = 0;
                    if (std::sscanf(buf.c_str() + pos + 1, "%d %d %d %d", &c, &x, &y, &p) == 4 &&
                        c > 0 && x > 0 && y > 0) {
                        m_mt_contacts = c;
                        m_mt_max_x = std::max(x, y);  // official: 取较大值为 x
                        m_mt_max_y = std::min(x, y);  // 取较小值为 y
                        m_mt_max_pressure = p;
                        mt_read_orientation();
                        return true;
                    }
                    return false; // banner reached but unparsable
                }
            }
            // Child died before the banner -> fail fast.
            if (WaitForSingleObject(m_mt_proc, 0) == WAIT_OBJECT_0) return false;
            DWORD avail = 0;
            if (!PeekNamedPipe(m_mt_stdout, nullptr, 0, nullptr, &avail, nullptr)) return false;
            if (avail == 0) { Sleep(20); continue; }
            char chunk[256];
            DWORD got = 0;
            if (!ReadFile(m_mt_stdout, chunk, sizeof(chunk), &got, nullptr) || got == 0) {
                return false;
            }
            buf.append(chunk, got);
        }
        // Timeout: surface whatever the agent printed (often the reason).
        diag("minitouch handshake timeout; agent said: " + buf);
        return false;
    }

    // SurfaceFlinger rotation (0-3) — what MinitouchController::screen_to_touch
    // uses to rotate the task coordinate (1280x720) into the touch panel's
    // native frame. Historically MAA's official path reads this with
    //   `dumpsys input | grep SurfaceOrientation`
    // but Android 13 / MIUI-class ROMs no longer emit that string — the
    // SurfaceOrientation key only existed in older dumpsys output. Without a
    // value m_mt_orientation stays at 0 and mt_xy() falls into the default
    // branch `(x*xs, y*ys)`; for this device's fts_ts panel (X∈[0,8639],
    // Y∈[0,19199], original banner before swap) that sends panel X≈14549 for
    // the Terminal button (970,161), which is silently dropped by InputReader
    // because it exceeds the uinput ABS_X max — exactly the "no reaction"
    // symptom. We therefore fall back through several dumpsys shapes until
    // one yields a valid 0..3 orientation; first successful parser wins.
    void mt_read_orientation()
    {
        std::string out;

        auto first_digit_0_3 = [](const std::string& s) -> int {
            for (char ch : s) {
                if (ch >= '0' && ch <= '3') return ch - '0';
            }
            return -1;
        };

        // Primary: dumpsys window mCurrentRotation=ROTATION_<deg> — present
        // on every Android version we target; convert degrees to the 0..3
        // SurfaceOrientation scale.
        if (adb_shell("dumpsys window | grep mCurrentRotation=ROTATION_", out, 4000) && !out.empty()) {
            auto pos = out.find("mCurrentRotation=ROTATION_");
            if (pos != std::string::npos) {
                pos += std::string("mCurrentRotation=ROTATION_").size();
                int deg = 0;
                for (int i = 0; i < 3 && pos + i < out.size(); ++i) {
                    char c = out[pos + i];
                    if (c < '0' || c > '9') break;
                    deg = deg * 10 + (c - '0');
                }
                int orient = -1;
                if (deg ==   0) orient = 0;
                else if (deg ==  90) orient = 1;
                else if (deg == 180) orient = 2;
                else if (deg == 270) orient = 3;
                if (orient >= 0) { m_mt_orientation = orient; return; }
            }
        }

        // Fallback: dumpsys input "Viewport INTERNAL: displayId=0, ..., orientation=N"
        // — this is the SDK 31+ form, also carries orientation per display.
        out.clear();
        if (adb_shell("dumpsys input | grep \"Viewport INTERNAL: displayId=0\"", out, 4000) && !out.empty()) {
            auto p = out.find("orientation=");
            if (p != std::string::npos) {
                int v = first_digit_0_3(out.substr(p + std::string("orientation=").size()));
                if (v >= 0) { m_mt_orientation = v; return; }
            }
        }

        // Legacy: official MAA SurfaceOrientation key (older ROMs / emulators).
        out.clear();
        if (adb_shell("dumpsys input | grep SurfaceOrientation | grep -m 1 -o -E [0-9]", out, 4000) && !out.empty()) {
            int v = first_digit_0_3(out);
            if (v >= 0) { m_mt_orientation = v; return; }
        }

        // Last resort: any Orientation: <0..3> line in dumpsys input.
        out.clear();
        if (adb_shell("dumpsys input | grep -E \"Orientation: [0-3]\" | grep -m 1 -o -E \"[0-3]\"", out, 4000) && !out.empty()) {
            int v = first_digit_0_3(out);
            if (v >= 0) m_mt_orientation = v;
        }
    }

    // Map a point in *task* space (1280x720 — MAA's canonical resolution that
    // the vtable already speaks) into minitouch native touch coordinates.
    // Base is a line-for-line replica of Minitoucher::scale() in
    // MinitouchController.h: banner max_x / kOutW and max_y / kOutH are the
    // per-axis scalings, then SurfaceOrientation (0-3) rotates into the
    // panel's native frame. Truncation (static_cast<int>) is intentional —
    // official uses it, and it keeps our wire coordinates bit-identical.
    //
    // Letterbox compensation (v2.0.6): the wm size override (e.g. 1080x1920
    // on a 1080x2400 panel) centers 16:9 content inside the PHYSICAL panel —
    // left/right black bars of (2400-1920)/2 px each in landscape. minitouch
    // raw space spans the FULL physical panel (max_x = long side ≈ 2400x8),
    // NOT the logical content, so scaling task coords across the full range
    // would stretch the 1920-wide content over the 2400-wide panel — every
    // tap pushed outward by up to 25% at the screen edges, exact only at the
    // center. Fix: shrink the horizontal scale by content/physical and add
    // half the leftover bar width as an offset, mapping task space into the
    // CENTERED content window. Vertical needs no correction: content height
    // equals panel height (no top/bottom bars). Official MAA never does this
    // because it screenshots the physical extent — no override, no letterbox.
    std::pair<int, int> mt_xy(int x, int y) const
    {
        // If the physical panel is wider than the 16:9 override, screen-x is
        // stretched across the letterboxed full range; remap onto the centered
        // content window (see comment above). m_phys_w == 0 -> xoff=0, xs=full
        // range: bit-identical to the official / pre-v2.0.6 mapping.
        double xoff = 0.0;
        double xs = (double)m_mt_max_x / kOutW;
        if (m_phys_w > m_override_w && m_override_w > 0 && m_phys_w > 0) {
            const double content_window = m_mt_max_x * (double)m_override_w / m_phys_w;
            xs = content_window / kOutW;
            xoff = (m_mt_max_x - content_window) / 2.0;
        }
        const double ys = (double)m_mt_max_y / kOutH;
        auto mk = [](double a, double b) {
            return std::make_pair((int)a, (int)b);  // truncate, like official scale()
        };
        switch (m_mt_orientation) {
        // Orientation 1/3 (portrait-natural phones, this device) and 0/2
        // (landscape-natural devices) both carry screen-x on the panel long
        // axis when the game is landscape — the axis the letterbox lives on.
        // Every case applies the same offset+rescale to its x term; with no
        // Physical size (m_phys_w==0) xoff=0 and xs is full-range, so these
        // reduce to the official Minitoucher::scale() formulas unchanged.
        case 1: return mk(m_mt_max_y - y * ys, (int)(xoff + x * xs));
        case 2: return mk((int)(m_mt_max_x - (xoff + x * xs)), m_mt_max_y - y * ys);
        case 3: return mk(y * ys, (int)(m_mt_max_x - (xoff + x * xs)));
        default: return mk((int)(xoff + x * xs), y * ys);
        }
    }

    // Protocol primitives. Each packet ends with `w <ms>` (plus an explicit
    // commit `c`) exactly like official down_cmd/move_cmd/up_cmd, and every
    // wait is accumulated so the host can sleep the total after the gesture
    // (official Minitoucher::extra_sleep). wait_ms=0 emits no `w` at all —
    // used by the touch_down/move/up ABI, where MAA core paces the calls.
    bool mt_down(int x, int y, int wait_ms = kMinitouchClickDelayMs, int contact = 0)
    {
        auto [tx, ty] = mt_xy(x, y);
        if (!mt_send("d " + std::to_string(contact) + ' ' + std::to_string(tx) + ' ' +
                     std::to_string(ty) + ' ' + std::to_string(m_mt_max_pressure) + "\nc\n")) {
            return false;
        }
        return mt_wait(wait_ms);
    }
    bool mt_move(int x, int y, int wait_ms = kMinitouchSwipeDelayMs, int contact = 0)
    {
        auto [tx, ty] = mt_xy(x, y);
        if (!mt_send("m " + std::to_string(contact) + ' ' + std::to_string(tx) + ' ' +
                     std::to_string(ty) + ' ' + std::to_string(m_mt_max_pressure) + "\nc\n")) {
            return false;
        }
        return mt_wait(wait_ms);
    }
    bool mt_up(int wait_ms = kMinitouchClickDelayMs, int contact = 0)
    {
        if (!mt_send("u " + std::to_string(contact) + "\nc\n")) return false;
        return mt_wait(wait_ms);
    }
    bool mt_wait(int ms)
    {
        if (ms <= 0) return true;
        m_mt_wait_acc += ms;
        return mt_send("w " + std::to_string(ms) + "\n");
    }
    // extra_sleep() replica: block the host until the agent's embedded waits
    // have drained, so the next gesture/screencap cannot overtake this one.
    void mt_drain()
    {
        if (m_mt_wait_acc > 0) Sleep((DWORD)m_mt_wait_acc);
        m_mt_wait_acc = 0;
    }

    // Full minitouch click at a task-space point (1280x720). Official
    // MinitouchController::click is exactly down() then up(); the 50ms press
    // is the DefaultClickDelay embedded in each packet, and extra_sleep()=100ms.
    bool mt_click_dev(int x, int y)
    {
        bool ok = mt_down(x, y, kMinitouchClickDelayMs) && mt_up(kMinitouchClickDelayMs);
        if (ok) mt_drain();
        return ok;
    }

    // Full minitouch swipe at task-space points (1280x720), replicating
    // MinitouchController::swipe + SwipeHelper::interpolate_swipe:
    //   down(x1,y1) [w50]
    //     -> interpolated moves over `duration ? duration : 200` ms — cubic
    //        spline at 2ms steps, each move carrying its own w2 (this is what
    //        makes the gesture take real wall-clock time on the device)
    //     -> curve is cubic_spline(slope_in, slope_out): upstream deploy
    //        drags pass slope_in=2/slope_out=0 (BattleSwipeOper) so the
    //        finger decelerates to a stop on the tile before release; all
    //        other swipes use the default (1,1) linear pace. The ControlUnit
    //        ABI drops these, so oper_drag (re-derived from the bar geometry
    //        in swipe()) selects the same pair.
    //     -> when page_flip (L-shape anti-fling): wait 150ms at the end, then
    //        drag kExtraSwipeDistPx (100 task px) straight up the -y axis
    //        over kExtraSwipeDurMs (200ms), then up
    //     -> otherwise up immediately after the final move
    // The socket stays open across the whole gesture so the finger never
    // lifts mid-way — this is exactly what `input swipe` cannot express.
    bool mt_swipe_dev(int x1, int y1, int x2, int y2, int duration, bool page_flip, bool oper_drag)
    {
        const int dur = duration > 0 ? duration : 200;  // minitouchSwipeDefaultDuration

        auto cubic = [oper_drag](double t) {
            // upstream defaults when no slope is passed (ControllerAPI
            // default args) and BattleSwipeOper (specialParams[2]/[3]) for
            // operator-bar deploy drags.
            const double s0 = oper_drag ? 2.0 : 1.0;
            const double s1 = oper_drag ? 0.0 : 1.0;
            const double b = -(2 * s0 + s1 - 3);
            const double c = -(-s0 - s1 + 2);
            return s0 * t + b * t * t + c * t * t * t;
        };
        // std::lerp is C++20; this TU builds as C++17, so spell it out.
        auto lerp = [](double a, double b, double t) { return a + (b - a) * t; };
        auto move_to = [&](int px, int py) { return mt_move(px, py, kMinitouchSwipeDelayMs); };

        // bounds_check replica (upstream interpolate_swipe): a point whose
        // minitouch raw coordinates fall outside the panel range is skipped
        // (continue) rather than sent; the exact endpoint is only moved to
        // when it is in range. mt_xy() emits (panel-x, panel-y) pairs whose
        // valid ranges are the banner max_x/max_y — captured here as the
        // short/long extents of m_mt_max_{x,y} (which normalizes them to
        // landscape long/short). Orientation 1/3 carry screen-x on the long
        // extent and screen-y on the short, 0/2 the reverse, so per-axis the
        // two extents are swapped: the check must accept points inside the
        // short x long domain — both components within [0,long] and at least
        // one within [0,short]. A check against long-for-first/short-for-
        // second (what 178805b shipped) rejected every point with task x >
        // (short_extent - xoff)/xs — all right-side operator-bar drags —
        // silently shrinking large swipes to a bare down+up (deploy never
        // picked the operator up; measured 401ms -> ~100ms per swipe).
        auto raw_ok = [&](int px, int py) {
            auto [rx, ry] = mt_xy(px, py);
            const int lo = std::min(m_mt_max_x, m_mt_max_y);  // short extent
            const int hi = std::max(m_mt_max_x, m_mt_max_y);  // long extent
            if (rx < 0 || ry < 0 || rx > hi || ry > hi) return false;
            return rx <= lo || ry <= lo;  // one axis sits on the short extent
        };

        if (!mt_down(x1, y1, kMinitouchClickDelayMs)) return false;
        bool ok = true;
        // Same iteration as interpolate_swipe: t = interval..duration-interval,
        // then a final move to the exact endpoint (only when in range).
        for (int t = kMinitouchSwipeDelayMs; t < dur && ok; t += kMinitouchSwipeDelayMs) {
            double p = cubic((double)t / dur);
            int cx = (int)lerp((double)x1, (double)x2, p);
            int cy = (int)lerp((double)y1, (double)y2, p);
            if (!raw_ok(cx, cy)) continue;  // out-of-range point: skip (upstream bounds_check)
            ok = move_to(cx, cy);
        }
        if (ok && raw_ok(x2, y2)) ok = move_to(x2, y2);  // ensure exact endpoint

        if (ok && page_flip && y2 > 0) {
            ok = mt_wait(kExtraSwipeEndDwellMs);  // dwell: kill residual velocity
            // L-shape brake straight up the -y axis, 100 display px over 200ms —
            // the same interpolate loop as the main swipe.
            const int BY = std::max(0, y2 - kExtraSwipeDistPx);
            for (int t = kMinitouchSwipeDelayMs; t < kExtraSwipeDurMs && ok; t += kMinitouchSwipeDelayMs) {
                double p = (double)t / kExtraSwipeDurMs;
                int cy = (int)lerp((double)y2, (double)BY, p);
                ok = move_to(x2, cy);
            }
            if (ok) ok = move_to(x2, BY);
        }
        if (ok) ok = mt_up(kMinitouchClickDelayMs);
        if (ok) mt_drain();
        return ok;
    }

    bool click(int x, int y) override
    {
        std::lock_guard<std::mutex> lk(m_touch_mu);
        // Out-of-range click: upstream MinitouchController::click only logs
        // (Log.error "click point out of range") and still sends the tap —
        // same here, the minitouch agent just clamps nothing.
        if (x < 0 || x >= kOutW || y < 0 || y >= kOutH) {
            diag("click point out of range: " + std::to_string(x) + "," + std::to_string(y));
        }
        // Click goes through the minitouch uinput agent (mt_click_dev ->
        // mt_down + mt_up with DefaultClickDelay=50ms) — exactly upstream
        // MinitouchController::click (down then up, no input-tap hybrid).
        // The agent runs under `su -c` (root) so its uinput device is
        // trusted; see mt_start_agent for the live-device A/B that pinned
        // trust level as the root cause of the v2.0.2/2.0.3 "tap swallowed"
        // symptom. Coordinate space is the MAA task space (1280x720) —
        // mt_xy() converts it to the banner's panel coordinates using
        // Minitoucher::scale().
        //
        // minitouch-only: when the agent cannot be (re)started this returns
        // false and MAA core retries/reports — never a silent input tap.
        if (!mt_ensure()) return false;
        return mt_click_dev(x, y);
    }

    bool swipe(int x1, int y1, int x2, int y2, int duration) override
    {
        std::lock_guard<std::mutex> lk(m_touch_mu);

        // Start point must be on screen; the end point may leave it — exactly
        // upstream MinitouchController::swipe: out-of-range p1 is clamped to
        // the screen (Log.warn there), p2 is passed through untouched.
        if (x1 < 0 || x1 >= kOutW || y1 < 0 || y1 >= kOutH) {
            diag("swipe point1 out of range: " + std::to_string(x1) + "," + std::to_string(y1));
            x1 = std::clamp(x1, 0, kOutW - 1);
            y1 = std::clamp(y1, 0, kOutH - 1);
        }

        // Brake gate (re-derives MAA's lost extra_swipe flag): horizontal
        // page flip — dx dominant (>2x dy), at least ~2/5 of the device
        // width, and the finger must START in the upper ~3/4 of the screen.
        // The only upstream task that needs the brake is the squad-list flip
        // (dx=-1160, dy=0, y≈310, Roguelike@SquadSlowlySwipeToTheRight).
        // Gating on shape + start zone keeps the brake away from vertical
        // scrolls, precise drags, and the battle bottom-bar: an operator
        // dragged horizontally out of the deployment bar to a far tile starts
        // at y≈590+ (dev y≈885+) and must NOT be treated as a list flip.
        // Task-space dimensions (kOutW/kOutH) are enough for shape/zone tests.
        const long long dx = (long long)x2 - x1;
        const long long dy = (long long)y2 - y1;
        const bool page_flip = std::llabs(dx) > 2 * std::llabs(dy) &&
                               std::llabs(dx) >= kOutW * 2 / 5 &&
                               y1 <= kOutH * 3 / 4;

        // Deploy drag (operator / barrier / drone out of the bottom bar):
        // start inside the operator bar (y >= kOperBarTopY), end on the
        // field. Upstream BattleHelper::deploy_oper drives exactly this
        // gesture with BattleSwipeOper slope_in=2 / slope_out=0 (decelerate
        // to a stop before release); every other swipe keeps the default
        // slope (1,1) linear pace.
        const bool oper_drag = y1 >= kOperBarTopY && y2 < kOperBarTopY;

        if (x1 == x2 && y1 == y2) {
            // Zero-length swipe == tap at the target point. Routed through
            // the minitouch uinput agent so the entire touch surface — taps
            // and real swipes — shares one event stream identical to
            // upstream MinitouchController. No input fallback.
            if (!mt_ensure()) return false;
            return mt_click_dev(x2, y2);
        }

        // Primary (and only) backend: minitouch reproduces the official
        // event sequence (down -> interpolated moves at 2ms steps -> optional
        // dwell 150ms + 100px L-shape brake -> up), which `input swipe`
        // structurally cannot (a single input swipe lifts at full velocity,
        // so fast flips always fling). No input-swipe fallback: if the agent
        // is unavailable this operation fails and MAA core sees it.
        if (!mt_ensure()) return false;
        return mt_swipe_dev(x1, y1, x2, y2, duration, page_flip, oper_drag);
    }

    // Multi-touch gestures (MAA's precise-input path). Minitouch keeps the
    // contact on the same socket across down/move/up — no `input motionevent`
    // anywhere (minitouch-only, like upstream).
    bool touch_down(int contact, int x, int y, int /*pressure*/) override
    {
        std::lock_guard<std::mutex> lk(m_touch_mu);
        // wait_ms=0: MAA core paces the precise gesture itself.
        if (!mt_ensure()) return false;
        return mt_down(x, y, 0, contact);
    }
    bool touch_move(int contact, int x, int y, int /*pressure*/) override
    {
        std::lock_guard<std::mutex> lk(m_touch_mu);
        if (!mt_ensure()) return false;
        return mt_move(x, y, 0, contact);
    }
    bool touch_up(int contact) override
    {
        std::lock_guard<std::mutex> lk(m_touch_mu);
        if (!mt_ensure()) return false;
        return mt_up(0, contact);
    }

    // ---- keyboard / text ------------------------------------------------

    bool click_key(int key) override
    {
        std::string out;
        return adb_shell("input keyevent " + std::to_string(key), out);
    }
    bool input_text(const std::string& text) override
    {
        // Replace spaces with %s for `input text`.
        std::string esc = text;
        for (char& c : esc) if (c == ' ') c = '%';
        std::string out;
        return adb_shell("input text " + quote_arg(esc), out);
    }
    bool key_down(int /*key*/) override { return true; }
    bool key_up(int /*key*/) override   { return true; }

    bool inactive() override { return true; }
    void* get_info() const override { return nullptr; }

    bool find_device(std::vector<std::string>& devices) override
    {
        // Plain `adb devices` — no -s filter here, this runs before the unit
        // is attached.
        SpawnResult r;
        std::ostringstream cmd;
        cmd << quote_arg(m_adb) << " devices";
        if (!spawn_capture(cmd.str(), r, 4000)) return false;
        std::istringstream iss(r.out);
        std::string line;
        while (std::getline(iss, line)) {
            if (line.empty() || line[0] == '*' || line.find("List of devices") != std::string::npos)
                continue;
            // "<serial>\t<state>"
            auto tab = line.find('\t');
            if (tab != std::string::npos) {
                devices.push_back(line.substr(0, tab));
            }
        }
        return !devices.empty();
    }

    bool shell(const std::string& cmd, std::string& output,
               std::chrono::milliseconds timeout) override
    {
        return adb_shell(cmd, output, (DWORD)timeout.count());
    }

private:
    // ---- adb plumbing ---------------------------------------------------

    bool read_sdk()
    {
        std::string out;
        if (!adb_shell("getprop ro.build.version.sdk", out, 4000)) return false;
        while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' '))
            out.pop_back();
        m_sdk = std::atoi(out.c_str());
        return m_sdk > 0;
    }

    // Does `su` grant a root shell? Magisk answers `su -c id` with uid=0.
    // Since v2.0.5 this is a HARD gate: the minitouch agent is spawned via
    // `su -c <path> -i` (trusted uinput), so without root the touch backend
    // cannot exist — connect() fails rather than running untrusted.
    bool probe_root()
    {
        std::string out;
        const bool ok = adb_shell("su -c id", out, 5000);
        m_root = ok && out.find("uid=0") != std::string::npos;
        diag(std::string("root probe: ") +
             (m_root ? "root available (su -c id -> uid=0)"
                     : "NO ROOT — minitouch agent cannot run as uid 0; touch backend unavailable"));
        return m_root;
    }

    bool android_ge(int sdk) const { return m_sdk >= sdk; }

    bool adb_call(std::initializer_list<const char*> args, SpawnResult& r, DWORD timeout_ms)
    {
        std::ostringstream cmd;
        cmd << quote_arg(m_adb);
        if (!m_serial.empty()) cmd << " -s " << m_serial;
        for (auto a : args) cmd << ' ' << quote_arg(a);
        return spawn_capture(cmd.str(), r, timeout_ms);
    }

    bool adb_shell(const std::string& remote_cmd, std::string& out, DWORD timeout_ms = 20000)
    {
        std::ostringstream full;
        full << quote_arg(m_adb);
        if (!m_serial.empty()) full << " -s " << m_serial;
        full << " shell " << quote_arg(remote_cmd);
        SpawnResult r;
        if (!spawn_capture(full.str(), r, timeout_ms)) return false;
        out = std::move(r.out);
        return r.exit_code == 0;
    }

    // Convenience overload for fire-and-forget shell commands whose output we
    // don't need (e.g. pkill / chmod).
    bool adb_shell(const std::string& remote_cmd)
    {
        std::string discard;
        return adb_shell(remote_cmd, discard);
    }

    // Stage our embedded RCDATA resource (DroidCast APK) onto the device by
    // writing it to a temp file and `adb push`ing it.
    bool push_resource(int resid, const std::string& remote)
    {
        // CRITICAL: FindResource with a null hModule looks in the *caller's*
        // module (MAA.exe) — our RCDATA lives in this DLL. Pass our own
        // HMODULE (see self_module() above).
        HMODULE hSelf = self_module();
        if (!hSelf) {
            OutputDebugStringA("[MaaWirelessDevice] self_module() failed\n");
            return false;
        }
        HRSRC hr = FindResourceA(hSelf, MAKEINTRESOURCEA(resid), RT_RCDATA);
        if (!hr) {
            OutputDebugStringA("[MaaWirelessDevice] RCDATA resource not found\n");
            return false;
        }
        HGLOBAL hg = LoadResource(hSelf, hr);
        if (!hg) return false;
        const uint8_t* data = static_cast<const uint8_t*>(LockResource(hg));
        DWORD size = SizeofResource(hSelf, hr);
        if (!data || size == 0) return false;
        return push_embedded(data, size, remote);
    }

    bool push_embedded(const uint8_t* data, size_t size, const std::string& remote)
    {
        wchar_t tmpdir[MAX_PATH] = { 0 };
        if (!GetTempPathW(MAX_PATH, tmpdir)) return false;
        std::wstring base = tmpdir;
        // Local filename mirrors the remote (last path component), with a
        // unique prefix to avoid collisions across multiple instances.
        auto slash = remote.find_last_of('/');
        std::string leaf = slash == std::string::npos ? remote : remote.substr(slash + 1);
        for (char c : leaf) if (c == '/' || c == '\\') c = '_';
        wchar_t tmp_path[MAX_PATH] = { 0 };
        GetTempFileNameW(base.c_str(), L"mfc", 0, tmp_path);
        std::wstring local_w = tmp_path;
        // Overwrite the empty GetTempFileNameW-created file with our content.
        HANDLE hf = CreateFileW(local_w.c_str(), GENERIC_WRITE, 0, nullptr,
                                CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hf == INVALID_HANDLE_VALUE) return false;
        DWORD wrote = 0;
        BOOL ok = WriteFile(hf, data, (DWORD)size, &wrote, nullptr);
        CloseHandle(hf);
        if (!ok || wrote != size) { DeleteFileW(local_w.c_str()); return false; }

        // Convert wide path to UTF-8 for adb.
        char utf8[MAX_PATH * 3] = { 0 };
        WideCharToMultiByte(CP_UTF8, 0, local_w.c_str(), -1, utf8, sizeof(utf8), nullptr, nullptr);

        std::ostringstream cmd;
        cmd << quote_arg(m_adb);
        if (!m_serial.empty()) cmd << " -s " << m_serial;
        cmd << " push \"" << utf8 << "\" " << remote;
        SpawnResult r;
        bool pushed = spawn_capture(cmd.str(), r, 30000) && r.exit_code == 0;
        DeleteFileW(local_w.c_str());
        return pushed;
    }

    bool adb_forward(const std::string& local, const std::string& remote)
    {
        std::ostringstream cmd;
        cmd << quote_arg(m_adb);
        if (!m_serial.empty()) cmd << " -s " << m_serial;
        cmd << " forward " << local << ' ' << remote;
        SpawnResult r;
        return spawn_capture(cmd.str(), r, 4000) && r.exit_code == 0;
    }

    // ---- lifecycle helpers ----------------------------------------------

    void diag(const std::string& msg)
    {
        // Best-effort local log next to MAA.exe (maa_wireless_device.log). Never fatal.
        FILE* f = nullptr;
        if (fopen_s(&f, "maa_wireless_device.log", "a") == 0) {
            fprintf(f, "[%llu] %s\n", (unsigned long long)GetTickCount64(), msg.c_str());
            fclose(f);
        }
    }

    // `adb connect` if this is a host:port wireless device that is not yet in
    // `adb devices`. MAA does NOT pre-connect for ControlUnit plugins — the
    // official unit does this internally. Without it every `-s <serial>`
    // command below fails instantly (~90ms connect failures in MAA logs).
    bool ensure_attached()
    {
        if (m_serial.find(':') == std::string::npos) {
            return true; // plain USB serial: assumed attached
        }
        // List devices WITHOUT -s: a not-yet-attached serial makes a
        // filtered `devices` invocation error out.
        SpawnResult r;
        std::ostringstream cmd;
        cmd << quote_arg(m_adb) << " devices";
        if (!spawn_capture(cmd.str(), r, 4000)) { diag("adb devices spawn failed"); return false; }
        if (r.out.find(m_serial) != std::string::npos) return true;

        cmd.str(""); cmd.clear();
        cmd << quote_arg(m_adb) << " connect " << quote_arg(m_serial);
        SpawnResult c;
        if (!spawn_capture(cmd.str(), c, 8000)) { diag("adb connect spawn failed"); return false; }
        diag("adb connect rc=" + std::to_string(c.exit_code) + " out=" + c.out);
        return c.exit_code == 0 && c.out.find("connected") != std::string::npos;
    }

    bool tcp_probe(int port, int timeout_ms)
    {
        SOCKET s = connect_tcp("127.0.0.1", port, timeout_ms);
        if (s == INVALID_SOCKET) return false;
        closesocket(s);
        return true;
    }

    // Make sure the DroidCast HTTP service is up and forwarded. Fast path:
    // if the local port already answers, do nothing (keeps the existing
    // MediaProjection session alive across MAA reconnects).
    bool ensure_droidcast()
    {
        if (tcp_probe(kDroidCastPort, 300)) return true;

        // Kill any stale instance, stage the APK, (re)start, forward, wait.
        adb_shell("pkill -f com.rayworks.droidcast.Main");
        if (!push_resource(IDR_DROIDCAST_APK, kDroidCastApkRemote)) {
            diag("push droidcast apk failed");
            return false;
        }
        std::string out;
        std::string cmd = std::string("setsid sh -c 'CLASSPATH=") + kDroidCastApkRemote +
            " nohup app_process /system/bin com.rayworks.droidcast.Main " +
            "> " + kDroidCastLogRemote + " 2>&1 < /dev/null &'";
        if (!adb_shell(cmd, out, 6000)) {
            diag("start droidcast failed: " + out);
            return false;
        }
        if (!adb_forward("tcp:" + std::to_string(kDroidCastPort),
                         "tcp:" + std::to_string(kDroidCastPort))) {
            diag("adb forward droidcast failed");
            return false;
        }
        // app_process needs a moment to bind 53516.
        for (int i = 0; i < 24; ++i) {
            if (tcp_probe(kDroidCastPort, 300)) return true;
            Sleep(250);
        }
        diag("droidcast never answered on tcp:" + std::to_string(kDroidCastPort));
        return false;
    }

    // Read `adb shell wm size` and extract an "Override size: WxH" line. The
    // override sets the logical-natural display dimensions that MAA's docs
    // (device/android.html#更改分辨率) ask users to apply for non-16:9 phones.
    // Returns true and populates m_override_w on success; rejects anything
    // whose aspect ratio isn't ~16:9 with the same tolerance as MAA's
    // ControlScaleProxy (|w/h - 16/9| > 1e-7).
    bool parse_wm_size_override()
    {
        std::string out;
        if (!adb_shell("wm size", out, 3000)) {
            diag("`adb shell wm size` failed");
            return false;
        }
        int w = 0, h = 0;
        const std::string marker = "Override size: ";
        size_t pos = out.find(marker);
        if (pos == std::string::npos) {
            diag("no Override size in `wm size`; run `adb shell wm size 1080x1920`");
            return false;
        }
        if (std::sscanf(out.c_str() + pos + marker.size(), "%dx%d", &w, &h) != 2 || w <= 0 || h <= 0) {
            diag("malformed Override size in `wm size`");
            return false;
        }
        // Match ControlScaleProxy: the effective (landscape) ratio must equal
        // 1280/720 within 1e-7. `adb shell wm size WxH` is written in the
        // device's natural (portrait) orientation, so the docs' canonical
        // command is `wm size 1080x1920` — a 9:16 portrait write that becomes
        // 16:9 once the landscape game occupies the display. Accept either
        // write direction and normalise to (wide, tall).
        constexpr double kAllowedRatio = 1280.0 / 720.0;
        int wide = std::max(w, h);
        int tall = std::min(w, h);
        double r = static_cast<double>(wide) / static_cast<double>(tall);
        if (std::fabs(r - kAllowedRatio) > 1e-7) {
            diag("override aspect ratio not 16:9; got " + std::to_string(w) + "x" + std::to_string(h));
            return false;
        }
        // The same `wm size` output also carries the physical panel size
        // ("Physical size: WxH", natural orientation). Landscape long/short
        // sides are max/min of the two numbers, exactly like the override.
        // Missing line is not fatal — mt_xy() then keeps the old full-range
        // mapping (identical to official MAA, which never runs an override).
        int pw = 0, ph = 0;
        const std::string pmarker = "Physical size: ";
        size_t ppos = out.find(pmarker);
        if (ppos != std::string::npos &&
            std::sscanf(out.c_str() + ppos + pmarker.size(), "%dx%d", &pw, &ph) == 2 &&
            pw > 0 && ph > 0) {
            m_phys_w = std::max(pw, ph);
            m_phys_h = std::min(pw, ph);
        }
        else {
            m_phys_w = m_phys_h = 0;
            diag("no Physical size in `wm size`; tap letterbox compensation disabled");
        }
        m_override_w = wide;
        diag("wm size override: " + std::to_string(w) + "x" + std::to_string(h) +
             " physical: " + std::to_string(m_phys_w) + "x" + std::to_string(m_phys_h));
        return true;
    }

    void teardown()
    {
        // Best-effort: close the agent's stdin -> it exits -> the adb shell
        // child dies with it. Adb may already be gone at MAA shutdown —
        // failures are harmless.
        mt_close();
        cap_sock_close();
    }

    std::string m_adb;
    std::string m_serial;
    std::string m_uuid;
    bool m_connected = false;
    // Landscape long side of the `adb shell wm size` 16:9 override (e.g. 1920).
    // Used ONLY to compute the centered content window ratio (m_override_w /
    // m_phys_w) for touch mapping in mt_xy(); screencap always outputs 1280x720.
    int m_override_w = 0;
    // Physical panel size in landscape (wide, tall), parsed from the same
    // `wm size` output as the override (e.g. 2400x1080 panel with a 1920x1080
    // override). The minitouch raw space spans the FULL physical panel, so a
    // smaller 16:9 override is letterboxed (black bars) inside it — mt_xy()
    // needs this ratio to map task coords into the centered content window.
    // 0/0 when `wm size` reported no Physical size line (rare) -> mt_xy keeps
    // the full-range mapping as a safe fallback.
    int m_phys_w = 0;
    int m_phys_h = 0;
    int m_sdk = 0;   // ro.build.version.sdk; read at connect (swipe path)
    std::mutex m_touch_mu;
    std::mutex m_chan_mu;
    // Persistent DroidCast HTTP connection (see http_screenshot): reused
    // across frames because a fresh connection costs ~22 ms on wireless adb.
    // http_screenshot() holds m_cap_mu while using the socket; repair_channel()
    // closes it on the same screencap thread *after* http_screenshot() has
    // returned (locks are never nested — no deadlock). Worst case in a
    // pathological concurrent call is one dropped frame + one retry.
    SOCKET m_cap_sock = INVALID_SOCKET;
    std::mutex m_cap_mu;
    // Screencap phase timing (diagnostic): last frame's phases + rolling
    // window, summarised into maa_wireless_device.log every 200 frames.
    int m_last_http_ms = 0;
    int m_last_dec_ms = 0;
    std::vector<long long> m_diag_http, m_diag_dec, m_diag_bytes;
    long long m_diag_frames = 0;
    long long m_last_repair_ms = 0;
    // ---- minitouch agent state (see mt_* above) -------------------------
    // Since v2.0.5 the agent runs as `adb shell su -c <path> -i` — root so
    // the /dev/uinput device it creates is trusted (uinput inherits its
    // creator's trust level; an untrusted device gets its touches silently
    // dropped by the game). Interactive child whose stdin/stdout pipes we
    // own — no socket, no forward. m_mt_broken latches a hard agent start
    // failure so per-touch mt_ensure() calls don't re-push / re-spawn the
    // binary on every gesture; a pipe write failure / process death clears
    // the latch, permitting one self-heal restart cycle.
    HANDLE m_mt_proc = nullptr;    // adb shell su -c <path> -i process
    HANDLE m_mt_stdin = nullptr;   // we write protocol commands here
    HANDLE m_mt_stdout = nullptr;  // we read the `^` banner / `$` prompts here
    bool m_root = false;
    bool m_mt_broken = false;
    int m_mt_contacts = 0;
    int m_mt_max_x = 0;
    int m_mt_max_y = 0;
    int m_mt_max_pressure = 0;
    int m_mt_orientation = 0;      // SurfaceOrientation 0-3 (dumpsys input)
    long long m_mt_wait_acc = 0;   // accumulated embedded waits (extra_sleep)
};

// Adapter for MAA v6.23.5+'s MaaFwController (TouchMode = "MaaFw"). Stock Core
// hardcodes Linux KEY_ESC = 1 when loading MaaLinuxControlUnit, whereas our
// click_key() runs Android `input keyevent` (KEYCODE_ESCAPE = 111); map only 1
// so other keycodes (including native 111 from patched Core) pass unchanged.
class WirelessDeviceMaaFwUnit final : public WirelessDeviceUnit
{
public:
    using WirelessDeviceUnit::WirelessDeviceUnit;

    bool click_key(int key) override
    {
        return WirelessDeviceUnit::click_key(key == 1 ? 111 : key);
    }
};

// Minimal string-field lookup for the flat extras JSON passed to Create().
// Handles escaped backslashes/quotes; returns fallback when absent.
std::string extract_json_string(const std::string& js, const std::string& key, const std::string& fallback)
{
    std::string needle = "\"" + key + "\"";
    size_t pos = js.find(needle);
    if (pos == std::string::npos) return fallback;
    pos = js.find(':', pos + needle.size());
    if (pos == std::string::npos) return fallback;
    pos = js.find('"', pos + 1);
    if (pos == std::string::npos) return fallback;
    std::string out;
    for (size_t i = pos + 1; i < js.size(); ++i) {
        char c = js[i];
        if (c == '"') return out;
        if (c == '\\' && i + 1 < js.size()) {
            char next = js[++i];
            out.push_back(next == 'n' ? '\n' : next);
        } else {
            out.push_back(c);
        }
    }
    return fallback;
}

} // namespace (anonymous)

// ============================================================================
// 5. C exports (MaaFramework ControlUnit ABI).
//    NOTE: must stay OUTSIDE the anonymous namespace — functions there get
//    internal linkage and would not be visible to GetProcAddress.
// ============================================================================
extern "C" __declspec(dllexport) const char* MaaAdbControlUnitGetVersion()
{
    return "MaaWirelessDevice-" MAA_WIRELESS_DEVICE_VERSION;
}

// Exports for MaaFwController plugin slot. "MaaLinuxControlUnit" matches stock
// MAA v6.23.5+ whitelist (renamed DLL in MAA root); "MaaWirelessDevice" is for
// custom-unit directories / our maintenance branch where control_unit is a free
// library stem. extras JSON carries "adb" and "address".
extern "C" __declspec(dllexport) const char* MaaLinuxControlUnitGetVersion()
{
    return "MaaWirelessDevice-" MAA_WIRELESS_DEVICE_VERSION "-maafw";
}

static asst::MaaFwControlUnitAPI* create_maafw_unit(const char* extras_json)
{
    const std::string js = extras_json ? extras_json : "";
    const std::string adb = extract_json_string(js, "adb", "adb");
    std::string address = extract_json_string(js, "address", "");
    if (address.empty()) address = extract_json_string(js, "serial", "");
    return new WirelessDeviceMaaFwUnit(adb, address);
}

extern "C" __declspec(dllexport) asst::MaaFwControlUnitAPI* MaaLinuxControlUnitCreate(
    const char* extras_json)
{
    return create_maafw_unit(extras_json);
}

extern "C" __declspec(dllexport) void MaaLinuxControlUnitDestroy(
    asst::MaaFwControlUnitAPI* unit)
{
    delete unit;
}

// Custom filename convention for auto-discovered plugins placed in control_units/
// (MaaWirelessDevice.dll exports MaaWirelessDeviceCreate/GetVersion/Destroy).
extern "C" __declspec(dllexport) const char* MaaWirelessDeviceGetVersion()
{
    return "MaaWirelessDevice-" MAA_WIRELESS_DEVICE_VERSION "-plugin";
}

extern "C" __declspec(dllexport) asst::MaaFwControlUnitAPI* MaaWirelessDeviceCreate(
    const char* extras_json)
{
    return create_maafw_unit(extras_json);
}

extern "C" __declspec(dllexport) void MaaWirelessDeviceDestroy(
    asst::MaaFwControlUnitAPI* unit)
{
    delete unit;
}

extern "C" __declspec(dllexport) asst::MaaFwAdbControlUnitAPI* MaaAdbControlUnitCreate(
    const char* adb_path,
    const char* address,
    uint64_t /*screencap_method*/,
    uint64_t /*input_method*/,
    const char* /*config*/,
    const char* /*agent_binary_dir*/)
{
    return new WirelessDeviceUnit(
        adb_path ? std::string(adb_path) : std::string("adb"),
        address  ? std::string(address)  : std::string());
}

extern "C" __declspec(dllexport) void MaaAdbControlUnitDestroy(
    asst::MaaFwAdbControlUnitAPI* unit)
{
    delete unit;
}

// Standard MSVC entry point — no work to do.
BOOL APIENTRY DllMain(HMODULE /*h*/, DWORD r, LPVOID /*l*/)
{
    if (r == DLL_PROCESS_ATTACH || r == DLL_THREAD_ATTACH || r == DLL_THREAD_DETACH)
        return TRUE;
    return TRUE;
}