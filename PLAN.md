# Terv: UART/USB-JTAG váltás + WiFi Gateway ESP firmware

## Kontextus

A CLCode01 (ESP32-C6, Zigbee koordinátor) jelenleg kizárólag USB Serial JTAG-on kommunikál
(parancsok + logok). A cél: egy másik ESP-t "WiFi gateway"-ként lehet hozzáforrasztani a
UART lábakra, ami az otthoni WiFi-n teszi elérhetővé a webes felületet és a logokat.
Ehhez két dolog szükséges:

1. CLCode01-ben NVS runtime flag: USB-JTAG ↔ UART0 hardver lábak között váltson
2. Új "WiFi Gateway" ESP firmware projekt

---

## 1. rész: CLCode01 — NVS runtime UART/USB-JTAG váltás

### Érintett fájlok
- `main/common.h` — `global_config_t` struct bővítése
- `main/serial_cmd_task.c` — feltételes driver init + feltételes I/O
- `main/serial_cmd_task.h` — init függvény signature frissítése
- `main/log_manager.c` — `fputs(stdout)` kiváltása feltételes UART/JTAG írással
- `main/ble_handlers.c` — `set_global_settings` / `get_global_settings` parancsok bővítése

### Megvalósítás

#### A) `global_config_t` bővítése (`common.h`)
```c
typedef struct {
    // ... meglévő mezők ...
    uint8_t serial_interface;   // 0 = USB-JTAG (default), 1 = UART0
} global_config_t;
```
Az NVS size-tolerant betöltés (nvs_manager.c:162-180) automatikusan kezeli a régi firmware-rel
való kompatibilitást — az új mező 0-ra inicializálódik (= USB-JTAG marad alapértelmezett).

#### B) `serial_cmd_task.c` — dual driver support
- Init: töltse be a `global_config_t`-ből a `serial_interface` értéket (a már meglévő
  `device_manager_get_global_config()` hívással)
- Ha 0: `usb_serial_jtag_driver_install()` (jelenlegi kód)
- Ha 1: `uart_driver_install(UART_NUM_0, ...)` + `uart_param_config()` (115200 baud, 8N1)
  - ESP32-C6 UART0 alapértelmezett lábak: TX=GPIO21, RX=GPIO20 — nincs ütközés a
    meglévő GPIO9 (gomb) és GPIO15 (LED) kiosztással
- Az olvasó/írás függvényeket `static` function pointer-ekkel célszerű absztrahálni, hogy
  a task loop kódja ne legyen `#ifdef`-teli:
  ```c
  static int (*serial_read)(uint8_t*, int, TickType_t);
  static int (*serial_write)(const uint8_t*, int, TickType_t);
  ```

#### C) `log_manager.c` — log output átirányítás
A jelenlegi `fputs(line, stdout)` (114. sor) helyett:
```c
if (s_serial_interface == SERIAL_IFACE_UART) {
    uart_write_bytes(UART_NUM_0, line, len);
} else {
    usb_serial_jtag_write_bytes((const uint8_t*)line, len, pdMS_TO_TICKS(10));
}
```
Az `s_serial_interface` statikus változót az `log_manager_init()` bővített
paramétere vagy egy `log_manager_set_interface(uint8_t)` setter állítja be,
amit a `main.c` hív a két init között.

#### D) API bővítés (`ble_handlers.c`)
A meglévő `set_global_settings` / `get_global_settings` parancsokban:
```json
{ "cmd": "set_global_settings", "params": { "serial_interface": 1 } }
```
A változás reboot után lép életbe (a driver init boot-kor fut). A response tartalmazza:
```json
{ "status": "ok", "message": "Reboot required for serial_interface change" }
```
HTTP-en keresztül a meglévő `POST /api/config` endpoint-on is elérhető.

---

## 2. rész: WiFi Gateway ESP firmware (új projekt)

### Architektúra
```
[Böngésző / mobil]
      ↕ HTTP (192.168.1.x)
[WiFi Gateway ESP32]  ← STA mode → otthoni router
      ↕ UART (GPIO20/21 TX/RX, 115200)
[CLCode01 ESP32-C6]  ← Zigbee koordinátor
```

