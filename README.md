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

### 5. Face tracking (English section below)
- **Press and hold on a face in the reference view** and the selected PTZ aims at it, confirms it is the same person on its own image and keeps it framed (close-up, medium or group), falling back to the reference camera when it loses the face. Local inference with ONNX Runtime + YuNet/SFace. See [Face tracking](#face-tracking-press-and-hold-on-a-face).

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
- **Press and hold on a face**: tracks that face with the selected PTZ (see
  [Face tracking](#face-tracking-press-and-hold-on-a-face)).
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

## Face tracking: press and hold on a face

In the reference camera dock, **press and hold the mouse on a face**. While you hold, the
plugin detects the face under the cursor and draws its contour (box corners, head ellipse
and the five landmarks). **Release** and the selected PTZ (the same choice as a click: the
colored buttons / hotkeys and the *Don't move the camera on Program* option apply, Shift
forces the selected one) aims at that face through the calibration (a long press on a spot
without a face acts as a normal click, and so does every press when the face engine is not
available), then:

1. **Acquiring** - the PTZ's own image is analysed; the face there must be the same person
   as the one selected (cosine similarity of face embeddings, SFace threshold 0.363). When
   the reference face is small, a "plausible" match (similarity >= 0.25) is accepted only if
   it is the only face where the calibration says the person is.
2. **Tracking (primary)** - closed loop on the PTZ image: the face is kept on the framing
   target with ContinuousMove (or small AbsoluteMove steps, setting). The controller works
   in pan/tilt units: every detection is converted, with the pose the camera had when the
   frame was *shot* (pose history + stream delay), into the absolute direction to point at,
   filtered (constant-velocity Kalman) and extrapolated to "now", so the stream delay does
   not destabilize the loop. Velocity feed-forward + proportional/integral correction, a
   dead zone with hysteresis (3.5% enter / 9% exit for 0.3 s), speed and acceleration
   limits, and a walking/standing decision with hysteresis so a still person never makes
   the camera hunt. The camera's real speed at ContinuousMove 1.0 is learned online from
   GetStatus. Zoom follows the framing with its own dead zone and never zooms in while the
   face is off-center. Identity is re-checked every 0.6 s, and every frame while another
   face is close (faces crossing): if the tracked box turns out to be someone else, the
   target moves back to the right person or tracking falls back to searching.
3. **Searching (fallback)** - if the PTZ loses the face (occlusion, out of frame, fast
   motion) for 0.7 s, the PTZ **holds still** and the reference image is searched for the
   same person (embedding against the selection and the confirmed PTZ views). When found
   twice in a row the PTZ is re-aimed there and tracking resumes. After the search timeout
   (15 s, setting) the state becomes **Lost** and stays visible until you stop or restart.

**Framing buttons** (applied to the tracked face, also the default for the next one):
*Close-up* (face and shoulders, face = 28% of the frame height, eyes on the upper third),
*Medium* (waist up, face = 12%) and *Group* (every detected face, or the faces marked with
**Ctrl + press and hold**, with side margins, headroom and room for shoulders). The zoom
comes from the PTZ's measured field-of-view table.

**Stop**: click elsewhere on the reference view (the camera stays where it is), **Esc**, the
*Stop tracking* button (Shift: every PTZ) or the hotkey *Reference camera: stop face
tracking*. Each PTZ can track a different face at the same time.

**On Program**: the *Don't move the camera on Program* option still decides which PTZ starts
tracking. A tracking you started explicitly keeps moving its camera while it is live; turn
off *Keep tracking when the camera is on Program* (Face settings) to make it hold while the
camera is on Program and resume when it leaves.

**Where it is drawn**: the contour, the target marker, the framing box and the state
(*aiming / confirming the person / tracking / searching / lost / on Program, holding*) are
painted only by the plugin's own views - the reference view and the PTZ view shown under it
in the dock. Captured frames are read-only copies; nothing is ever drawn into OBS sources,
scenes or the program output.

**Requirements**: the pair (reference, PTZ) calibrated and the PTZ's field of view measured
(Calibrate...), an OBS source showing the PTZ (its image is analysed), and its **video
delay** set in *Face settings...* (time between what the PTZ sees and when OBS shows it;
default 300 ms).

### Performance
Detection runs on a worker thread, never on OBS's render or UI thread: reference frames are
analysed at 640 px wide (only while selecting or searching, 6 fps by default; 2 fps
otherwise for the overlay), PTZ frames at 10 fps, first in a region around the predicted
face (256 px) and on the whole frame (320 px) only when the region finds nothing. Only the
newest pending frame of each camera is kept, so a slow CPU drops frames instead of adding
delay. Embeddings are computed on the full-resolution frame, and only when needed. Measured
on this development machine (x86-64, ONNX Runtime 1.22 CPU, 2 threads): YuNet 4-15 ms per
480x320..480x720 image, SFace ~20 ms per face.

### Models and licenses
| Component | License | Source | How it is obtained |
|-----------|---------|--------|--------------------|
| ONNX Runtime 1.22.0 (CPU) | MIT (Microsoft) | NuGet `Microsoft.ML.OnnxRuntime` 1.22.0 | downloaded at configure time, SHA-256 `d571e63a...986a`; shipped next to the plugin binary, loaded at run time |
| YuNet `face_detection_yunet_2026may.onnx` (230 KB) | MIT (Shiqi Yu) - `models/face_detection_yunet/LICENSE` | OpenCV Zoo @ `48b10fa` | downloaded at configure time, SHA-256 `ebafce4e...f0f0`; shipped in `data/models` |
| SFace `face_recognition_sface_2021dec.onnx` (38.7 MB) | Apache-2.0 (Yaoyao Zhong) - `models/face_recognition_sface/LICENSE` | OpenCV Zoo @ `48b10fa` | downloaded at configure time, SHA-256 `0ba9fbfa...7e34`; shipped in `data/models` |

Nothing is committed to the repository (SFace alone is 38.7 MB): `cmake/face-deps.cmake`
downloads the pinned files into `.deps/face/`, verifies their SHA-256, and stages them in
`<build>/face-deps/{bin,models,licenses}`; `cmake --install` and `scripts/package.ps1` /
`install.ps1` ship them with the plugin, together with the license texts (and ONNX Runtime's
`ThirdPartyNotices.txt`) in `data/licenses`. Offline builds: pass
`-DONNXRUNTIME_ROOT=<folder>` and `-DNETDEV_FACE_MODELS_DIR=<folder>`, or pre-fill
`.deps/face/`. `-DNETDEV_FACE_ORT=OFF` builds the plugin without the engine (face tracking
then reports that it is unavailable). The runtime library is opened by full path from the
plugin folder (Windows never picks `System32\onnxruntime.dll`); *Face settings...* can
point to another build (e.g. a GPU build: *Use the GPU when available* tries CUDA, then
DirectML on Windows, then falls back to the CPU).

### Optional: InsightFace models (SCRFD / ArcFace)
InsightFace's pretrained models are licensed for **non-commercial research only**, so they
are never bundled or downloaded by the plugin. If your use complies with their license,
download them yourself and in *Face settings...* choose *InsightFace SCRFD* and/or
*InsightFace ArcFace* and select the `.onnx` files (e.g. `det_10g.onnx` /
`w600k_r50.onnx` from the `buffalo_l` pack). The settings show the license notice when they
are selected. SCRFD outputs (scores, distance boxes and keypoints at strides 8/16/32, two
anchors per cell) and ArcFace preprocessing ((x - 127.5) / 127.5, RGB 112x112, 512-d) are
supported; the default ArcFace threshold is 0.30 (adjustable). These two paths are covered
by unit tests on synthetic tensors only (no InsightFace model was used here).

### How it was verified (no OBS, no camera)
- **Simulator** (`tests/sim/face-sim.*`): people with distinct synthetic faces walk in the
  simulated room; they are rendered into the RGB frames of the distorted reference camera
  and of the offset PTZ (time-based kinematics, acceleration and speed limits, unknown
  ContinuousMove speed, status polled at 5 Hz, PTZ stream delay 0.15-0.6 s, 3% detection
  noise). A test-double engine finds the faces in the pixels and reads an identity pattern
  as embedding; the real tracker, framing, controller, driver, session and worker code
  drive the PTZ. Results (framing error in fractions of the view, after convergence):
  still person 0.4% rms and **no command at all in the last 4 s**; person walking at
  0.6 m/s in close-up 4.8% rms with 0.15 s stream delay, 5.4% with 0.3 s, 10% with 0.6 s,
  2-4 direction changes per 14 s walking period (no oscillation); AbsoluteMove steps 6.8%;
  two PTZs tracking two slower walkers 4.8% and 7.6%; a pillar hiding the person from the
  PTZ while they walk away -> searching (PTZ held still, speed 0) -> found in the reference
  by embedding -> re-aimed -> tracking (final error 1.9%); a second person crossing in
  front -> never framed; give-up exactly after the timeout; pause on Program.
- **Real models on real photos**: YuNet + SFace through ONNX Runtime on six public-domain
  photos (`tests/data/faces`, see `ATTRIBUTION.md`): every face detected (score > 0.8),
  same person 0.56-0.77 similarity, different people at most 0.28 (threshold 0.363); a
  face only 53 px high still matches its full-size version (0.91).
- Unit tests: Hungarian assignment, tracker (two faces crossing with/without embeddings,
  occlusion, camera-motion compensation), framing math, YuNet/SCRFD decoding, NMS,
  alignment, worker thread (newest frame wins, input frames untouched) and an offscreen
  widget test proving the overlays are drawn on the view and the frame stays unchanged.

```bash
cmake -S tests -B build-tests && cmake --build build-tests && ctest --test-dir build-tests
```
Settings are stored in `reference/face-tracking.json` (plugin config folder).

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

5. Abrí **OBS Studio**. Usa las librerías Qt6 y FFmpeg ya incluidas en OBS Studio (`32.0+` / `33.0+`).
   - El instalador oficial de OBS ya trae el runtime de Visual C++. Si OBS se instaló desde el **ZIP**, puede faltar: instalá el [Visual C++ 2015-2022 x64](https://aka.ms/vs/17/release/vc_redist.x64.exe) (sin él OBS no carga el plugin).
   - Con OBS en modo **portable** (`--portable`), los plugins de `C:\ProgramData\obs-studio\plugins` no se cargan: abrí OBS sin `--portable`.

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

## Compilar y publicar releases desde Linux (Linux x86_64 + Windows x64)

Un solo `make` arma los dos paquetes en una máquina Linux (probado en Ubuntu 24.04). Windows se compila **en cruzado** con `clang-cl` + `lld-link` contra el CRT/SDK de Microsoft que baja [xwin](https://github.com/Jake-Shadle/xwin), el Qt6 de obs-deps (ABI MSVC, el mismo de OBS) y bibliotecas de importación generadas desde las DLL oficiales de OBS 32.0.4.

**Requisitos del sistema** (`make deps` los verifica y dice qué instalar si falta algo):

```bash
sudo apt install cmake ninja-build g++ curl unzip 7zip python3 clang-18 llvm-18 qt6-base-dev
# libobs / obs-frontend-api para la compilación de Linux (PPA de OBS):
sudo add-apt-repository ppa:obsproject/obs-studio && sudo apt install obs-studio
```

Todo lo demás se descarga una sola vez, con versión fijada y verificación SHA-256, en `.deps/` (cambiable con `DEPS=...` o en `local.mk`): SIMDe, ONNX Runtime 1.22.0, modelos YuNet/SFace, xwin + MSVC CRT 14.40 + Windows SDK 10.0.26100 (al usarlo se acepta la licencia de Microsoft de esos componentes), fuentes y DLL de OBS 32.0.4, obs-deps y Qt6 (`buildspec.json`), herramientas de Qt 6.8.3 para Linux (`moc`, `uic`, `rcc`) y, si no está instalado, `lld-18` (vía `apt-get download`, sin root). La segunda vez no hace falta red.

```bash
make help                     # objetivos, en inglés y castellano
make build                    # compila para Linux y corre ctest
make build-windows            # compilación cruzada para Windows x64
make release VERSION=1.1.0    # los dos paquetes + SHA256SUMS en release/1.1.0/
make publish VERSION=1.1.0    # muestra el comando gh release create (PUBLISH=yes lo ejecuta)
```

Sin `VERSION` se usa el tag `v*` de git (`git describe`) o, si no hay, la versión de `buildspec.json`. Paquetes:

- `obs-network-device-<versión>-windows-x64.zip`: descomprimir en `C:\ProgramData\obs-studio\plugins\` (`obs-network-device\bin\64bit\` con la DLL, su PDB y `onnxruntime.dll`; `obs-network-device\data\` con traducciones, modelos y licencias).
- `obs-network-device-<versión>-linux-x86_64.tar.gz`: descomprimir en `~/.config/obs-studio/plugins/` (`bin/64bit/` con el plugin y `libonnxruntime.so.1`, RUNPATH `$ORIGIN`; `data/`).

ONNX Runtime no se enlaza: el plugin lo carga en tiempo de ejecución desde su propia carpeta (`src/facetrack/face-engine-ort.cpp`), por eso no figura entre las importaciones de la DLL ni en `ldd`.

---

## Estructura del repositorio

```text
obs-network-device/
├── cmake/                             # Módulos CMake (basados en obs-plugintemplate), face-deps.cmake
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
│   ├── facetrack/                     # Face tracking: ONNX Runtime engine (YuNet/SFace, SCRFD/ArcFace),
│   │                                  # decoders, alignment, tracker, framing, PTZ controller, session, worker
│   ├── input/                         # JoystickController (XInput dinámico + WinMM 50 Hz)
│   ├── onvif/                         # WS-Discovery, WS-UsernameToken, OnvifClient (Media1/Media2/PTZ)
│   ├── source/                        # Fuente OBS compuesta + modo Snapshot HTTP nativo
│   ├── ui/                            # DeviceExplorerDialog, PtzDockWidget, PanoramaViewWidget,
│   │                                  # PanoramaScanDialog, VirtualJoystickWidget,
│   │                                  # ReferenceDock (+ face tracking), ReferenceViewWidget, ReferenceSetupDialog,
│   │                                  # ReferenceCalibrationWizard, FaceTrackingSettingsDialog
│   └── plugin-main.cpp                # Registro de módulo, Dock, Herramientas y menú contextual
├── tests/
│   ├── CMakeLists.txt                 # Build of core + tests with Qt only (no libobs)
│   ├── sim/                           # PTZ / reference camera / LED / walking faces simulator
│   ├── data/faces/                    # Public-domain test photos (ATTRIBUTION.md)
│   ├── test_onvif.cpp                 # Suite unitaria Qt (auth, discovery, parsers, panorámica, stream options)
│   ├── test_refcam.cpp                # Reference camera: detection, FOV, servo, fit, selection
│   ├── test_refcam_extras.cpp         # Panorama click regression, persistence, ONVIF Imaging
│   ├── test_facetrack.cpp             # Face tracking: tracker, framing, control loop, real models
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
