#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <gl/GL.h>

#include "fbx_scene.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace fbxv;

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

// Control IDs
enum ControlId {
    ID_BTN_OPEN_FOLDER = 1001,
    ID_BTN_OPEN_FILE,
    ID_BTN_PIN_CHAR,
    ID_BTN_UNPIN_CHAR,
    ID_BTN_SKELETON,
    ID_BTN_WIREFRAME,
    ID_BTN_GRID,
    ID_BTN_LOCK_CAM,
    ID_BTN_FRAME,
    ID_BTN_PREV,
    ID_BTN_NEXT,
    ID_EDIT_SEARCH,
    ID_LIST_FILES,
    ID_STATIC_STATS,
    ID_BTN_PLAY,
    ID_BTN_RESTART,
    ID_COMBO_CLIP,
    ID_TRACK_SCRUB,
    ID_STATIC_TIME,
    ID_COMBO_SPEED,
    ID_CHK_LOOP,
    ID_VIEWPORT_GL
};

struct FileItem {
    std::wstring name;
    std::wstring full_path;
    uintmax_t size = 0;
};

struct AppState {
    HWND hwnd = nullptr;
    HWND gl_hwnd = nullptr;
    HDC gl_dc = nullptr;
    HGLRC gl_rc = nullptr;

    HFONT ui_font = nullptr;
    HFONT mono_font = nullptr;
    HBRUSH bg_brush = nullptr;
    HBRUSH panel_brush = nullptr;
    HBRUSH input_brush = nullptr;

    // UI Controls
    HWND btn_open_folder = nullptr, btn_open_file = nullptr, btn_pin = nullptr, btn_unpin = nullptr;
    HWND btn_skel = nullptr, btn_wire = nullptr, btn_grid = nullptr, btn_lock_cam = nullptr, btn_frame = nullptr;
    HWND btn_prev = nullptr, btn_next = nullptr, edit_search = nullptr, list_files = nullptr, static_stats = nullptr;
    HWND btn_play = nullptr, btn_restart = nullptr, combo_clip = nullptr, track_scrub = nullptr;
    HWND static_time = nullptr, combo_speed = nullptr, chk_loop = nullptr;

    // Playlist
    std::vector<FileItem> files;
    std::vector<int> filtered_indices;
    int active_index = -1;

    // Scene & Character Pin
    std::unique_ptr<FbxScene> scene;
    std::unique_ptr<FbxScene> pinned_char;
    std::wstring pinned_name;
    std::vector<AnimClip> active_clips;
    int active_clip_idx = 0;

    // Playback
    bool is_playing = true;
    bool is_scrubbing = false;
    bool loop = true;
    double anim_time = 0.0;
    double speed = 1.0;

    // Render toggles
    bool show_skeleton = false;
    bool auto_skeleton = false;
    bool wireframe = false;
    bool show_grid = true;
    bool lock_cam = false;

    // Orbit camera
    Vec3 cam_target{0, 1, 0};
    float cam_dist = 4.0f;
    float cam_yaw = 35.0f;
    float cam_pitch = 20.0f;
    bool dragging_orbit = false;
    bool dragging_pan = false;
    POINT last_mouse{0, 0};
    int vp_w = 800, vp_h = 600;
};

static AppState g;

static std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    int sz = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string out(sz, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), sz, nullptr, nullptr);
    return out;
}

static std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    int sz = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(sz, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), sz);
    return out;
}

static std::wstring format_size(uintmax_t bytes) {
    wchar_t buf[64];
    if (bytes < 1024) swprintf_s(buf, L"%llu B", bytes);
    else if (bytes < 1024 * 1024) swprintf_s(buf, L"%.0f KB", bytes / 1024.0);
    else swprintf_s(buf, L"%.1f MB", bytes / (1024.0 * 1024.0));
    return buf;
}

static bool has_fbx_ext(const fs::path& p) {
    std::wstring ext = p.extension().wstring();
    std::transform(ext.begin(), ext.end(), ext.begin(), ::towlower);
    return ext == L".fbx";
}

// Natural numeric-aware case-insensitive filename compare
static bool natural_less(const FileItem& a, const FileItem& b) {
    const std::wstring& s1 = a.name;
    const std::wstring& s2 = b.name;
    size_t i = 0, j = 0;
    while (i < s1.size() && j < s2.size()) {
        if (iswdigit(s1[i]) && iswdigit(s2[j])) {
            uint64_t n1 = 0, n2 = 0;
            while (i < s1.size() && iswdigit(s1[i])) { n1 = n1 * 10 + (s1[i] - L'0'); ++i; }
            while (j < s2.size() && iswdigit(s2[j])) { n2 = n2 * 10 + (s2[j] - L'0'); ++j; }
            if (n1 != n2) return n1 < n2;
        } else {
            wchar_t c1 = towlower(s1[i++]);
            wchar_t c2 = towlower(s2[j++]);
            if (c1 != c2) return c1 < c2;
        }
    }
    return s1.size() < s2.size();
}

static void frame_camera(bool force) {
    if (!g.scene) return;
    if (g.lock_cam && !force) return;
    Vec3 mn = g.scene->bounds_min;
    Vec3 mx = g.scene->bounds_max;
    Vec3 center = (mn + mx) * 0.5f;
    Vec3 sz = mx - mn;
    float max_dim = std::max({sz.x, sz.y, sz.z, 0.2f});
    g.cam_target = center;
    g.cam_dist = max_dim * 1.85f;
    g.cam_yaw = 35.0f;
    g.cam_pitch = 18.0f;
}

