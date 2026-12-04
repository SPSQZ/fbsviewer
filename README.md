# 🎬 fbsviewer — Fast FBX Animation & Batch Viewer

> **Stop waiting for Unreal Engine or Blender just to check an animation.**  
> `fbsviewer` lets you open entire folders of `.fbx` files, flip through them with arrow keys, and inspect **full skeletal & mesh animations** instantly.

---

## ✨ Why `fbsviewer`?

Most default `.fbx` viewers only display a static bind pose (or show nothing at all on animation-only exports), while importing dozens of `.fbx` clips into Unreal Engine or Blender takes minutes just to preview them.

`fbsviewer` solves this with:

- **⚡ Instant Batch Browsing** — Load a whole folder once (or double-click one `.fbx`) and step through every `.fbx` file with `←` / `→` or `↑` / `↓`.
- **🦴 Animation-Only Rig Support** — Files without meshes (e.g., Mixamo *Without Skin* or Unreal animation exports) automatically render a 3D animated skeleton + joint markers instead of a blank screen.
- **🧍 Pin Base Character** — Pin a character mesh `.fbx` once, and every animation-only `.fbx` in your playlist automatically plays on that character with automatic bone-name matching.
- **🎞️ Full Playback Controls** — Play/Pause, timeline scrubber, loop toggle, playback speed (`0.25x` – `2.0x`), and multi-clip take selector.
- **🎨 Viewport Inspection Tools** — Skeleton overlay, wireframe, clay material override, dynamic floor grid, camera lock across files, and Studio Dark / Slate / Light backgrounds.
- **🔒 100% Offline & Local** — Zero cloud uploads; everything runs locally on your machine.

---

## 🧭 Architecture & Launch Modes

```mermaid
flowchart TD
    A["Double-click .fbx or Open Folder"] --> B{"Choose Launcher"}
    B -->|"Firefox App Host"| C["app_firefox/FBXViewer_Firefox.exe"]
    B -->|"Edge / Chrome App Host"| D["app/FBXViewer.exe"]
    B -->|"Standalone Web"| E["Start FBX Viewer.bat / index.html"]
    B -->|"Experimental Pure C++"| F["native/FBXViewer_fixed.exe"]

    C --> G["Local HTTP + SSE Host (.NET 9)"]
    D --> G
    G --> H["Three.js FBXLoader Engine"]
    E --> H
    F --> I["Custom C++ Parser + Win32 OpenGL"]
```

---

## 📦 Versions Included

| Version | Path | Engine | Best For |
| :--- | :--- | :--- | :--- |
| **Firefox Launcher** *(Recommended)* | `app_firefox/FBXViewer_Firefox.exe` | .NET 9 + Firefox + Three.js | Double-clicking `.fbx` files in Explorer + popup-free native folder picker |
| **Edge / Chrome App Launcher** | `app/FBXViewer.exe` | .NET 9 + Edge/Chrome `--app` + Three.js | Borderless app window without browser tabs/address bar |
| **Direct Browser Viewer** | `Start FBX Viewer.bat` or `index.html` | Python HTTP / `file://` + Three.js | Drag-and-drop folders directly in any browser |
| **Native C++ (Experimental)** | `native/FBXViewer_fixed.exe` | Win32 + OpenGL + custom C++ FBX parser | Zero-browser experimental native build *(note: Three.js versions above have broader FBX rig compatibility)* |

---

## 🚀 Quick Start

### Option A: Set as Windows Default `.fbx` Opener
1. Right-click any `.fbx` file in File Explorer → **Open with** → **Choose another app** → **Choose an app on your PC**.
2. Select either:
   - `app_firefox\FBXViewer_Firefox.exe` *(Firefox window, native folder picker)*
   - `app\FBXViewer.exe` *(borderless Edge `--app` window)*
3. Click **Always**.

Now, double-clicking any `.fbx` file opens it straight into its animation with every sibling `.fbx` in that folder ready in the sidebar. Double-clicking another `.fbx` file reuses the open window and switches instantly.

### Option B: Direct Browser Launch
- Double-click **`Start FBX Viewer.bat`** (starts a local Python server at `http://127.0.0.1:4173`), **or**
- Double-click **`index.html`** directly (works offline over `file://`), then drag and drop a folder or `.fbx` files onto the viewport.

---

## ⌨️ Controls & Shortcuts

| Shortcut / Input | Action |
| :--- | :--- |
| `←` / `↑` | Previous `.fbx` file |
| `→` / `↓` | Next `.fbx` file |
| `Space` | Play / Pause animation |
| `F` | Frame model in camera |
| `S` | Toggle Skeleton overlay |
| `W` | Toggle Wireframe |
| `C` | Toggle Clay shader |
| `G` | Toggle Floor Grid |
| **Left-drag** | Orbit camera |
| **Right / Middle-drag** | Pan camera |
| **Scroll wheel** | Zoom |

---

## 🧍 Previewing Animation-Only `.fbx` Files

1. Click **Pin Base Character** in the top toolbar and select your rigged character mesh `.fbx`.
2. Browse or step through your animation `.fbx` files in the left sidebar — clips automatically bind onto the pinned character's skeleton (matching both exact bone names and normalized prefixes such as `mixamorig:`).
3. Click **✕** next to the pinned character button at any time to unpin.

---

## 🗂️ Repository Structure

```text
fbsviewer/
├── index.html                  # Viewer UI shell
├── src/
│   ├── viewer.js               # Three.js FBXLoader engine, playlist, bone retargeting
│   └── styles.css              # Dark studio theme
├── dist/
│   └── viewer.bundle.js        # Minified offline IIFE bundle (esbuild)
├── Start FBX Viewer.bat        # Local Python server launcher
├── desktop_firefox/            # .NET 9 Firefox host + native folder picker source
├── app_firefox/                # Published FBXViewer_Firefox.exe + web assets
├── desktop/                    # .NET 9 Edge/Chrome --app host source
├── app/                        # Published FBXViewer.exe + web assets
└── native/                     # Experimental C++ / Win32 / OpenGL FBX viewer source
```

---

## 🛠️ Building from Source

### Web Bundle (`dist/viewer.bundle.js`)
```powershell
npm install
npm run build
```

### Desktop Launchers (`.NET 9`)
```powershell
# Firefox launcher
dotnet publish desktop_firefox\FBXViewer_Firefox.csproj -c Release -r win-x64 --no-self-contained -o app_firefox

# Edge / Chrome --app launcher
dotnet publish desktop\FBXViewer.csproj -c Release -r win-x64 --no-self-contained -o app
```

### Experimental Native C++ Build (`MSVC x64`)
```powershell
native\build.bat
```