### WiFi provisioning (first boot)
- NVS-ben nincs elmentett SSID → AP módban indul: `"GW_Setup"` SSID, IP: 192.168.4.1
- Captive portal / setup oldal: SSID + jelszó megadása HTML form-on
- Elmentés NVS-be, újraindítás STA módban
- Ha STA csatlakozás 30 mp-en belül nem sikerül → vissza AP módba
- Ez a klasszikus ESP-IDF WiFi provisioning minta (nem kell külső lib, saját HTTP handler elég)

### UART protokoll (már definiált, CLCode01 oldalon)
```
Gateway → CLCode01:  {"cmd":"get_devices","params":null}\n
CLCode01 → Gateway:  I (12345) TAG: log sor\n          ← ESP_LOG (nincs prefix)
CLCode01 → Gateway:  >>>{"status":"ok","devices":[...]}\n  ← válasz (>>> prefix)
```
A gateway olvasó taskja soronként szétválasztja:
- `>>>` kezdetű → parancsválasz queue-ba
- Egyéb → log ring buffer-be

### Gateway firmware komponensei

#### 1. UART Manager task
- `uart_driver_install(UART_NUM_0, 4096, 0, ...)`, 115200 baud
- Folyamatosan olvas sorokat, szétválasztja log / válasz forgalmat
- Parancsküldés: mutex védi (egyszerre egy parancs), `xEventGroup` jelzi a `>>>` választ
- Timeout: 5 másodperc parancsra, ha nincs válasz → error JSON visszaadás

#### 2. HTTP server + web UI
- A CLCode01 web UI fájljai (HTML/CSS/JS) átmásolva a gateway projektbe (SPIFFS-be égetve)
- Ugyanazok az `/api/*` endpoint-ok, de a handler-ek nem helyi logikát futtatnak,
  hanem UART-on JSON parancsot küldenek a CLCode01-nek és a `>>>` választ adják vissza HTTP-en
- Példa proxy handler:
  ```c
  // POST /api/devices/* → {"cmd":"set_device_config","params":{...}} küldése UART-on
  // GET  /api/devices   → {"cmd":"get_devices","params":null} küldése UART-on
  ```
- A web UI JavaScript kódja NEM változik — ugyanazokat az API URL-eket hívja

#### 3. Log streaming (`GET /api/logs/live`)
- A gateway log ring buffer-éből olvas (UART-ról érkező sorok)
- Ugyanolyan JSON formátum mint CLCode01-en: `{"lines":[...], "truncated":false}`
- Opcionálisan: Server-Sent Events (`text/event-stream`) a valós idejű stream-hez

#### 4. NVS konfiguráció
- WiFi STA credentials (SSID, jelszó)
- Provisioning flag (be van-e állítva már)

### Javasolt projekt struktúra
```
AiAgent/WiFiGateway/
  main/
    main.c               — init, task indítások
    wifi_prov.c/h        — AP setup + STA connect + NVS credentials
    uart_manager.c/h     — UART I/O, log/response szétválasztás, parancsküldés
    http_server.c/h      — proxy handler-ek, log endpoint
    common.h             — shared típusok
  CMakeLists.txt
  sdkconfig.defaults     — target=esp32c6 (vagy más ESP ami a gateway lesz)
  spiffs_image/          — web UI fájlok (CLCode01-ből másolva)
```

---

## Végrehajtási sorrend

1. **CLCode01 módosítás** (1. rész): `common.h` → `log_manager.c` → `serial_cmd_task.c` → `ble_handlers.c` — tesztelés USB-JTAG módban (semmi sem változik alapértelmezetten), majd NVS-en keresztül UART=1 beállítás + reboot + oscilloszkóp/logikai analizátorral ellenőrzés GPIO21-en
2. **Gateway firmware** (2. rész): UART Manager + provisioning elsőként, HTTP proxy utoljára; tesztelés: loopback (gateway TX→RX saját maga) majd valós CLCode01-el

---

## Ellenőrzés / tesztelés

- CLCode01 UART módban: `idf.py monitor` leállítása után logikai analizátor vagy USB-UART adapter GPIO20/21-re → látszanak-e a log sorok és a parancsválaszok
- Gateway provisioning: fresh boot, AP megjelenik, SSID megadás, STA csatlakozás ellenőrzés
- E2E: böngészőből `GET /api/devices` → gateway HTTP → UART JSON → CLCode01 feldolgozás → `>>>` válasz → HTTP response megérkezik