static void update_toggle_labels() {
    bool skel_on = g.show_skeleton || g.auto_skeleton;
    SetWindowTextW(g.btn_skel, skel_on ? L"Skeleton: ON" : L"Skeleton: OFF");
    SetWindowTextW(g.btn_wire, g.wireframe ? L"Wire: ON" : L"Wire: OFF");
    SetWindowTextW(g.btn_grid, g.show_grid ? L"Grid: ON" : L"Grid: OFF");
    SetWindowTextW(g.btn_lock_cam, g.lock_cam ? L"Lock Cam: ON" : L"Lock Cam: OFF");
    SetWindowTextW(g.btn_play, g.is_playing ? L"Pause" : L"Play");
}

static void update_timeline_ui() {
    if (g.active_clips.empty() || g.active_clip_idx < 0 || g.active_clip_idx >= static_cast<int>(g.active_clips.size())) {
        SetWindowTextW(g.static_time, L"0.00s / 0.00s");
        SendMessageW(g.track_scrub, TBM_SETPOS, TRUE, 0);
        EnableWindow(g.btn_play, FALSE);
        EnableWindow(g.btn_restart, FALSE);
        EnableWindow(g.track_scrub, FALSE);
        EnableWindow(g.combo_clip, FALSE);
        return;
    }

    EnableWindow(g.btn_play, TRUE);
    EnableWindow(g.btn_restart, TRUE);
    EnableWindow(g.track_scrub, TRUE);
    EnableWindow(g.combo_clip, TRUE);

    double dur = std::max(g.active_clips[g.active_clip_idx].duration, 0.0001);
    double cur = std::clamp(g.anim_time, 0.0, dur);
    int pos = static_cast<int>((cur / dur) * 1000.0 + 0.5);

    if (!g.is_scrubbing) {
        SendMessageW(g.track_scrub, TBM_SETPOS, TRUE, pos);
    }

    wchar_t buf[64];
    swprintf_s(buf, L"%.2fs / %.2fs", cur, g.active_clips[g.active_clip_idx].duration);
    SetWindowTextW(g.static_time, buf);
}

static void update_inspector(const std::wstring& filename, bool pinned_applied) {
    if (!g.scene) {
        SetWindowTextW(g.static_stats, L"No file loaded.");
        return;
    }
    double dur = g.active_clips.empty() ? 0.0 : g.active_clips[g.active_clip_idx].duration;
    wchar_t buf[512];
    swprintf_s(buf,
        L"File: %s\r\n"
        L"Meshes: %zu%s\r\n"
        L"Bones: %d\r\n"
        L"Triangles: %d\r\n"
        L"Clips: %zu\r\n"
        L"Duration: %.2fs",
        filename.c_str(),
        g.scene->meshes.size(),
        pinned_applied ? L" (pinned)" : (g.scene->meshes.empty() ? L" (rig only)" : L""),
        g.scene->total_bones,
        g.scene->total_tris,
        g.active_clips.size(),
        dur
    );
    SetWindowTextW(g.static_stats, buf);
}

static void load_fbx_index(int idx) {
    if (idx < 0 || idx >= static_cast<int>(g.files.size())) return;
    g.active_index = idx;

    // Highlight in listbox
    auto it = std::find(g.filtered_indices.begin(), g.filtered_indices.end(), idx);
    if (it != g.filtered_indices.end()) {
        int lb_idx = static_cast<int>(it - g.filtered_indices.begin());
        SendMessageW(g.list_files, LB_SETCURSEL, lb_idx, 0);
    }

    const FileItem& fi = g.files[idx];
    SetWindowTextW(g.hwnd, (L"FBX Animation Viewer — " + fi.name).c_str());

    auto loaded = std::make_unique<FbxScene>();
    std::string err;
    if (!loaded->load_from_file(wide_to_utf8(fi.full_path), err)) {
        std::wstring msg = L"Failed to load " + fi.name + L": " + utf8_to_wide(err);
        SetWindowTextW(g.static_stats, msg.c_str());
        return;
    }

    bool pinned_applied = false;
    if (g.pinned_char && !loaded->clips.empty()) {
        // Clone pinned character geometry/skeleton and bind the animation file's clips onto it
        auto char_copy = std::make_unique<FbxScene>(*g.pinned_char);
        g.active_clips = char_copy->bind_external_clips(*loaded);
        g.scene = std::move(char_copy);
        pinned_applied = true;
    } else {
        g.active_clips = loaded->clips;
        g.scene = std::move(loaded);
    }

    g.active_clip_idx = 0;
    g.anim_time = 0.0;
    g.is_playing = !g.active_clips.empty();
    g.auto_skeleton = g.scene->meshes.empty();

    // Populate clips combo
    SendMessageW(g.combo_clip, CB_RESETCONTENT, 0, 0);
    if (g.active_clips.empty()) {
        SendMessageW(g.combo_clip, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"No animations (static)"));
        SendMessageW(g.combo_clip, CB_SETCURSEL, 0, 0);
    } else {
        for (const auto& c : g.active_clips) {
            std::wstring label = utf8_to_wide(c.name);
            wchar_t tail[32];
            swprintf_s(tail, L" (%.2fs)", c.duration);
            label += tail;
            SendMessageW(g.combo_clip, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
        }
        SendMessageW(g.combo_clip, CB_SETCURSEL, 0, 0);
    }

    g.scene->evaluate(g.active_clips.empty() ? nullptr : &g.active_clips[0], 0.0);
    g.scene->compute_bounds();
    frame_camera(false);
    update_inspector(fi.name, pinned_applied);
    update_timeline_ui();
    update_toggle_labels();
}

