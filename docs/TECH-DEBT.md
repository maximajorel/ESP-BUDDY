# Technical debt

## Tray icon colour follows the eyes

- **Estado:** pendiente (pedido del dueño, 2025; no implementado).
- **Qué:** el icono de bandeja de la app de Windows es un PNG fijo amarillo
  (`tray_buddy/src-tauri/icons/tray.png`), cargado una sola vez con
  `Image::from_bytes(include_bytes!("../icons/tray.png"))` en
  `tray_buddy/src-tauri/src/main.rs:221`. Debería ser dinámico según el color de
  los ojos del Buddy (p. ej. generando/recoloreando el icono con el `eyeRgb` que
  el equipo reporta por `/api/status` y actualizándolo con `TrayIcon::set_icon`
  cuando cambie).
- **Por qué quedó como deuda:** se detectó mientras se diseñaba la pantalla de
  detección en la red; fuera del alcance de ese cambio.
