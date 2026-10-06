# Távoli firmware-frissítés: WiFi Gateway + CLCode01 (Zigbee koordinátor)

## Kontextus

A rendszer nehezen elérhető helyen lesz, ezért a firmware-t a gateway WiFi-n
keresztül tudja frissíteni. Két eszköz frissítendő:
- **WiFi Gateway (ESP32-C3, 4 MB):** saját magát tudja frissíteni (OTA).
- **CLCode01 (ESP32-C6, 4 MB):** a gateway küldi neki a firmware-t a soros
  (UART) vezetéken keresztül.

A felhasználó döntései: a firmware-fájlt a **webes felületen tölti fel**, a
frissítési végpontokra **nincs jelszó** (csak LAN-on belül elérhető).

## Fontos korlátok (mérésekből)

- **CLCode01 app mérete: 1 802 352 bájt (~1,8 MB)**, a jelenlegi `factory`
  partíció 1,875 MB. 4 MB flash-ben **nem fér el két app-slot** (A/B
  rollback), ezért a CLCode01-en **egy slotos, közvetlen felülírás** lehetséges.
  Az A/B csak az app ~6%-os méretcsökkentése után férne el — ezt nem javasolom
  most.
- A CLCode01 soros vonalát a gateway használja, ezért a firmware-átvitel is
  ezen a vonalon megy.

## Megközelítés

### A) WiFi Gateway saját OTA (ESP32-C3)

- Új partíciótábla: `nvs`, `otadata`, `phy_init`, `ota_0` (1,5 MB), `ota_1`
  (1,5 MB), `storage` (SPIFFS, web UI, ~512 KB). A jelenlegi app ~830 KB, tehát
  bőven elfér.
- Új végpont: `POST /api/gw/ota` — a feltöltött bináris törzset
  `esp_ota_write()`-tal streamelve írja az inaktív slotba, ellenőrzi a
  magic-byte-ot, majd `esp_ota_set_boot_partition()` + újraindítás. Nincs
  köztes tárolás, nem kell hozzá külső szerver.
- Webes felületen (`gw_web/`) egy "Firmware frissítés" panel fájlválasztóval.
- **Egyszeri USB-s átállás** kell (új partíciótábla), utána már WiFi-n át.
  A NVS (WiFi-adatok) offsetje (`0x9000`) változatlan marad.

### B) CLCode01 frissítés a gatewayen keresztül (ESP32-C6)

A gateway **megvalósítja az ESP ROM soros letöltő protokollt** (esptool
protokoll: SLIP keretezés, SYNC, FLASH_BEGIN / FLASH_DATA / FLASH_END,
MD5-ellenőrzés). Ez nem igényel partíció-változtatást a CLCode01-en.

- Feltöltött `.bin` → a HTTP törzs közvetlenül folyik a ROM-protokollba
  (nincs köztes tárolás a gateway flash-ben, mert a 1,8 MB nem férne el a
  gateway-en a web UI mellett).
- A CLCode01 **bootloader (letöltő) módba kapcsolása**:
  - **Ajánlott: hardveres vezérlés.** A gateway 2 GPIO-ját a CLCode01
    **RST** és **GPIO9 (BOOT)** lábára kötjük. Frissítéskor a gateway lehúzza
    a BOOT-ot, pulzál az RST-n, így a CLCode01 letöltő módban indul, és ugyanazon
    a UART0 vonalon (GPIO16/17) a ROM fogadja a firmware-t. Ez **akkor is
    működik, ha a CLCode01 firmware elromlott**, mert a ROM a szilíciumban van.
  - **Csak szoftveres:** a CLCode01-be egy új parancs kerül, ami RTC
    "force download boot" bitet állít és újraindul. Csak akkor működik, ha a
    CLCode01 app még fut; ha nem, csak fizikai BOOT+RST gombbal lehet
    letöltő módba kapcsolni (USB-n).
- A gateway GPIO-kiosztása: a jelenlegi felhasznált lábak GPIO4 (TX),
  GPIO7 (RX), GPIO5/6 (OLED I2C), GPIO9 (gomb). A vezérlő lábak a szabad,
  nem strapping lábak közül jönnek (pl. GPIO0 és GPIO1; a GPIO2/8/9 a C3
  strapping lábai, ezeket kerüljük).

### Ami a gatewayen **nem** kell

A gateway saját frissítéséhez **nem kell** extra vezeték; a RST/BOOT vezérlés
kizárólag a CLCode01-hez kell.

## Kockázatok

- **Áramszünet a CLCode01 írása közben** → az app-slot sérülhet. A hardveres
  RST/BOOT vezérlés nélkül a visszaállítás fizikai gombos letöltő módot
  igényel. Ezért javasolt a hardveres vezérlés.
- **Jelszó nélkül** bárki, aki a LAN-on van, felülírhatja a CLCode01 és a
  gateway firmware-jét. A felhasználó ezt elfogadta; távoli eléréshez
  VPN-t (pl. Tailscale) javaslok a LAN-ra, **port-forwarding nélkül**.
- A ROM-os írás lassú (115200 baud, ~3–4 perc az 1,8 MB-hoz). A böngészőben
  a feltöltés ideje alatt a kapcsolat nyitva marad, ezért a httpd timeoutot
  meg kell növelni.

## Érintett fájlok (várható)

- `partitions.csv` (gateway) — új OTA-tábla
- `main/ota_update.c/h` (új) — gateway saját OTA
- `main/esp_rom_flash.c/h` (új) — ROM letöltő protokoll a CLCode01-hez
- `main/http_server.c` — `POST /api/gw/ota`, `POST /api/gw/clcode-flash`
- `main/Kconfig.projbuild` — RST/BOOT GPIO-k (Kconfig, mint a többi láb)
- `gw_web/gw_firmware.js` (új) — feltöltő panel
- CLCode01 (opcionális, csak szoftveres bootloader-belépéshez):
  `serial_cmd_task`/`ble_handlers.c` új parancs

## Ellenőrzés

1. Gateway: USB-s átállás új partíciótáblával, majd `.bin` feltöltés a webes
   felületen → újraindulás az új verzióval; hibás fájl elutasítása.
2. CLCode01: ugyanazon verzió visszaírása (ismert jó build) → MD5 egyezés,
   app újraindul, `get_status` válaszol.
3. Megszakítás-teszt tesztkészüléken: áramszünet írás közben → ROM-os
   újrafelírás hardveres vezérléssel.
4. Nyitott pontok hardveren kell ellenőrizni: C6 SuperMini RST láb
   elérhetősége, letöltő módban a UART0 valóban GPIO16/17-en van-e, C3
   SuperMini flash mérete (4 MB feltételezett).

## Döntés kérése

Melyik legyen az első lépés? Javaslat: **A) gateway OTA** (nincs hardver-
változás, csak egyszeri USB-s átállás), majd **B) CLCode01** a hardveres
RST/BOOT vezérléssel.