static void refresh_file_list() {
    wchar_t qbuf[256]{};
    GetWindowTextW(g.edit_search, qbuf, 256);
    std::wstring query = qbuf;
    std::transform(query.begin(), query.end(), query.begin(), ::towlower);

    SendMessageW(g.list_files, LB_RESETCONTENT, 0, 0);
    g.filtered_indices.clear();

    for (int i = 0; i < static_cast<int>(g.files.size()); ++i) {
        std::wstring lower = g.files[i].name;
        std::transform(lower.begin(), lower.end(), lower.begin(), ::towlower);
        if (query.empty() || lower.find(query) != std::wstring::npos) {
            g.filtered_indices.push_back(i);
            std::wstring row = g.files[i].name + L"   (" + format_size(g.files[i].size) + L")";
            SendMessageW(g.list_files, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(row.c_str()));
        }
    }

    auto it = std::find(g.filtered_indices.begin(), g.filtered_indices.end(), g.active_index);
    if (it != g.filtered_indices.end()) {
        SendMessageW(g.list_files, LB_SETCURSEL, static_cast<WPARAM>(it - g.filtered_indices.begin()), 0);
    }
}

static void step_file(int delta) {
    if (g.filtered_indices.empty()) return;
    auto it = std::find(g.filtered_indices.begin(), g.filtered_indices.end(), g.active_index);
    int pos = (it == g.filtered_indices.end()) ? 0 : static_cast<int>(it - g.filtered_indices.begin());
    int n = static_cast<int>(g.filtered_indices.size());
    int next_pos = (pos + delta % n + n) % n;
    load_fbx_index(g.filtered_indices[next_pos]);
}

static void open_path(const fs::path& target) {
    std::error_code ec;
    std::vector<FileItem> list;
    std::wstring select_name;

    if (fs::is_regular_file(target, ec)) {
        select_name = target.filename().wstring();
        fs::path dir = target.parent_path();
        for (const auto& entry : fs::directory_iterator(dir, ec)) {
            if (entry.is_regular_file(ec) && has_fbx_ext(entry.path())) {
                list.push_back({entry.path().filename().wstring(), entry.path().wstring(), entry.file_size(ec)});
            }
        }
    } else if (fs::is_directory(target, ec)) {
        for (const auto& entry : fs::recursive_directory_iterator(target, fs::directory_options::skip_permission_denied, ec)) {
            if (entry.is_regular_file(ec) && has_fbx_ext(entry.path())) {
                list.push_back({entry.path().filename().wstring(), entry.path().wstring(), entry.file_size(ec)});
            }
        }
    }

    if (list.empty()) {
        MessageBoxW(g.hwnd, L"No .fbx files found in that location.", L"FBX Animation Viewer", MB_OK | MB_ICONINFORMATION);
        return;
    }

    std::sort(list.begin(), list.end(), natural_less);
    g.files = std::move(list);
    g.active_index = -1;
    refresh_file_list();

    int start_idx = 0;
    if (!select_name.empty()) {
        for (int i = 0; i < static_cast<int>(g.files.size()); ++i) {
            if (_wcsicmp(g.files[i].name.c_str(), select_name.c_str()) == 0) {
                start_idx = i;
                break;
            }
        }
    }
    load_fbx_index(start_idx);
}

static void pick_folder_dialog() {
    IFileOpenDialog* pfd = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pfd)))) {
        DWORD opts = 0;
        pfd->GetOptions(&opts);
        pfd->SetOptions(opts | FOS_PICKFOLDERS | FOS_PATHMUSTEXIST);
        pfd->SetTitle(L"Select Folder Containing .fbx Files");
        if (SUCCEEDED(pfd->Show(g.hwnd))) {
            IShellItem* psi = nullptr;
            if (SUCCEEDED(pfd->GetResult(&psi))) {
                PWSTR psz = nullptr;
                if (SUCCEEDED(psi->GetDisplayName(SIGDN_FILESYSPATH, &psz))) {
                    open_path(fs::path(psz));
                    CoTaskMemFree(psz);
                }
                psi->Release();
            }
        }
        pfd->Release();
    }
}

static bool pick_fbx_file_dialog(std::wstring& out_path, const wchar_t* title) {
    wchar_t file_buf[MAX_PATH] = {};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g.hwnd;
    ofn.lpstrFilter = L"FBX Files (*.fbx)\0*.fbx\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = file_buf;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrTitle = title;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (GetOpenFileNameW(&ofn)) {
        out_path = file_buf;
        return true;
    }
    return false;
}

// --- OpenGL Rendering ---
static void set_perspective(float fov_deg, float aspect, float znear, float zfar) {
    float f = 1.0f / std::tan(fov_deg * 0.5f * DEG2RAD);
    float m[16] = {
        f / aspect, 0, 0, 0,
        0, f, 0, 0,
        0, 0, (zfar + znear) / (znear - zfar), -1,
        0, 0, (2.0f * zfar * znear) / (znear - zfar), 0
    };
    glLoadMatrixf(m);
}

static void set_look_at(const Vec3& eye, const Vec3& center, const Vec3& up) {
    Vec3 f = normalize(center - eye);
    Vec3 s = normalize(cross(f, up));
    Vec3 u = cross(s, f);
    float m[16] = {
        s.x, u.x, -f.x, 0,
        s.y, u.y, -f.y, 0,
        s.z, u.z, -f.z, 0,
        -dot(s, eye), -dot(u, eye), dot(f, eye), 1
    };
    glLoadMatrixf(m);
}

