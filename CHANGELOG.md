# Changelog

Todas las novedades relevantes de `obs-network-device` se documentan en este archivo.

## [Unreleased]

### Agregado
- **Cámara de referencia** (dock y menú *Herramientas* `Cámara de referencia (PTZ)`): cualquier fuente de video de OBS (USB/V4L2/DirectShow, otra cámara de red, RTSP/SRT, NDI, multimedia) como vista fija; clic = centrar la PTZ elegida en ese punto, arrastrar un cuadro = centrar + zoom para que el cuadro llene la vista; contorno de color con la vista actual de cada PTZ asociada.
- Varias PTZ por cámara de referencia (y varias referencias por PTZ), botones de color y atajos de teclado *Cámara de referencia: elegir PTZ 1..9*; opción **No mover la cámara que está al aire** (mira Programa y Vista previa con escenas anidadas y grupos; Mayús+clic fuerza).
- **Asistente de calibración por par (referencia, PTZ)**: detección automática de un objetivo brillante (LED IR, linterna) con umbral, tamaño, ambigüedad, estabilidad y resta de fondo, o marcado manual; centrado automático de la PTZ por servo visual sobre su propio video o confirmación manual; 6–12 puntos con cobertura, error por punto (ajuste y leave-one-out), atípicos y guardado automático; segunda profundidad opcional.
- **Medición del campo de visión vs zoom** de cada PTZ por correlación de fase sobre su propio video (5 zooms), guardada por cámara y usada por el servo, el cuadro→zoom, los contornos y la panorámica.
- Control del **filtro IR** (ONVIF Imaging `IrCutFilter`): el asistente ofrece modo noche durante la calibración y restaura el modo original.
- Simulador (sala con textura, cámara de referencia con distorsión, PTZ desplazada con cinemática pan/tilt/zoom, ruido y LED visible/IR) y pruebas que ejercitan el código real; `tests/CMakeLists.txt` compila el núcleo y las pruebas sólo con Qt.

### Corregido
- **El clic en la panorámica no centraba la cámara en el punto clicado.** La escala píxel ↔ pan/tilt salía del armado de la panorámica, que sólo es correcto cuando las fotos vecinas se solapan; sin solapamiento el registro aceptaba coincidencias falsas (o un paso fijo del 72%) y los clics lejos del centro de cada foto erraban (simulado: 11% de la vista rms, 23% máx.). Ahora el escaneo mide el campo de visión antes de empezar (también en la inclinación de cada fila), arma las fotos por su pan/tilt real, descarta registros dudosos (ZNCC y geometría), convierte cada clic con el modelo de cámara de la foto bajo el cursor y espera una imagen quieta y actualizada en cada foto. Error simulado tras la corrección: 0,7% rms / 1,7% máx. La dirección de los ejes se detecta sola.

## [1.0.0] - 2026-11-24

### Agregado
- Fuente nativa **`Dispositivo de red`** (`network_device_source`) para OBS Studio 32+ / 33+ en Windows x64.
- Descubrimiento automático ONVIF en LAN por **WS-Discovery** (`239.255.255.250:3702`) y agregado manual por IP/puerto.
- Inspección ONVIF **Media1 y Media2** (`H.264`, `H.265`, `MJPEG`), autenticación **WS-UsernameToken PasswordDigest** con ajuste automático de desfase horario y vista previa por Snapshot HTTP.
- Audio de cámara integrado como canal independiente en el **Mezclador de audio** de OBS con vúmetro propio.
- Selector de **`Perfil / Entrada detectada`** en Propiedades (`Detectar perfiles / entradas de cámara`) y 7 modos de entrada (`RTSP UDP`, `RTSP TCP`, `UDP Multicast`, `RTSP HTTP`, `RTSP Auto`, `HTTP MJPEG` y **`Snapshot HTTP continuo`** nativo sin buffer).
- Ajuste de latencia (`Cero buffer`, `Ultra baja latencia`, `Equilibrado`, `Estándar`), demuxer (`input_format`), buffer en MB, GPU hardware decode, switch de audio RTSP y opciones extra de FFmpeg.
- Dock **`Control PTZ (Red)`** con accesos directos desde **clic derecho sobre la fuente → `Ver control PTZ`**, botón en **Propiedades** y menú **Herramientas**.
- **Panorámica interactiva + `Ventana grande`:** captura en grilla serpentina (Snapshot ONVIF o captura gráfica OBS), cosido automático con solapamiento, clic para mover Pan/Tilt, **clic y arrastrar para encuadrar cuadro con Pan + Tilt + Zoom**, calibración de `Zoom opt` (`2x–40x`) y persistencia por cámara (`%APPDATA%\obs-studio\plugin_config\obs-network-device\cameras\`).
- **Presets visuales** con miniatura de imagen y coordenadas PTZ + pines sobre la panorámica, y gestión de presets internos ONVIF.
- **Joystick analógico virtual** 2D proporcional + soporte para **gamepads XInput y joysticks USB WinMM**.
- Script `scripts/package.ps1` para generar el paquete ZIP de release con verificación `SHA256SUMS.txt`.
