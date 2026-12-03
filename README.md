# obs-network-device

![OBS Studio](https://img.shields.io/badge/OBS%20Studio-32.0%2B%20%2F%2033.0%2B-302E31?logo=obsstudio&logoColor=white)
![Platform](https://img.shields.io/badge/Windows-x64-0078D6?logo=windows&logoColor=white)
![C++17 / Qt6](https://img.shields.io/badge/C%2B%2B17-Qt6-00599C?logo=cplusplus&logoColor=white)
![Release](https://img.shields.io/badge/Release-v1.0.0-22c55e)
![License](https://img.shields.io/badge/License-GPL--2.0-blue)

Plugin nativo en **C++17 / Qt6** para **OBS Studio** que incorpora la fuente **"Dispositivo de red"** (*Network Device*) con descubrimiento automático en LAN (**ONVIF**), audio integrado al Mezclador de OBS, selección de perfiles y transporte de baja latencia directamente desde Propiedades, y un sistema completo de **control PTZ interactivo con mapa panorámico, recuadro de zoom, presets visuales y joystick analógico virtual + USB**.

Pensado sobre una arquitectura modular (`IDeviceProvider`) para sumar otros protocolos de red a futuro (NDI, RTSP genérico, etc.) dentro del mismo flujo de OBS Studio.

---

## Características principales

### 1. Descubrimiento, inspección y fuente de audio/video en OBS
- **Escaneo automático de red (WS-Discovery):** envía probes UDP multicast (`239.255.255.250:3702`) por todas las interfaces IPv4 activas para encontrar cámaras ONVIF automáticamente, más agregado manual por `IP:puerto`.
- **Autenticación compatible ONVIF:** sincronización automática de reloj (`GetSystemDateAndTime`) + firma **WS-UsernameToken PasswordDigest** y autenticación HTTP Basic/Digest para capturas.
- **Audio nativo en el Mezclador de OBS:** reenvía el audio de la cámara como canal propio del **Mezclador de audio** con vúmetro, volumen, filtros y monitoreo independientes (`obs_source_output_audio`).
- **Media v1 + Media v2:** consulta `GetServices` / `GetCapabilities`, `GetDeviceInformation` (marca, modelo, firmware, serie) y todos los perfiles de video/audio (`H.264`, `H.265`, `MJPEG`) con vista previa en vivo (`GetSnapshotUri`).

### 2. Entradas detectadas y ajuste fino de latencia en Propiedades
Desde **Propiedades** de cualquier fuente `Dispositivo de red`:
- **Detección en un clic (`Detectar perfiles / entradas de cámara`)** y selector **`Perfil / Entrada detectada`** para alternar entre los perfiles H.264, MJPEG, RTSP Media1/Media2 y Snapshot HTTP reales de tu cámara.
- **7 modos de transporte / entrada (`Protocolo / Tipo de entrada`):**
  - `RTSP sobre UDP (Menor delay)`
  - `RTSP sobre TCP (Estable)`
  - `RTSP UDP Multicast`
  - `RTSP sobre HTTP (Túnel)`
  - `RTSP Automático (FFmpeg)`
  - `HTTP MJPEG directo`
  - `Snapshot HTTP continuo (JPEG sin buffer)` — streamer HTTP nativo multi-hilo con Keep-Alive y renderizado directo sin colas de FFmpeg (`1–30 fps`).
- **Control de latencia (`Modo de latencia`):** `Cero buffer` (`analyzeduration=0`, `probesize=32768`, `max_delay=0`), `Ultra baja latencia`, `Equilibrado` y `Estándar`, junto con demuxer (`input_format`), slider de buffer en MB, **Decodificación por hardware (GPU)**, switch **`Capturar audio del stream`** (`allowed_media_types=video` al desactivarlo) y **Opciones extra de FFmpeg**.

### 3. Control PTZ interactivo con Panorámica, Zoom por cuadro y Joystick
Accesible con **clic derecho sobre la fuente ONVIF → `Ver control PTZ`**, desde el botón **`Abrir control PTZ...`** en Propiedades, desde **`Herramientas` → `Control PTZ (Red)`** o desde **`Paneles` → `Control PTZ (Red)`**:

- **Mapa panorámico clicable (`Panorámica` + `Ventana grande`):**
  - Barrido automático en grilla configurable (`3×2` a `7×4` o personalizada) por Snapshot ONVIF HTTP con fallback automático a captura del frame renderizado de la fuente en OBS (`OBS_TASK_GRAPHICS` / `gs_texrender`).
  - Cosido con registro de solapamientos y extrapolación bilineal precisa hasta todo el rango PTZ (`[-1.0, +1.0]`), mostrando el encuadre actual en **cian** y los pines numerados en **ámbar**.
  - **Clic simple:** mueve Pan/Tilt al punto exacto.
  - **Clic y arrastrar:** dibuja un **cuadro verde** sobre la zona deseada y envía **Pan + Tilt + Zoom** (`AbsoluteMove`) para encuadrarla automáticamente, calibrable por cámara con el selector **`Zoom opt:`** (`2x–40x`).
- **Persistencia automática por cámara:** cada cámara guarda su panorámica, calibración de ejes/zoom y presets en `%APPDATA%\obs-studio\plugin_config\obs-network-device\cameras\` identificada por fabricante/modelo/número de serie (con respaldo por host).
- **Presets visuales con miniatura:** guardá encuadres con imagen de referencia y coordenadas `Pan/Tilt/Zoom`, además de los presets internos ONVIF de la cámara.
- **Joystick 2D proporcional + Gamepad/Joystick USB:** pad virtual en pantalla con retorno al centro e inversión persistida de Pan/Tilt, y soporte a 50 Hz para gamepads **XInput** (carga dinámica) y joysticks USB **`winmm`** con disparo rápido de presets y `Home`.

### 4. Reference camera (English section below)
- **Aim one or several PTZs by clicking on any fixed OBS source** (USB, NDI, RTSP, SRT, another network camera...), with per-pair calibration using an IR LED or a flashlight, automatic visual servoing, live overlays of every PTZ's view and a "don't move the camera on Program" option. See [Reference camera](#reference-camera-aim-ptzs-by-clicking-on-a-fixed-overview-camera).

## Reference camera: aim PTZs by clicking on a fixed overview camera

Instead of (or in addition to) the panorama, any OBS video source can act as a fixed
**reference camera**: a USB/V4L2/DirectShow webcam, another network camera, an
RTSP/SRT media source, NDI, a capture card... You click on its live image and the
selected PTZ turns to that spot; you drag a box and the PTZ centers it and zooms so the
box fills its view. Several PTZs can be driven from one reference camera (and one PTZ
can be associated with several reference cameras); each (reference, PTZ) pair is
calibrated independently, once.

Open it from **Docks → Reference camera (PTZ)** or **Tools → Reference camera (PTZ)**.

### Setup
1. **Setup...** → **Add**, give it a name and pick the **OBS source** used as reference.
   The source does not need to be in the current scene (the dock keeps it active while it
   is visible). The reference camera must not move, zoom or refocus after calibration.
2. Tick the **PTZs** it controls (network-device sources with ONVIF PTZ). The order is the
   button number and the hotkey number; **Color...** sets the overlay color.
3. Calibrate each PTZ (below). Uncalibrated PTZs are shown as *not calibrated* and are
   never moved by clicks.

### Using it
- **Click**: centers the selected PTZ on that point (pan/tilt only, zoom unchanged).
- **Drag a box**: centers the box and zooms so it fills the PTZ view (needs the PTZ's
  measured field of view).
- **Choose the PTZ**: the colored buttons, or the hotkeys
  *Reference camera: select PTZ 1..9* (Settings → Hotkeys).
- **Overlays**: each PTZ's current view is drawn as a colored outline (its field of view
  at the current zoom, projected into the reference image); the PTZ on Program is drawn
  solid and marked **LIVE**.
- **Don't move the camera on Program**: when the selected PTZ is visible on Program
  (nested scenes and groups are inspected), a click moves another associated PTZ instead,
  preferably the one on Preview (Studio Mode). If every usable PTZ is live nothing moves
  and a warning is shown. **Shift+click** always moves the selected PTZ.
- **Far / Near** slider: only shown when the pair was calibrated at two depths; set it to
  the distance of the people you are aiming at.
- The view keeps the image aspect ratio (letterbox bars are ignored), so the dock can be
  any size.

### Calibration procedure (for the technician)
You need: a small bright target — an **IR LED**, a **phone flashlight** or any small LED —
and someone to place it around the room. Plan 10–15 minutes per PTZ.

1. Select the PTZ button and press **Calibrate...**. The wizard shows the reference image
   (left) and the PTZ image (right). PTZ frames come from the ONVIF snapshot URL when the
   camera has one (no stream delay); otherwise from the OBS source — then set **PTZ video
   delay** to roughly the stream latency (e.g. 800 ms).
2. **Measure field of view** (once per PTZ, reused by every reference camera and by the
   panorama): aim the PTZ at a **static, textured** area (shelves, posters, a crowd of
   objects — not a blank wall) and press the button. The PTZ makes small moves at 5 zoom
   positions and measures how far its own image shifts (phase correlation). ~1 minute.
3. **Choose the target and check that both cameras see it.**
   - *Infrared LED*: invisible to people, but most PTZs in **day mode** have an IR-cut
     filter and **cannot see IR light**. If the PTZ exposes its IR-cut filter over ONVIF
     Imaging, tick **Night mode on the PTZ during calibration** (IR-cut filter OFF); the
     original mode is restored when the wizard closes. If the PTZ has no such control, or
     if the reference camera does not see the IR LED either (many webcams also block IR),
     **use a visible LED or a phone flashlight** instead.
   - The reference view marks the detected target (yellow ring = stable). If lamps,
     windows or reflections are detected too: raise the **threshold**, or turn the target
     off and press **Capture background**, then turn it on again (only what got brighter
     is considered). You can also simply **click the target** in the reference image.
4. **Place the target where people will be** — the cameras are at different positions,
   so the mapping is exact only at the calibrated distance (see *Parallax* below). Typical:
   someone holds the target at face height and walks the stage/room.
5. Press **Add point (auto-center PTZ)**. The PTZ centers the target by itself in a closed
   loop on its own video (detects the target, moves by the measured image-motion-per-unit,
   repeats until it is within 1% of the view; it gives up after 12 moves or if the target
   is lost). For the first points the PTZ must already roughly see the target (use the
   arrows or click on the PTZ image to aim it); after 4 well spread points the wizard
   predicts where to look. If automatic centering fails, center the target by hand
   (arrows / click on the PTZ image) and press **Add point (PTZ centered)**.
   *Refine zoomed in* repeats the centering at a higher zoom for extra precision.
6. Move the target and repeat: **6 to 12 points spread over the whole image** — the four
   corners, the edges and the center of the area you will use. The 4×4 grid on the
   reference image turns green where cells are covered.
7. Check the table: *Fit error* and *Prediction error* (leave-one-out: how far the model
   would miss that point if it had not been measured) are percentages of the PTZ's wide
   view. Points rejected as outliers are shown in red and ignored; select a bad point and
   **Remove** or **Enable / disable** it. Each point also draws a short line from where it
   was seen to where the model maps it. Everything is saved automatically.
8. Optional: switch **Calibration depth** to *Second distance* and add a few points much
   nearer or farther; the dock then shows the Far/Near slider.
9. Close the wizard (the IR-cut filter is restored) and calibrate the next PTZ.

### Model, accuracy and the parallax limitation
- The mapping (u, v) → (pan, tilt) is fitted robustly: RANSAC on affine samples plus
  leave-one-out outlier rejection, then the model with the lowest prediction error among
  affine, 2nd/3rd-order polynomials and a regularized thin-plate spline. The inverse
  (pan, tilt) → (u, v), used for the overlays, is refined with Newton iterations so both
  directions agree.
- **Parallax**: a click only tells the direction from the reference camera, not the
  distance. With the cameras at different positions, the PTZ angle for that direction
  depends on how far the target is. The calibration is exact at the distance where the
  points were taken and degrades with the distance difference and with the separation
  between the cameras. **Calibrate at the distance where people will be**, mount the
  reference camera as close to the PTZs as possible, or use the optional second depth.
- Other limits: the reference camera must stay fixed (re-calibrate if it is bumped or its
  zoom/focus changes); calibration points must not straddle the pan wrap-around of a PTZ
  with continuous 360° pan; clicks outside the calibrated area are extrapolated (less
  accurate), so cover the whole usable area.
- Simulator figures (reference 90° webcam with barrel distortion, PTZ 1.3 m away and
  slightly tilted/rolled, 12 points at 5 m, noise on images and positioning): click error
  at 5 m 0.65% rms / 1.2% max of the PTZ wide view (≈0.4°/0.8° for a 65° lens); the same
  calibration used at 3 m or 8.5 m errs 8–12% rms; with a second depth layer both
  distances stay at ~1.2%. Box-to-zoom matches the true zoom magnification within 6%.
  Field of view measured within 2.5% of the truth at all zooms.

### Files
Stored next to the panorama data in the plugin config folder
(`%APPDATA%\obs-studio\plugin_config\obs-network-device\` on Windows,
`~/.config/obs-studio/plugin_config/obs-network-device/` on Linux):
`reference/references.json` (reference cameras, PTZ order/colors, options),
`reference/calibrations/<reference id>/<camera key>.json` (points of each pair) and
`cameras/<camera key>/fov-model.json` (PTZ field of view vs zoom). PTZs are identified
by manufacturer/model/serial (host as fallback), so calibrations survive restarts and
re-created sources; reference sources are found by OBS UUID, then by name.

### Panorama aiming fix
Clicking on the panorama did not center the camera on the clicked point. The panorama's
pixel ↔ pan/tilt scale came from the stitching layout, which is only right when
neighbouring tiles overlap and are matched correctly; with the default 5×3 scan many PTZs
produce tiles that do not overlap, the matcher accepted look-alike texture (or used a
fixed 72% step), and clicks away from a tile center landed off target (simulated: 11% of
the view rms, 23% max). The scanner now measures the image motion per pan/tilt unit on
the camera's own video before scanning (and at each row's tilt), lays tiles out from
their real pan/tilt, rejects unreliable matches, converts each click with the camera
model of the tile under the cursor and waits for a still, up-to-date frame for each tile
(delayed streams). Simulated error after the fix: 0.7% rms / 1.7% max. The panorama
status tells when the scale could only be assumed.

### Tests without hardware
`tests/sim` simulates a textured room, a distorted reference camera, a PTZ at another
position with pan/tilt/zoom kinematics, noise and an LED (visible or IR-only); the real
blob detection, phase correlation, FOV calibration, visual servoing, fitting, box-to-zoom,
PTZ selection, persistence and panorama code run against it. The core library and the
tests build with Qt only (no libobs):

```bash
cmake -S tests -B build-tests && cmake --build build-tests && ctest --test-dir build-tests
```

---

## Instalación rápida (Windows x64)

1. Descargá `obs-network-device-v1.0.0-windows-x64.zip` desde la sección [**Releases**](https://github.com/blairq/obs-network-device/releases/latest).
2. Verificá opcionalmente la integridad con `SHA256SUMS.txt`.
3. Cerrá **OBS Studio** si está abierto.
4. Descomprimí el ZIP de modo que la carpeta `obs-network-device` quede en:

   ```text
   C:\ProgramData\obs-studio\plugins\obs-network-device\
   ├── bin\64bit\obs-network-device.dll
   ├── data\locale\
   │   ├── en-US.ini
   │   └── es-ES.ini
   ├── INSTALL.txt
   └── LICENSE
   ```

5. Abrí **OBS Studio**. Usa las librerías Qt6 y FFmpeg ya incluidas en OBS Studio (`32.0+` / `33.0+`) sin instalar runtimes adicionales.

---

## Uso rápido y consejos de baja latencia

1. En OBS Studio, tocá **Fuentes → `+` → `Dispositivo de red`** (o **`Herramientas` → `Explorar dispositivos de red...`**).
2. Elegí tu cámara escaneada (o ingresá `IP:puerto`), cargá usuario/clave si hace falta y tocá **`Usar esta cámara`**.
3. Para abrir el control PTZ en cualquier momento: **clic derecho sobre la fuente ONVIF → `Ver control PTZ`** (o **`Paneles` → `Control PTZ (Red)`**).
4. En **Capturar panorámica...**, dejá el rango vertical amplio (por defecto `-0.85 a 0.85`) para cubrir toda la altura del cabezal, y luego movete con clic simple o **clic y arrastrar** un cuadro.
5. **Para reducir el delay al mínimo en Propiedades:**
   - Tocá **`Detectar perfiles / entradas de cámara`** y probá **`RTSP sobre UDP (Menor delay)`** + **`Cero buffer`** + **Decodificación por hardware (GPU)**.
   - Si no necesitás el audio en esa fuente, destildá **`Capturar audio del stream`**.
   - Si tu cámara expone un perfil **MJPEG** (o **`Snapshot HTTP continuo`**), suele ofrecer la menor latencia posible al evitar el buffering de GOP H.264.

---

## Compilar y empaquetar desde el código fuente (Windows x64)

### Requisitos
- **Windows 10 / 11 (x64)**
- **CMake 3.28+**, **Ninja** y compilador **MSVC** (`vs2022` o modo portable sin Administrador)

### 1. Preparar compilador (una sola vez)

- **Opción A — Portable sin permisos de Administrador (~450 MB en `%LOCALAPPDATA%\obs-portable-msvc`):**
  ```powershell
  winget install Kitware.CMake Ninja-build.Ninja
  .\scripts\setup-portable-msvc.ps1
  ```
- **Opción B — Con Visual Studio 2022 Build Tools (PowerShell como Administrador):**
  ```powershell
  Set-ExecutionPolicy -Scope Process Bypass
  .\scripts\setup-env.ps1
  ```

### 2. Compilar, testear, instalar y empaquetar

```powershell
# Descarga obs-deps / Qt6 / libobs 32.0.4 en .deps/ (solo la 1ra vez), compila y corre ctest
.\scripts\build.ps1 -Install

# Genera el ZIP de release y SHA256SUMS.txt en dist/
.\scripts\package.ps1
```

---

## Estructura del repositorio

```text
obs-network-device/
├── cmake/                             # Módulos CMake (basados en obs-plugintemplate)
├── data/locale/                       # Traducciones (es-ES.ini, en-US.ini)
├── scripts/
│   ├── setup-portable-msvc.ps1        # Descarga MSVC + Win11 SDK portable sin Admin
│   ├── setup-env.ps1                  # Instala CMake, Ninja y VS Build Tools (Admin)
│   ├── build.ps1                      # Configura, compila y ejecuta OnvifCoreTests
│   ├── install.ps1                    # Instala DLL, PDB y locales en OBS Studio
│   └── package.ps1                    # Genera ZIP de distribución y SHA256SUMS.txt
├── src/
│   ├── core/                          # DeviceRegistry, StreamOptions, HttpSnapshotStreamer,
│   │                                  # PanoramaBuilder/Mapper, PanoramaScanner, PanoramaStore, FrameCapture
│   ├── refcam/                        # Reference camera: blob detection, phase correlation, FOV model,
│   │                                  # FOV calibration / visual servo processes, mapping fit, PTZ selection,
│   │                                  # process runner (ONVIF), persistence
│   ├── input/                         # JoystickController (XInput dinámico + WinMM 50 Hz)
│   ├── onvif/                         # WS-Discovery, WS-UsernameToken, OnvifClient (Media1/Media2/PTZ)
│   ├── source/                        # Fuente OBS compuesta + modo Snapshot HTTP nativo
│   ├── ui/                            # DeviceExplorerDialog, PtzDockWidget, PanoramaViewWidget,
│   │                                  # PanoramaScanDialog, VirtualJoystickWidget,
│   │                                  # ReferenceDock, ReferenceViewWidget, ReferenceSetupDialog,
│   │                                  # ReferenceCalibrationWizard
│   └── plugin-main.cpp                # Registro de módulo, Dock, Herramientas y menú contextual
├── tests/
│   ├── CMakeLists.txt                 # Build of core + tests with Qt only (no libobs)
│   ├── sim/                           # PTZ / reference camera / LED simulator
│   ├── test_onvif.cpp                 # Suite unitaria Qt (auth, discovery, parsers, panorámica, stream options)
│   ├── test_refcam.cpp                # Reference camera: detection, FOV, servo, fit, selection
│   ├── test_refcam_extras.cpp         # Panorama click regression, persistence, ONVIF Imaging
│   └── test_refcam_widgets.cpp        # Offscreen view widget (letterbox, click, drag)
├── buildspec.json
├── CHANGELOG.md
├── CMakeLists.txt
└── CMakePresets.json
```

### Extender a nuevos protocolos

Todo protocolo de descubrimiento/inspección implementa `IDeviceProvider` ([src/core/device-provider.hpp](src/core/device-provider.hpp)), reutilizando el explorador, la fuente compuesta de OBS y los controles de red existentes.

---

## Licencia

Distribuido bajo licencia **GNU General Public License v2.0** — ver [LICENSE](LICENSE).