static void render_viewport() {
    if (!g.gl_dc || !g.gl_rc) return;
    wglMakeCurrent(g.gl_dc, g.gl_rc);

    glViewport(0, 0, std::max(1, g.vp_w), std::max(1, g.vp_h));
    glClearColor(0.067f, 0.075f, 0.102f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    glEnable(GL_DEPTH_TEST);
    glEnable(GL_NORMALIZE);

    float aspect = static_cast<float>(std::max(1, g.vp_w)) / static_cast<float>(std::max(1, g.vp_h));
    float znear = std::max(0.005f, g.cam_dist * 0.002f);
    float zfar = std::max(5000.0f, g.cam_dist * 50.0f);

    glMatrixMode(GL_PROJECTION);
    set_perspective(45.0f, aspect, znear, zfar);

    float yaw = g.cam_yaw * DEG2RAD;
    float pitch = g.cam_pitch * DEG2RAD;
    Vec3 eye{
        g.cam_target.x + g.cam_dist * std::cos(pitch) * std::sin(yaw),
        g.cam_target.y + g.cam_dist * std::sin(pitch),
        g.cam_target.z + g.cam_dist * std::cos(pitch) * std::cos(yaw)
    };

    glMatrixMode(GL_MODELVIEW);
    set_look_at(eye, g.cam_target, {0, 1, 0});

    // Draw Grid
    if (g.show_grid) {
        glDisable(GL_LIGHTING);
        float y = g.scene ? g.scene->bounds_min.y : 0.0f;
        Vec3 sz = g.scene ? (g.scene->bounds_max - g.scene->bounds_min) : Vec3{4, 4, 4};
        float max_d = std::max({sz.x, sz.y, sz.z, 2.0f});
        float grid_half = std::pow(10.0f, std::ceil(std::log10(max_d * 1.6f)));
        int steps = 20;
        float step = (grid_half * 2.0f) / steps;

        glBegin(GL_LINES);
        for (int i = 0; i <= steps; ++i) {
            float t = -grid_half + i * step;
            bool major = (i == steps / 2);
            glColor3f(major ? 0.32f : 0.16f, major ? 0.37f : 0.19f, major ? 0.48f : 0.25f);
            glVertex3f(t, y, -grid_half);
            glVertex3f(t, y, grid_half);
            glVertex3f(-grid_half, y, t);
            glVertex3f(grid_half, y, t);
        }
        glEnd();
    }

    if (g.scene) {
        // Draw Meshes
        if (!g.scene->meshes.empty()) {
            glPolygonMode(GL_FRONT_AND_BACK, g.wireframe ? GL_LINE : GL_FILL);
            glEnable(GL_LIGHTING);
            glEnable(GL_LIGHT0);
            glEnable(GL_LIGHT1);
            glEnable(GL_COLOR_MATERIAL);
            glColorMaterial(GL_FRONT_AND_BACK, GL_AMBIENT_AND_DIFFUSE);

            float l0_pos[4] = {eye.x + g.cam_dist * 0.5f, eye.y + g.cam_dist, eye.z + g.cam_dist * 0.5f, 1.0f};
            float l0_diff[4] = {0.95f, 0.96f, 1.0f, 1.0f};
            float l0_amb[4] = {0.22f, 0.24f, 0.28f, 1.0f};
            glLightfv(GL_LIGHT0, GL_POSITION, l0_pos);
            glLightfv(GL_LIGHT0, GL_DIFFUSE, l0_diff);
            glLightfv(GL_LIGHT0, GL_AMBIENT, l0_amb);

            float l1_pos[4] = {-eye.x, eye.y + g.cam_dist * 0.3f, -eye.z, 1.0f};
            float l1_diff[4] = {0.35f, 0.45f, 0.65f, 1.0f};
            glLightfv(GL_LIGHT1, GL_POSITION, l1_pos);
            glLightfv(GL_LIGHT1, GL_DIFFUSE, l1_diff);

            glColor3f(0.74f, 0.78f, 0.86f);
            glEnableClientState(GL_VERTEX_ARRAY);
            glEnableClientState(GL_NORMAL_ARRAY);

            for (const auto& md : g.scene->meshes) {
                if (md.indices.empty() || md.skinned_pos.empty()) continue;
                glVertexPointer(3, GL_FLOAT, 0, md.skinned_pos.data());
                glNormalPointer(GL_FLOAT, 0, md.skinned_norm.data());
                glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(md.indices.size()), GL_UNSIGNED_INT, md.indices.data());
            }

            glDisableClientState(GL_VERTEX_ARRAY);
            glDisableClientState(GL_NORMAL_ARRAY);
            glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
        }

        // Draw Skeleton
        if ((g.show_skeleton || g.auto_skeleton) && !g.scene->bone_positions.empty()) {
            glDisable(GL_LIGHTING);
            if (!g.scene->meshes.empty()) glDisable(GL_DEPTH_TEST); // x-ray over mesh

            glLineWidth(2.2f);
            glColor3f(0.31f, 0.55f, 1.0f);
            glBegin(GL_LINES);
            for (const auto& edge : g.scene->bone_edges) {
                const Vec3& a = g.scene->bone_positions[edge.first];
                const Vec3& b = g.scene->bone_positions[edge.second];
                glVertex3f(a.x, a.y, a.z);
                glVertex3f(b.x, b.y, b.z);
            }
            glEnd();

            glPointSize(6.0f);
            glColor3f(0.95f, 0.72f, 0.25f);
            glBegin(GL_POINTS);
            for (size_t i = 0; i < g.scene->nodes.size(); ++i) {
                if (g.scene->nodes[i].is_bone || g.scene->meshes.empty()) {
                    const Vec3& p = g.scene->bone_positions[i];
                    glVertex3f(p.x, p.y, p.z);
                }
            }
            glEnd();
            glLineWidth(1.0f);
            glEnable(GL_DEPTH_TEST);
        }
    }

    SwapBuffers(g.gl_dc);
}

