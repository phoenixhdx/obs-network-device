<p align="center">
  <img src="banner.svg" alt="PhoenixHDX · obs-network-device" width="820">
</p>

<p align="center">
  <img alt="OBS Studio 32+ / 33+" src="https://img.shields.io/badge/OBS_Studio-32%2B_%7C_33%2B-2ea44f">
  <img alt="Platforms: Windows | Linux | macOS" src="https://img.shields.io/badge/platforms-Windows_%7C_Linux_%7C_macOS-f46036">
  <img alt="Built-in MCP: Streamable HTTP" src="https://img.shields.io/badge/MCP-127.0.0.1%3A4456%2Fmcp-ffb627">
  <img alt="obs-websocket v5 vendor" src="https://img.shields.io/badge/obs--websocket_v5-vendor_API-57606a">
</p>

<p align="center"><b>English</b> · <a href="#es">Español</a> · <a href="#pt-br">Português (Brasil)</a></p>

**`obs-network-device` is an OBS Studio plugin for ONVIF network cameras, interactive PTZ control, calibrated reference-camera aiming, ONNX face tracking, Kandao 360° integration, and AI/LLM control via a built-in MCP server and `obs-websocket` v5.**

## Features

| | |
|---|---|
| 🎥 **ONVIF & Low-Latency Network Source** | WS-Discovery scanner, automatic ONVIF profile inspection (`Media` / `Media2`), and 7 transport modes (RTSP UDP/TCP/Multicast/HTTP, direct MJPEG, and native continuous HTTP Snapshot) with zero-buffer and GPU hardware decode controls. |
| 🕹️ **Unified PTZ Console & Panorama** | Click-to-center and drag-to-zoom on stitched panoramas, visual thumbnail presets, on-screen proportional 2D joystick, and USB gamepad/joystick support. |
| 🎯 **Calibrated Reference Camera** | Aim one or more PTZ cameras by clicking or dragging on a wide-angle reference camera (or a Kandao 360° panorama), with a calibration wizard and *Don't move camera on Program* protection. |
| 👤 **ONNX Face Tracking & Follow the Speaker** | Local ONNX Runtime face detection & tracking (`closeup`, `medium`, `group` framing) plus speaker following that combines Kandao audio DOA (`0–360°`) with detected faces. |
| 🌐 **Kandao Meeting Pro 360° & Omni Mode** | Native mDNS discovery (`_kandao._tcp`) for [`phoenixhdx/kandao-multistreamer`](https://github.com/phoenixhdx/kandao-multistreamer), live dual-fisheye dewarp/stitch source, audio DOA zones, full hardware/config control, and 1-click **Omni Mode** (hardware-stitched RTSP via `MeetingHost` OSC `:8080` for low-CPU OBS PCs). |
| 📺 **Multi-PhoenixHDX Provisioning, SRT Outputs & Audio Matrix** | Discovers PhoenixHDX appliances via mDNS (`_hdx._tcp` / `_hdxtp._tcp`), deduplicates them with their EagleEye ONVIF camera by IP, provisions **EagleEye + DVI-In Capture + Microphones (OBS Audio Mixer)** in 1 click, streams independent **DVI 1 (1080p + AAC)** and **DVI 2 (720p Baseline 1-ref)** SRT outputs simultaneously, edits `/api/v1/audio/matrix`, and removes all provisioned sources cleanly on delete. |
| 🤖 **Built-in MCP Server + `obs-websocket` v5** | Exposes all **47** camera, PTZ, face-tracking, snapshot (multimodal JPEG vision), Kandao, and PhoenixHDX commands over **Streamable HTTP MCP** at `http://127.0.0.1:4456/mcp` and as `obs-websocket` vendor `"obs-network-device"` — with ready-to-copy client presets in the UI. |

---

## Production Workflow (5 Steps)

<p align="center">
  <img src="workflow.svg" alt="obs-network-device 5-Step Production Workflow" width="900">
</p>

Every window in `obs-network-device` is localized (**English**, **Español**, **Português**), includes contextual tooltips and a **? Help** button, and is reachable directly from the **PTZ Dock quick bar** (`Explorer` · `PhoenixHDX` · `RefCam` · `MCP` · `? Workflow`):

```mermaid
flowchart LR
  subgraph LAN["Local Network / ZeroTier"]
    ONVIF["ONVIF PTZ Cameras"]
    KANDAO["Kandao 360°<br/>(Local or Omni)"]
    HDX["PhoenixHDX Units<br/>(EagleEye + DVI-In + Mics)"]
  end

  subgraph OBS["OBS Studio + obs-network-device"]
    EXP["1. Explorer / PhoenixHDX<br/>(1-click Provision)"]
    MIX["OBS Scenes &amp;<br/>Audio Mixer"]
    PTZ["2. PTZ Dock<br/>(Unified Command Bar)"]
    REF["3. Reference Dock<br/>(Click-to-Aim + ONNX)"]
    OUT["4. PhoenixHDX Manager<br/>(SRT DVI 1/2 + Audio Matrix)"]
    MCP["5. MCP Server :4456<br/>(47 Tools)"]
  end

  AI["Claude Code · Antigravity CLI · OpenCode"]

  ONVIF --> EXP
  KANDAO --> PTZ
  HDX --> EXP
  EXP --> MIX
  PTZ --> ONVIF
  REF --> PTZ
  MIX --> OUT
  OUT -->|"SRT DVI 1 (1080p+AAC)<br/>SRT DVI 2 (720p Baseline)"| HDX
  AI <-->|"Streamable HTTP MCP"| MCP
  MCP <--> PTZ
  MCP <--> REF
  MCP <--> OUT
```

| Step | Window (Quick Bar Button) | What you do |
|---|---|---|
| **1** | **Explorer** / **PhoenixHDX** | Click **Scan network**. Add ONVIF cameras directly, or select a **PhoenixHDX** and click **Provision all in OBS** to add EagleEye + DVI-In + HDX Microphones (OBS Mixer) + SRT URLs in one step. |
| **2** | **PTZ Dock** | Operate PTZ cameras (virtual/USB joystick, visual presets, panorama sweep) and Kandao 360° (local stitch or low-CPU Omni Mode). |
| **3** | **RefCam** | Calibrate a fixed wide camera or Kandao 360° once, then click/drag to aim PTZs, press-and-hold for ONNX Face Tracking, or enable *Follow the Speaker*. |
| **4** | **PhoenixHDX** | Send OBS Program or any dedicated scene/source to **DVI 1** and **DVI 2** across multiple PhoenixHDX units, and tune hardware microphone gains/routes in the **Hardware Audio Matrix** tab. |
| **5** | **MCP** | Pick your AI client preset (**Claude Code**, **Antigravity CLI**, **OpenCode**) and click **Copy** to orchestrate all 47 tools. |

---

## Built-in MCP Server (AI / LLM Control)

When OBS Studio is running, `obs-network-device` starts a local **Streamable HTTP** MCP server (MCP `2025-03-26` / `2025-06-18`) bound exclusively to loopback:

- **Endpoint:** `http://127.0.0.1:4456/mcp`
- **Configuration in OBS:** **Tools → MCP server** (enable/disable or change port; saved in `mcp.json`)
- **Security:** binds to `127.0.0.1` only and validates the HTTP `Origin` header to prevent browser DNS rebinding.
- **Vision support:** snapshot tools (`capture_snapshot`, `capture_panorama`, `kandao_snapshot`) automatically return standard MCP `image` content blocks (`image/jpeg`) so multimodal LLMs can see cameras directly.

### Configure in Claude Code

```bash
claude mcp add --transport http obs-network-device http://127.0.0.1:4456/mcp
```

Or add to `.mcp.json` (project) / `~/.claude.json` (user):

```json
{
  "mcpServers": {
    "obs-network-device": {
      "type": "http",
      "url": "http://127.0.0.1:4456/mcp"
    }
  }
}
```

### Configure in Claude Desktop

Claude Desktop uses stdio servers in `claude_desktop_config.json` (`~/Library/Application Support/Claude/claude_desktop_config.json` on macOS, `%APPDATA%\Claude\claude_desktop_config.json` on Windows). Bridge to the local Streamable HTTP endpoint using `mcp-remote`:

```json
{
  "mcpServers": {
    "obs-network-device": {
      "command": "npx",
      "args": ["-y", "mcp-remote", "http://127.0.0.1:4456/mcp"]
    }
  }
}
```

### Configure in Antigravity CLI

Add to `~/.gemini/config/mcp_config.json`:

```json
{
  "mcpServers": {
    "obs-network-device": {
      "url": "http://127.0.0.1:4456/mcp"
    }
  }
}
```

### Configure in OpenCode

Add to `opencode.json` (project root) or `~/.config/opencode/opencode.json`:

```json
{
  "$schema": "https://opencode.ai/config.json",
  "mcp": {
    "obs-network-device": {
      "type": "remote",
      "url": "http://127.0.0.1:4456/mcp",
      "enabled": true
    }
  }
}
```

### Key MCP / `obs-websocket` Tool Groups

| Category | Tools |
|---|---|
| **Discovery & Vision** | `describe_capabilities`, `list_cameras`, `capture_snapshot`, `capture_panorama` |
| **PTZ Control** | `ptz_move_absolute`, `ptz_home`, `ptz_stop`, `ptz_list_presets`, `ptz_goto_preset` |
| **Reference Camera & Face Tracking** | `refcam_get_status`, `refcam_aim_point`, `refcam_aim_box`, `face_track_start`, `face_track_stop`, `face_track_set_framing`, `face_track_follow_speaker`, `face_track_status` |
| **Kandao 360° & MultiStreamer** | `kandao_list_devices`, `kandao_get_status`, `kandao_set_assist_mode`, `kandao_app_status`, `kandao_get_controls`, `kandao_set_controls`, `kandao_invoke_hidl`, `kandao_set_config`, `kandao_streaming`, `kandao_clock`, `kandao_events`, `kandao_events_subscribe`, `kandao_presets`, `kandao_preset_save`, `kandao_preset_apply`, `kandao_preset_delete`, `kandao_logs`, `kandao_snapshot` |
| **Kandao Omni Mode (OSC `:8080`)** | `kandao_omni_status`, `kandao_omni_start` (auto-creates/updates OBS RTSP source), `kandao_omni_stop`, `kandao_omni_cv` |
| **PhoenixHDX Multi-HDX & Audio Matrix** | `hdx_list_devices`, `hdx_provision_obs`, `hdx_remove_device`, `hdx_output_status`, `hdx_output_start`, `hdx_output_stop`, `hdx_audio_matrix_get`, `hdx_audio_matrix_set` |

---

## Installation

### Windows (x64)
1. Download the Windows release ZIP from [**Releases**](https://github.com/phoenixhdx/obs-network-device/releases) and close OBS Studio.
2. Extract `obs-network-device/` into `C:\ProgramData\obs-studio\plugins\obs-network-device\`.
   - *Note:* If you use a portable OBS ZIP, place it in `<OBS>\obs-plugins\64bit\` / `data\obs-plugins\obs-network-device\` and ensure the Visual C++ Redistributable (x64) is installed.

### macOS (Universal `arm64;x86_64`)
1. Copy `obs-network-device.plugin` into `~/Library/Application Support/obs-studio/plugins/`.
2. Launch OBS Studio `32.0+` or `33.0+`.

### Linux (`x86_64`)
1. Extract the release package into `~/.config/obs-studio/plugins/obs-network-device/` (or `/usr/lib/obs-plugins/`).

## Build from source

```bash
# macOS (Universal)
cmake --preset macos
cmake --build --preset macos --config RelWithDebInfo
ctest --test-dir build_macos -C RelWithDebInfo --output-on-failure

# Linux (and cross-compiling Windows packages on Linux)
make linux
make windows
```

See also [docs/FACE-TRACKING.md](docs/FACE-TRACKING.md) and [docs/REFERENCE-CAMERA.md](docs/REFERENCE-CAMERA.md) for detailed calibration and model licensing guides.

---

<a id="es"></a>

<p align="center"><a href="#">English</a> · <b>Español</b> · <a href="#pt-br">Português (Brasil)</a></p>

**`obs-network-device` es un plugin de OBS Studio para cámaras de red ONVIF, control PTZ interactivo, apuntado por cámara de referencia calibrada, seguimiento facial con ONNX Runtime, integración Kandao 360° y control por IA/LLM mediante servidor MCP integrado y `obs-websocket` v5.**

## Funcionalidades

| | |
|---|---|
| 🎥 **Fuente ONVIF de baja latencia** | Escáner WS-Discovery, inspección automática de perfiles ONVIF (`Media` / `Media2`) y 7 modos de transporte (RTSP UDP/TCP/Multicast/HTTP, MJPEG directo y Snapshot HTTP continuo) con modo cero buffer y decodificación por GPU. |
| 🕹️ **Consola PTZ unificada y Panorámica** | Clic para centrar y arrastrar para encuadrar con zoom sobre panorámicas cosidas, presets visuales con miniatura, joystick 2D en pantalla y soporte para gamepad/joystick USB. |
| 🎯 **Cámara de referencia calibrada** | Apuntá una o más cámaras PTZ haciendo clic o arrastrando sobre una cámara fija gran angular (o la panorámica Kandao 360°), con asistente de calibración y protección *No mover cámara al aire*. |
| 👤 **Seguimiento facial ONNX y *Follow the Speaker*** | Detección y seguimiento facial local con ONNX Runtime (encuadres `closeup`, `medium`, `group`) + seguimiento del orador combinando DOA de voz de la Kandao (`0–360°`) con rostros detectados. |
| 🌐 **Kandao Meeting Pro 360° y Modo Omni** | Descubrimiento automático mDNS (`_kandao._tcp`) de [`phoenixhdx/kandao-multistreamer`](https://github.com/phoenixhdx/kandao-multistreamer), fuente 360° dual-fisheye en vivo, zonas de audio DOA, control completo de hardware/configuración y **Modo Omni** en un clic (RTSP 360° cosido por hardware MediaTek vía `MeetingHost` OSC `:8080`, ideal para PCs OBS con poca CPU). |
| 📺 **Multi-PhoenixHDX, Aprovisionamiento y Matriz de Audio** | Descubre equipos PhoenixHDX por mDNS (`_hdx._tcp` / `_hdxtp._tcp`), los unifica por IP con su cámara EagleEye ONVIF, aprovisiona **EagleEye + Capturadora DVI-In + Micrófonos (Mezclador OBS)** en 1 clic, envía salidas SRT **DVI 1 (1080p+AAC)** y **DVI 2 (720p Baseline 1-ref)** en simultáneo, edita `/api/v1/audio/matrix` y limpia todas sus fuentes al quitar el equipo. |
| 🤖 **Servidor MCP integrado + `obs-websocket` v5** | Expone las **47** herramientas de cámaras, PTZ, face tracking, capturas JPEG multimodales, Kandao y PhoenixHDX por **MCP Streamable HTTP** en `http://127.0.0.1:4456/mcp` y como vendor `"obs-network-device"` en `obs-websocket`, con snippets listos para copiar en la UI. |

## Flujo de trabajo recomendado (5 pasos)

Desde la **barra rápida del Dock PTZ** (`Explorar` · `PhoenixHDX` · `RefCam` · `MCP` · `? Flujo`) accedés a todas las ventanas sin navegar menús, con tooltips y ayuda integrada en Español, Inglés y Portugués:

1. **Descubrir y Aprovisionar (`Explorar` / `PhoenixHDX`):** Escaneá la red (ONVIF + mDNS). En un PhoenixHDX tocá **Aprovisionar todo en OBS** para sumar EagleEye + DVI-In + Micrófonos en el mezclador + URLs SRT en 1 clic.
2. **Control PTZ y Kandao 360° (`Dock PTZ`):** Operá las PTZ con joystick virtual/USB, presets visuales, panorámica o Kandao 360° (cosido local o Modo Omni hardware).
3. **Cámara de Referencia e IA (`RefCam`):** Calibrá una sola vez una cámara fija o Kandao 360° para apuntar con clic/arrastre, activar Face Tracking ONNX o *Seguir a quien habla*.
4. **Salidas Multi-HDX y Matriz de Audio (`PhoenixHDX`):** Enviá Program o escenas dedicadas a **DVI 1** y **DVI 2** en varios HDX y ajustá ganancias/ruteos desde la pestaña **Matriz de Audio Hardware**.
5. **Automatización IA (`MCP`):** Elegí tu cliente (**Claude Code**, **Antigravity CLI**, **OpenCode**) y copiá la configuración con 1 clic para usar las 47 herramientas.

## Configuración del servidor MCP integrado

Al abrir OBS Studio, el plugin levanta el servidor MCP en **`http://127.0.0.1:4456/mcp`** (configurable en **Herramientas → Servidor MCP**). Solo escucha en `127.0.0.1` y valida `Origin`.

### Claude Code
```bash
claude mcp add --transport http obs-network-device http://127.0.0.1:4456/mcp
```

### Claude Desktop (`claude_desktop_config.json`)
```json
{
  "mcpServers": {
    "obs-network-device": {
      "command": "npx",
      "args": ["-y", "mcp-remote", "http://127.0.0.1:4456/mcp"]
    }
  }
}
```

### Antigravity CLI (`~/.gemini/config/mcp_config.json`)
```json
{
  "mcpServers": {
    "obs-network-device": {
      "url": "http://127.0.0.1:4456/mcp"
    }
  }
}
```

### OpenCode (`opencode.json` o `~/.config/opencode/opencode.json`)
```json
{
  "$schema": "https://opencode.ai/config.json",
  "mcp": {
    "obs-network-device": {
      "type": "remote",
      "url": "http://127.0.0.1:4456/mcp",
      "enabled": true
    }
  }
}
```

---

<a id="pt-br"></a>

<p align="center"><a href="#">English</a> · <a href="#es">Español</a> · <b>Português (Brasil)</b></p>

**`obs-network-device` é um plugin do OBS Studio para câmeras de rede ONVIF, controle PTZ interativo, mira por câmera de referência calibrada, rastreamento facial com ONNX Runtime, integração Kandao 360° e controle por IA/LLM via servidor MCP embutido e `obs-websocket` v5.**

## Recursos principais

| | |
|---|---|
| 🎥 **Fonte ONVIF de baixa latência** | Descoberta WS-Discovery, inspeção automática de perfis ONVIF (`Media` / `Media2`) e 7 modos de transporte (RTSP UDP/TCP/Multicast/HTTP, MJPEG direto e Snapshot HTTP contínuo). |
| 🕹️ **Console PTZ unificado e Panorâmica** | Clique para centralizar e arraste para dar zoom em panorâmicas, presets visuais com miniatura, joystick 2D na tela e suporte a gamepad USB. |
| 🎯 **Câmera de referência e Face Tracking** | Mire câmeras PTZ a partir de uma câmera grande-angular (ou Kandao 360°), com assistente de calibração, rastreamento facial local ONNX e *Follow the Speaker* via DOA de voz. |
| 🌐 **Kandao 360° e Modo Omni** | Descoberta mDNS (`_kandao._tcp`) do [`kandao-multistreamer`](https://github.com/phoenixhdx/kandao-multistreamer), fonte 360° dual-fisheye e **Modo Omni** (RTSP 360° por hardware via `MeetingHost` OSC `:8080` para PCs com pouca CPU). |
| 📺 **Multi-PhoenixHDX e Matriz de Áudio** | Provisionamento em 1 clique (**EagleEye + DVI-In + Microfones no Mixer do OBS**), saídas SRT simultâneas **DVI 1 (1080p+AAC)** e **DVI 2 (720p Baseline)** e controle da matriz de áudio hardware (`/api/v1/audio/matrix`). |
| 🤖 **Servidor MCP embutido (`127.0.0.1:4456/mcp`)** | **47 ferramentas** compatíveis com **Claude Code**, **Claude Desktop**, **Antigravity CLI** e **OpenCode** (com snippets prontos para copiar na UI) além do vendor `"obs-network-device"` no `obs-websocket` v5. |

## Fluxo de trabalho em 5 passos

A partir da **barra rápida do Dock PTZ** (`Explorar` · `PhoenixHDX` · `RefCam` · `MCP` · `? Fluxo`) você acessa todas as janelas traduzidas (**EN / ES / PT-BR**) com tooltips e ajuda integrada: **1)** Descobrir e provisionar ONVIF/PhoenixHDX → **2)** Controlar PTZ e Kandao 360° → **3)** Calibrar RefCam e Face Tracking ONNX → **4)** Gerenciar saídas SRT DVI 1/2 e Matriz de Áudio → **5)** Orquestrar via MCP.
