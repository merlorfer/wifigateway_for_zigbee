# WiFi Gateway – Használati útmutató

Ez a leírás azt mutatja be, hogyan kell összekötni és üzembe helyezni a
WiFi Gateway-t (ESP32-C3, beépített 0.42" OLED kijelzővel) a CLCode01
Zigbee Gateway-jel (ESP32-C6).

## 1. Architektúra

```
[Böngésző / mobil]
      ↕ HTTP (WiFi, pl. 192.168.68.x)
[WiFi Gateway — ESP32-C3]   ← ezt a projektet írja le ez a dokumentum
      ↕ UART (soros vezeték, 115200 baud)
[CLCode01 — ESP32-C6, Zigbee koordinátor]
```

A WiFi Gateway feladata: WiFi-n keresztül kiszolgálja a CLCode01 webes
kezelőfelületét, miközben a tényleges parancsokat/logokat egy sima soros
(UART) vezetéken küldi tovább a CLCode01-nek. A CLCode01-nek emiatt **nem
kell saját WiFi-t futtatnia** — a rádiója szabadon marad a Zigbee-nek.

---

## 2. Előfeltétel: CLCode01 átállítása UART módba

A CLCode01 alapból USB-Serial-JTAG-on (a saját USB portján) kommunikál.
Ezt **egyszer** át kell állítani UART módba, mielőtt a fizikai
vezetékes összeköttetés értelmet nyerne.

1. Kösd a CLCode01-et USB-n a gépedhez, és nyisd meg a soros konzolját:
   ```
   idf.py -p COMx monitor
   ```
2. Gépeld be (és Enter-rel küldd el) a következő sort **közvetlenül a
   konzolba**:
   ```
   {"cmd":"set_global_settings","params":{"serial_interface":1}}
   ```
   Válaszként egy `>>>{"status":"ok",...}` sort kell látnod, benne az
   üzenettel, hogy újraindítás szükséges az életbe lépéshez.
3. Indítsd újra a CLCode01-et (fizikai reset, vagy küldd el ugyanígy:
   `{"cmd":"reboot","params":null}`).

Ezután a CLCode01 a saját UART0-ján (GPIO16 = TX, GPIO17 = RX) fog
kommunikálni és logolni — a natív USB-JTAG konzolján a további logok már
**nem** fognak megjelenni, ez a várt viselkedés.

> Ha vissza szeretnél állni USB-JTAG módba, ugyanígy küldd el UART-on
> keresztül (ld. lentebb, 6. pont) a
> `{"cmd":"set_global_settings","params":{"serial_interface":0}}`
> parancsot, majd indítsd újra a CLCode01-et.

---

## 3. Fizikai bekötés

A jelenlegi firmware-konfiguráció szerint az alábbi lábakat kell
összekötni (keresztben: TX → RX):

| | WiFi Gateway (ESP32-C3) | CLCode01 (ESP32-C6) |
|---|---|---|
| TX → | **GPIO4** | → RX **GPIO17** |
| RX ← | **GPIO7** | ← TX **GPIO16** |
| GND | **GND** | **GND** |

**Fontos:**
- A **GND–GND összekötés kötelező**, e nélkül a TX/RX helyes bekötése
  mellett sem fog működni a soros kommunikáció.
- Mindkét chip 3,3 V-os logikai szintet használ, szintillesztő áramkör
  nem kell.
- Mindkét oldalon a fő pin-fejlécen található lábakról van szó (a
  CLCode01-en a GPIO16/17 az U0TXD/U0RXD alapértelmezett UART0 láb,
  nincs szükség külön forrasztási pontra — ellentétben a korábban
  használt GPIO21-gyel, ami csak forrasztható pad-ként érhető el).

Az OLED kijelző a WiFi Gateway boardra van már gyárilag forrasztva, azt
nem kell külön bekötni.

---

## 4. A WiFi Gateway firmware felégetése

```powershell
D:\Programing\esp-idf\v5.5.1\esp-idf\export.ps1
cd D:\Programing\esp-idf\projects\AiAgent\WiFiGateway
idf.py -p COMx flash monitor
```

Ez egy menetben felégeti a bootloadert, a partíciós táblát, az
alkalmazást és a beépített web UI-t (SPIFFS) is. A `monitor` a `flash`
után rögtön megnyitja a soros konzolt — érdemes rajta tartani a szemed
az első indításkor.

*(A COMx port számát Eszközkezelőben, "Portok (COM és LPT)" alatt tudod
ellenőrizni — a WiFi Gateway natív USB-Serial-JTAG eszközként jelenik
meg.)*

---

## 5. Első indítás – WiFi beállítás

Mivel a gateway-nek még nincs elmentve WiFi jelszava, első bekapcsoláskor
(vagy ha 30 mp-en belül nem sikerül csatlakoznia egy korábban mentett
hálózathoz) automatikusan **beállítási (AP) módba** áll:

1. Az OLED kijelzőn megjelenik: `Setup mode` / `GW_Setup`.
2. Csatlakozz a telefonoddal/laptopoddal a **`GW_Setup`** nevű, jelszó
   nélküli WiFi hálózathoz.
3. Nyisd meg böngészőben: `http://192.168.4.1`
4. Add meg az otthoni/üzemi WiFi hálózat SSID-jét és jelszavát, majd
   mentsd el.
5. A gateway automatikusan újraindul, és rácsatlakozik a megadott
   hálózatra. Az OLED kijelzőn ezután a kapott IP cím jelenik meg
   (esetleg két sorra tördelve, ha hosszú).

---

## 6. Ellenőrzés – működik-e a soros kapcsolat a CLCode01-gyel

A gateway induláskor **addig próbálkozik** (kb. 1 másodpercenként), amíg
a CLCode01 nem válaszol egyszer sikeresen — utána leáll a próbálkozással
(ez csak a bekötés ellenőrzésére szolgál, nem folyamatos monitorozás).
Ha a kapcsolat menet közben megszakadna, egy újraindítás újra
végigfuttatja az ellenőrzést.

Az eredmény **három helyen** látszik:

1. **Soros konzol** (`idf.py monitor` a WiFi Gateway-en): sikeres
   kapcsolatnál megjelenik egy `LINK_HEALTH: CLCode01 link OK` sor.
   Amíg nem sikerül, nincs ilyen sor (csendben próbálkozik).
2. **OLED kijelző**: az alsó sor `UART OK`-ra vált, amint sikerült.
   Addig `UART...`-ot mutat.
3. **Webes felület**: a gateway IP-jén megnyitott oldal jobb felső
   sarkában egy jelző látszik — piros "CLCode01: nincs kapcsolat", majd
   zöld "CLCode01: OK", amint sikerül a kapcsolat.

Ha egyik jelző sem vált zöldre/OK-ra percekig:
- Ellenőrizd a TX/RX/GND bekötést (ld. 3. pont) — leggyakoribb hiba a
  hiányzó GND összekötés, vagy felcserélt TX/RX.
- Ellenőrizd, hogy a CLCode01 valóban UART módban van-e (ld. 2. pont) —
  ha még USB-JTAG módban van, a fizikai UART vezetéken nem fog
  válaszolni.
- Ellenőrizd a CLCode01 tápellátását (be van-e kapcsolva, kap-e
  áramot).

---

## 7. Webes felület használata

Miután a gateway rácsatlakozott a WiFi hálózatra (5. pont), a kijelzőn
mutatott IP címet böngészőbe írva ugyanaz a kezelőfelület érhető el, mint
amit korábban a CLCode01 saját (SoftAP-os) WiFi módjában megszoktál —
eszközlista, szabályok, logok, stb. A háttérben minden `/api/*` hívás a
soros vezetéken keresztül jut el a CLCode01-hez.

**Ismert korlátozás:** a "Log history" (session fájlok listázása/törlése)
funkció jelenleg nem érhető el a gateway-en keresztül, mivel ehhez a
CLCode01-en nincs soros parancs (ez a funkció eredetileg csak a CLCode01
saját FAT-partíciójáról olvasott közvetlenül).

---

## 8. Firmware-konfiguráció módosítása (ha szükséges)

Ha más hardvert használsz (pl. más lábkiosztású OLED-variáns), az
alábbi paraméterek `idf.py menuconfig`-ban állíthatók, illetve a
tartós, verziókövetett alapértékük a
[`sdkconfig.defaults.esp32c3`](sdkconfig.defaults.esp32c3) fájlban van:

| Beállítás | Jelenlegi érték | Mit jelent |
|---|---|---|
| `GW_UART_TX_GPIO` | 4 | Gateway → CLCode01 (RX) |
| `GW_UART_RX_GPIO` | 7 | Gateway ← CLCode01 (TX) |
| `GW_OLED_ENABLED` | bekapcsolva | OLED kijelző használata |
| `GW_OLED_SDA_GPIO` | 5 | OLED I2C SDA |
| `GW_OLED_SCL_GPIO` | 6 | OLED I2C SCL |
| `GW_AP_SSID` | `GW_Setup` | Beállítási AP neve |
| `GW_STA_CONNECT_TIMEOUT_SEC` | 30 | Ennyi mp után esik vissza AP módba |

A `main/Kconfig.projbuild` fájlban minden opcióhoz tartozik részletes
súgó szöveg is (pl. az OLED lábkiosztás ismert alternatív variánsairól).