// --- OpenGL Child Window Proc ---
static LRESULT CALLBACK ViewportProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_LBUTTONDOWN:
            SetCapture(hwnd);
            SetFocus(g.hwnd);
            g.dragging_orbit = true;
            g.last_mouse = {static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
            return 0;
        case WM_RBUTTONDOWN:
        case WM_MBUTTONDOWN:
            SetCapture(hwnd);
            SetFocus(g.hwnd);
            g.dragging_pan = true;
            g.last_mouse = {static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
            return 0;
        case WM_LBUTTONUP:
            g.dragging_orbit = false;
            if (!g.dragging_pan) ReleaseCapture();
            return 0;
        case WM_RBUTTONUP:
        case WM_MBUTTONUP:
            g.dragging_pan = false;
            if (!g.dragging_orbit) ReleaseCapture();
            return 0;
        case WM_MOUSEMOVE: {
            POINT pt{static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
            int dx = pt.x - g.last_mouse.x;
            int dy = pt.y - g.last_mouse.y;
            g.last_mouse = pt;

            if (g.dragging_orbit) {
                g.cam_yaw -= dx * 0.45f;
                g.cam_pitch = std::clamp(g.cam_pitch + dy * 0.45f, -89.0f, 89.0f);
            } else if (g.dragging_pan) {
                float yaw = g.cam_yaw * DEG2RAD;
                float pitch = g.cam_pitch * DEG2RAD;
                Vec3 fwd = normalize(Vec3{-std::cos(pitch) * std::sin(yaw), -std::sin(pitch), -std::cos(pitch) * std::cos(yaw)});
                Vec3 right = normalize(cross(fwd, {0, 1, 0}));
                Vec3 up = cross(right, fwd);
                float pan_scale = g.cam_dist * 0.0015f;
                g.cam_target += right * (-dx * pan_scale) + up * (dy * pan_scale);
            }
            return 0;
        }
        case WM_MOUSEWHEEL: {
            short delta = GET_WHEEL_DELTA_WPARAM(wParam);
            float factor = (delta > 0) ? 0.88f : 1.13f;
            g.cam_dist = std::max(0.05f, g.cam_dist * factor);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

static void layout_controls(int w, int h) {
    const int top_h = 40;
    const int bot_h = 44;
    const int side_w = 270;
    const int pad = 8;

    // Top bar
    int x = pad;
    MoveWindow(g.btn_open_folder, x, 6, 94, 28, TRUE); x += 100;
    MoveWindow(g.btn_open_file, x, 6, 82, 28, TRUE); x += 88;
    MoveWindow(g.btn_pin, x, 6, 130, 28, TRUE); x += 134;
    MoveWindow(g.btn_unpin, x, 6, 28, 28, TRUE); x += 38;

    MoveWindow(g.btn_skel, x, 6, 94, 28, TRUE); x += 100;
    MoveWindow(g.btn_wire, x, 6, 78, 28, TRUE); x += 84;
    MoveWindow(g.btn_grid, x, 6, 76, 28, TRUE); x += 82;
    MoveWindow(g.btn_lock_cam, x, 6, 102, 28, TRUE); x += 108;
    MoveWindow(g.btn_frame, x, 6, 70, 28, TRUE);

    // Sidebar
    int side_h = std::max(100, h - top_h - bot_h);
    MoveWindow(g.edit_search, pad, top_h + 6, side_w - 86, 24, TRUE);
    MoveWindow(g.btn_prev, side_w - 72, top_h + 6, 32, 24, TRUE);
    MoveWindow(g.btn_next, side_w - 36, top_h + 6, 32, 24, TRUE);

    int stats_h = 114;
    int list_h = std::max(60, side_h - 38 - stats_h - 10);
    MoveWindow(g.list_files, pad, top_h + 36, side_w - 12, list_h, TRUE);
    MoveWindow(g.static_stats, pad, top_h + 36 + list_h + 6, side_w - 12, stats_h, TRUE);

    // GL Viewport
    int vp_x = side_w;
    int vp_y = top_h;
    g.vp_w = std::max(100, w - side_w);
    g.vp_h = std::max(100, h - top_h - bot_h);
    MoveWindow(g.gl_hwnd, vp_x, vp_y, g.vp_w, g.vp_h, TRUE);

    // Bottom timeline bar
    int by = h - bot_h + 8;
    int bx = pad;
    MoveWindow(g.btn_play, bx, by, 60, 28, TRUE); bx += 66;
    MoveWindow(g.btn_restart, bx, by, 62, 28, TRUE); bx += 68;
    MoveWindow(g.combo_clip, bx, by + 1, 180, 200, TRUE); bx += 188;

    int right_controls_w = 240;
    int scrub_w = std::max(100, w - bx - right_controls_w - pad);
    MoveWindow(g.track_scrub, bx, by, scrub_w, 28, TRUE); bx += scrub_w + 8;
    MoveWindow(g.static_time, bx, by + 5, 102, 20, TRUE); bx += 106;
    MoveWindow(g.combo_speed, bx, by + 1, 64, 200, TRUE); bx += 70;
    MoveWindow(g.chk_loop, bx, by + 4, 56, 22, TRUE);
}

static LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_CREATE: {
            BOOL dark = TRUE;
            DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));

            g.bg_brush = CreateSolidBrush(RGB(17, 19, 26));
            g.panel_brush = CreateSolidBrush(RGB(22, 25, 34));
            g.input_brush = CreateSolidBrush(RGB(14, 16, 22));
            g.ui_font = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
            g.mono_font = CreateFontW(-12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");

            auto make_btn = [&](const wchar_t* text, int id) {
                HWND b = CreateWindowW(L"BUTTON", text, WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), nullptr, nullptr);
                SendMessageW(b, WM_SETFONT, reinterpret_cast<WPARAM>(g.ui_font), TRUE);
                return b;
            };

            g.btn_open_folder = make_btn(L"Open Folder", ID_BTN_OPEN_FOLDER);
            g.btn_open_file = make_btn(L"Open File", ID_BTN_OPEN_FILE);
            g.btn_pin = make_btn(L"Pin Character", ID_BTN_PIN_CHAR);
            g.btn_unpin = make_btn(L"X", ID_BTN_UNPIN_CHAR);
            EnableWindow(g.btn_unpin, FALSE);

            g.btn_skel = make_btn(L"Skeleton: OFF", ID_BTN_SKELETON);
            g.btn_wire = make_btn(L"Wire: OFF", ID_BTN_WIREFRAME);
            g.btn_grid = make_btn(L"Grid: ON", ID_BTN_GRID);
            g.btn_lock_cam = make_btn(L"Lock Cam: OFF", ID_BTN_LOCK_CAM);
            g.btn_frame = make_btn(L"Frame (F)", ID_BTN_FRAME);

            g.edit_search = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(ID_EDIT_SEARCH), nullptr, nullptr);
            SendMessageW(g.edit_search, WM_SETFONT, reinterpret_cast<WPARAM>(g.ui_font), TRUE);
            SendMessageW(g.edit_search, 0x1501 /*EM_SETCUEBANNER*/, TRUE, reinterpret_cast<LPARAM>(L"Filter .fbx files..."));

            g.btn_prev = make_btn(L"<", ID_BTN_PREV);
            g.btn_next = make_btn(L">", ID_BTN_NEXT);

            g.list_files = CreateWindowExW(WS_EX_CLIENTEDGE, L"LISTBOX", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT, 0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(ID_LIST_FILES), nullptr, nullptr);
            SendMessageW(g.list_files, WM_SETFONT, reinterpret_cast<WPARAM>(g.ui_font), TRUE);

            g.static_stats = CreateWindowW(L"STATIC", L"Drop a .fbx file or folder, or click Open Folder.", WS_CHILD | WS_VISIBLE, 0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(ID_STATIC_STATS), nullptr, nullptr);
            SendMessageW(g.static_stats, WM_SETFONT, reinterpret_cast<WPARAM>(g.mono_font), TRUE);

            g.btn_play = make_btn(L"Play", ID_BTN_PLAY);
            g.btn_restart = make_btn(L"Restart", ID_BTN_RESTART);

            g.combo_clip = CreateWindowW(L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_VSCROLL, 0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(ID_COMBO_CLIP), nullptr, nullptr);
            SendMessageW(g.combo_clip, WM_SETFONT, reinterpret_cast<WPARAM>(g.ui_font), TRUE);

            g.track_scrub = CreateWindowW(TRACKBAR_CLASSW, L"", WS_CHILD | WS_VISIBLE | TBS_HORZ | TBS_NOTICKS, 0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(ID_TRACK_SCRUB), nullptr, nullptr);
            SendMessageW(g.track_scrub, TBM_SETRANGE, TRUE, MAKELPARAM(0, 1000));

            g.static_time = CreateWindowW(L"STATIC", L"0.00s / 0.00s", WS_CHILD | WS_VISIBLE | SS_RIGHT, 0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(ID_STATIC_TIME), nullptr, nullptr);
            SendMessageW(g.static_time, WM_SETFONT, reinterpret_cast<WPARAM>(g.mono_font), TRUE);

            g.combo_speed = CreateWindowW(L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST, 0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(ID_COMBO_SPEED), nullptr, nullptr);
            SendMessageW(g.combo_speed, WM_SETFONT, reinterpret_cast<WPARAM>(g.ui_font), TRUE);
            const wchar_t* speeds[] = {L"0.25x", L"0.5x", L"1.0x", L"1.5x", L"2.0x"};
            for (const wchar_t* sp : speeds) SendMessageW(g.combo_speed, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(sp));
            SendMessageW(g.combo_speed, CB_SETCURSEL, 2, 0);

            g.chk_loop = CreateWindowW(L"BUTTON", L"Loop", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(ID_CHK_LOOP), nullptr, nullptr);
            SendMessageW(g.chk_loop, WM_SETFONT, reinterpret_cast<WPARAM>(g.ui_font), TRUE);
            SendMessageW(g.chk_loop, BM_SETCHECK, BST_CHECKED, 0);

            // Register OpenGL Viewport Window Class
            WNDCLASSW vc{};
            vc.style = CS_OWNDC;
            vc.lpfnWndProc = ViewportProc;
            vc.hInstance = GetModuleHandleW(nullptr);
            vc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            vc.lpszClassName = L"FBXViewerGLViewport";
            RegisterClassW(&vc);

            g.gl_hwnd = CreateWindowW(L"FBXViewerGLViewport", L"", WS_CHILD | WS_VISIBLE, 0, 0, 100, 100, hwnd, reinterpret_cast<HMENU>(ID_VIEWPORT_GL), nullptr, nullptr);
            g.gl_dc = GetDC(g.gl_hwnd);
            PIXELFORMATDESCRIPTOR pfd{};
            pfd.nSize = sizeof(pfd);
            pfd.nVersion = 1;
            pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
            pfd.iPixelType = PFD_TYPE_RGBA;
            pfd.cColorBits = 32;
            pfd.cDepthBits = 24;
            int pf = ChoosePixelFormat(g.gl_dc, &pfd);
            SetPixelFormat(g.gl_dc, pf, &pfd);
            g.gl_rc = wglCreateContext(g.gl_dc);
            wglMakeCurrent(g.gl_dc, g.gl_rc);

            DragAcceptFiles(hwnd, TRUE);
            update_timeline_ui();
            update_toggle_labels();
            return 0;
        }
        case WM_SIZE:
            layout_controls(LOWORD(lParam), HIWORD(lParam));
            return 0;

        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN: {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            SetTextColor(hdc, RGB(226, 230, 240));
            SetBkColor(hdc, RGB(22, 25, 34));
            return reinterpret_cast<LRESULT>(g.panel_brush);
        }
        case WM_CTLCOLORLISTBOX:
        case WM_CTLCOLOREDIT: {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            SetTextColor(hdc, RGB(230, 233, 242));
            SetBkColor(hdc, RGB(14, 16, 22));
            return reinterpret_cast<LRESULT>(g.input_brush);
        }
        case WM_ERASEBKGND: {
            RECT rc;
            GetClientRect(hwnd, &rc);
            FillRect(reinterpret_cast<HDC>(wParam), &rc, g.panel_brush);
            return 1;
        }

        case WM_DROPFILES: {
            HDROP drop = reinterpret_cast<HDROP>(wParam);
            wchar_t path[MAX_PATH];
            if (DragQueryFileW(drop, 0, path, MAX_PATH)) {
                open_path(fs::path(path));
            }
            DragFinish(drop);
            return 0;
        }

        case WM_HSCROLL:
            if (reinterpret_cast<HWND>(lParam) == g.track_scrub && !g.active_clips.empty()) {
                int code = LOWORD(wParam);
                g.is_scrubbing = (code != TB_ENDTRACK);
                LRESULT pos = SendMessageW(g.track_scrub, TBM_GETPOS, 0, 0);
                double dur = g.active_clips[g.active_clip_idx].duration;
                g.anim_time = (pos / 1000.0) * dur;
                g.scene->evaluate(&g.active_clips[g.active_clip_idx], g.anim_time);
                g.scene->compute_bounds();
                update_timeline_ui();
            }
            return 0;

        case WM_COMMAND: {
            int id = LOWORD(wParam);
            int code = HIWORD(wParam);

            if (id == ID_EDIT_SEARCH && code == EN_CHANGE) {
                refresh_file_list();
            } else if (id == ID_LIST_FILES && code == LBN_SELCHANGE) {
                int sel = static_cast<int>(SendMessageW(g.list_files, LB_GETCURSEL, 0, 0));
                if (sel >= 0 && sel < static_cast<int>(g.filtered_indices.size())) {
                    load_fbx_index(g.filtered_indices[sel]);
                }
                SetFocus(hwnd);
            } else if (id == ID_BTN_OPEN_FOLDER) {
                pick_folder_dialog();
            } else if (id == ID_BTN_OPEN_FILE) {
                std::wstring p;
                if (pick_fbx_file_dialog(p, L"Open .fbx File")) open_path(fs::path(p));
            } else if (id == ID_BTN_PIN_CHAR) {
                std::wstring p;
                if (pick_fbx_file_dialog(p, L"Select Base Character Mesh (.fbx)")) {
                    auto ch = std::make_unique<FbxScene>();
                    std::string err;
                    if (ch->load_from_file(wide_to_utf8(p), err)) {
                        g.pinned_char = std::move(ch);
                        g.pinned_name = fs::path(p).filename().wstring();
                        SetWindowTextW(g.btn_pin, (L"Pinned: " + g.pinned_name).c_str());
                        EnableWindow(g.btn_unpin, TRUE);
                        if (g.active_index >= 0) load_fbx_index(g.active_index);
                    } else {
                        MessageBoxW(hwnd, utf8_to_wide(err).c_str(), L"Pin Character Failed", MB_OK | MB_ICONERROR);
                    }
                }
            } else if (id == ID_BTN_UNPIN_CHAR) {
                g.pinned_char.reset();
                g.pinned_name.clear();
                SetWindowTextW(g.btn_pin, L"Pin Character");
                EnableWindow(g.btn_unpin, FALSE);
                if (g.active_index >= 0) load_fbx_index(g.active_index);
            } else if (id == ID_BTN_PREV) {
                step_file(-1);
                SetFocus(hwnd);
            } else if (id == ID_BTN_NEXT) {
                step_file(1);
                SetFocus(hwnd);
            } else if (id == ID_BTN_SKELETON) {
                g.show_skeleton = !(g.show_skeleton || g.auto_skeleton);
                g.auto_skeleton = false;
                update_toggle_labels();
                SetFocus(hwnd);
            } else if (id == ID_BTN_WIREFRAME) {
                g.wireframe = !g.wireframe;
                update_toggle_labels();
                SetFocus(hwnd);
            } else if (id == ID_BTN_GRID) {
                g.show_grid = !g.show_grid;
                update_toggle_labels();
                SetFocus(hwnd);
            } else if (id == ID_BTN_LOCK_CAM) {
                g.lock_cam = !g.lock_cam;
                update_toggle_labels();
                SetFocus(hwnd);
            } else if (id == ID_BTN_FRAME) {
                frame_camera(true);
                SetFocus(hwnd);
            } else if (id == ID_BTN_PLAY) {
                if (!g.active_clips.empty()) g.is_playing = !g.is_playing;
                update_toggle_labels();
                SetFocus(hwnd);
            } else if (id == ID_BTN_RESTART) {
                if (!g.active_clips.empty()) {
                    g.anim_time = 0.0;
                    g.is_playing = true;
                    g.scene->evaluate(&g.active_clips[g.active_clip_idx], 0.0);
                    update_timeline_ui();
                    update_toggle_labels();
                }
                SetFocus(hwnd);
            } else if (id == ID_COMBO_CLIP && code == CBN_SELCHANGE) {
                int sel = static_cast<int>(SendMessageW(g.combo_clip, CB_GETCURSEL, 0, 0));
                if (sel >= 0 && sel < static_cast<int>(g.active_clips.size())) {
                    g.active_clip_idx = sel;
                    g.anim_time = 0.0;
                    g.is_playing = true;
                    g.scene->evaluate(&g.active_clips[sel], 0.0);
                    update_timeline_ui();
                    update_toggle_labels();
                }
                SetFocus(hwnd);
            } else if (id == ID_COMBO_SPEED && code == CBN_SELCHANGE) {
                const double vals[] = {0.25, 0.5, 1.0, 1.5, 2.0};
                int sel = static_cast<int>(SendMessageW(g.combo_speed, CB_GETCURSEL, 0, 0));
                if (sel >= 0 && sel < 5) g.speed = vals[sel];
                SetFocus(hwnd);
            } else if (id == ID_CHK_LOOP) {
                g.loop = (SendMessageW(g.chk_loop, BM_GETCHECK, 0, 0) == BST_CHECKED);
                SetFocus(hwnd);
            }
            return 0;
        }

        case WM_DESTROY:
            if (g.gl_rc) {
                wglMakeCurrent(nullptr, nullptr);
                wglDeleteContext(g.gl_rc);
            }
            if (g.gl_dc) ReleaseDC(g.gl_hwnd, g.gl_dc);
            if (g.ui_font) DeleteObject(g.ui_font);
            if (g.mono_font) DeleteObject(g.mono_font);
            if (g.bg_brush) DeleteObject(g.bg_brush);
            if (g.panel_brush) DeleteObject(g.panel_brush);
            if (g.input_brush) DeleteObject(g.input_brush);
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

static bool handle_shortcut(const MSG& msg) {
    if (msg.message != WM_KEYDOWN) return false;
    HWND focused = GetFocus();
    if (focused == g.edit_search) {
        if (msg.wParam == VK_ESCAPE) SetFocus(g.hwnd);
        return false;
    }
    switch (msg.wParam) {
        case VK_SPACE:
            if (!g.active_clips.empty()) {
                g.is_playing = !g.is_playing;
                update_toggle_labels();
            }
            return true;
        case VK_LEFT:
        case VK_UP:
            if (focused != g.track_scrub) {
                step_file(-1);
                return true;
            }
            break;
        case VK_RIGHT:
        case VK_DOWN:
            if (focused != g.track_scrub) {
                step_file(1);
                return true;
            }
            break;
        case 'F': frame_camera(true); return true;
        case 'S':
            g.show_skeleton = !(g.show_skeleton || g.auto_skeleton);
            g.auto_skeleton = false;
            update_toggle_labels();
            return true;
        case 'W':
            g.wireframe = !g.wireframe;
            update_toggle_labels();
            return true;
        case 'G':
            g.show_grid = !g.show_grid;
            update_toggle_labels();
            return true;
    }
    return false;
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int nCmdShow) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_BAR_CLASSES};
    InitCommonControlsEx(&icc);

    WNDCLASSW wc{};
    wc.lpfnWndProc = MainWndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.lpszClassName = L"FBXViewerNativeWindow";
    RegisterClassW(&wc);

    g.hwnd = CreateWindowW(
        L"FBXViewerNativeWindow",
        L"FBX Animation Viewer",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, 1360, 860,
        nullptr, nullptr, hInst, nullptr
    );
    ShowWindow(g.hwnd, nCmdShow);
    UpdateWindow(g.hwnd);

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv && argc > 1) {
        open_path(fs::path(argv[1]));
    }
    if (argv) LocalFree(argv);

    auto prev_clock = std::chrono::steady_clock::now();
    MSG msg{};
    bool running = true;
    while (running) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                running = false;
                break;
            }
            if (!handle_shortcut(msg)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
        if (!running) break;

        auto now = std::chrono::steady_clock::now();
        double dt = std::chrono::duration<double>(now - prev_clock).count();
        prev_clock = now;
        dt = std::min(dt, 0.1);

        if (g.scene && !g.active_clips.empty() && g.is_playing && !g.is_scrubbing) {
            const AnimClip& clip = g.active_clips[g.active_clip_idx];
            if (clip.duration > 1e-5) {
                g.anim_time += dt * g.speed;
                if (g.loop) {
                    g.anim_time = std::fmod(g.anim_time, clip.duration);
                } else if (g.anim_time >= clip.duration) {
                    g.anim_time = clip.duration;
                    g.is_playing = false;
                    update_toggle_labels();
                }
            }
            g.scene->evaluate(&clip, g.anim_time);
            update_timeline_ui();
        }

        render_viewport();
        Sleep(1); // ~60-120fps friendly CPU usage when vsync isn't forced
    }

    CoUninitialize();
    return 0;
}
