# WiFi Gateway – Használati útmutató

Ez a leírás azt mutatja be, hogyan kell összekötni és üzembe helyezni a
WiFi Gateway-t (ESP32-C3, beépített 0.42" OLED kijelzővel) a CLCode01
Zigbee Gateway-jel (ESP32-C6), és mit csinál a gateway önállóan
(újracsatlakozás, idő, a CLCode01 elindítása áramszünet után).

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

A gateway a saját dolgait (név, WiFi-adatok, időszerverek, időzóna) a saját
NVS-ében tárolja, a CLCode01-et ehhez nem kell módosítani.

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
**nem** fognak megjelenni, ez a várt viselkedés. A CLCode01 logjait ezután a
gateway webes felületén, a **Soros konzol** panelen lehet nézni (ld. 7. pont).

> Ha vissza szeretnél állni USB-JTAG módba, állítsd a CLCode01 webes
> felületének beállításai között a "Soros interfész" választót (ez a
> gateway-en keresztül is működik), vagy küldd el a
> `{"cmd":"set_global_settings","params":{"serial_interface":0}}`
> parancsot, majd indítsd újra a CLCode01-et. Újraindítás után a gateway
> soros kapcsolata megszűnik, amíg ismét UART módba nem állítod.

---

## 3. Fizikai bekötés

Az alapértelmezett konfiguráció szerint az alábbi lábakat kell összekötni
(keresztben: TX → RX). A gateway lábai a **Beállítások oldalon
átállíthatók** (ld. 8. pont); a CLCode01 lábai nem változnak.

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
  nincs szükség külön forrasztási pontra).

Az OLED kijelző a WiFi Gateway boardra van már gyárilag forrasztva (I2C:
GPIO5 = SDA, GPIO6 = SCL), azt nem kell külön bekötni. A board **BOOT
gombja** (GPIO9) használatban ki/be kapcsolja az OLED-et.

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

> **Új firmware-verzió után:** ha a `sdkconfig.defaults*` fájlok vagy a
> `Kconfig.projbuild` változtak (pl. új opciók), a már meglévő helyi
> `sdkconfig` a régi értékeket tartja meg. Ilyenkor töröld az `sdkconfig`
> fájlt, vagy futtasd újra: `idf.py set-target esp32c3`. (Ez a hármas NTP
> szerverlistát is érinti: a régi `sdkconfig`-gal csak az első szerver
> használható, ezt a gateway a logban jelzi.)

---

## 5. WiFi beállítás és újracsatlakozás

### Első indítás (vagy új helyre költöztetés)

Ha a gateway-nek még nincs elmentett WiFi jelszava, bekapcsoláskor
automatikusan **beállítási (AP) módba** áll:

1. Az OLED kijelzőn megjelenik: `Setup mode` / `GW_Setup`.
2. Csatlakozz a telefonoddal/laptopoddal a **`GW_Setup`** nevű, jelszó
   nélküli WiFi hálózathoz.
3. Nyisd meg böngészőben: `http://192.168.4.1`
4. Add meg a gateway nevét (opcionális, később is átírható), az otthoni/
   üzemi WiFi hálózat SSID-jét és jelszavát, majd nyomd meg a mentést.
5. Az oldal (angol nyelvű) kiírja, hogy csatlakozik, majd megjeleníti a
   kapott **IP címet** kattintható linkként. A gateway ~30 másodperc
   múlva újraindul normál módba; az OLED-en ezután szintén az IP cím
   látszik (esetleg két sorra tördelve, ha hosszú).

**A megadott adatokat a gateway csak akkor menti el, ha a csatlakozás
sikerült.** Ha elgépelted a jelszót, az oldal hibát ír, semmi nem változik,
és a korábban mentett hálózat (ha volt) megmarad.

### Ha a mentett hálózat nem érhető el induláskor

Tipikusan áramszünet után fordul elő, amikor a gateway hamarabb indul, mint
a router. Az eszköz **nem ragad beállító módban**:

- Mentett jelszóval a gateway 30 másodpercig próbál csatlakozni. Ha nem
  sikerül, feláll a `GW_Setup` AP, **de mellette percenként újrapróbálja
  a mentett hálózatot** (kísérletenként kb. 15 mp; az OLED-en ekkor
  `Router keresese` látszik). Amint sikerül, az eszköz újraindul és normál
  módban fut tovább.
- **Ha valaki az AP-hoz csatlakozik**, az újrapróbálás szünetel, hogy egy új
  hálózat beállítását ne zavarja (a próbálkozás közben az AP csatornát
  váltana, és megszakítaná a kapcsolatodat). A szünet legfeljebb 10 percig
  tart az utolsó aktivitás (csatlakozás, kilépés, oldalbetöltés) után, így
  egy véletlenül rácsatlakozott telefon nem tudja örökre blokkolni a
  helyreállást.
- **Másik helyre költöztetés:** a régi hálózat ott nincs meg, tehát a
  gateway a beállító AP-n vár. Csatlakozz a `GW_Setup`-hoz, és add meg az
  új hálózat adatait az 1.–5. lépés szerint.

### Menet közbeni szakadás

Ha a már csatlakozott gateway elveszíti a routert, magától újracsatlakozik
(a logban `STA disconnected (reason N), reconnecting...`, az OLED-en
`Reconnecting...`). Ehhez nincs időkorlát.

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
3. **Webes felület**: a jobb felső panelen a "CLCode01" jelző piros
   ("nincs kapcsolat"), majd zöld ("OK"), amint sikerül a kapcsolat.

Ha egyik jelző sem vált zöldre/OK-ra percekig:
- Ellenőrizd a TX/RX/GND bekötést (ld. 3. pont) — leggyakoribb hiba a
  hiányzó GND összekötés, vagy felcserélt TX/RX.
- Ellenőrizd, hogy a CLCode01 valóban UART módban van-e (ld. 2. pont) —
  ha még USB-JTAG módban van, a fizikai UART vezetéken nem fog
  válaszolni.
- Ellenőrizd a CLCode01 tápellátását (be van-e kapcsolva, kap-e
  áramot).

Megjegyzés: a gateway saját USB konzolján a **CLCode01 logsorai nem**
jelennek meg, azokat a gateway a memóriájában gyűjti, és a webes Soros
konzol mutatja.

---

## 7. Webes felület használata

Miután a gateway rácsatlakozott a WiFi hálózatra, a kijelzőn mutatott IP
címet böngészőbe írva ugyanaz a kezelőfelület érhető el, mint amit korábban
a CLCode01 saját (SoftAP-os) WiFi módjában megszoktál — eszközlista,
szabályok, élő log, stb. A háttérben minden `/api/*` hívás a soros
vezetéken keresztül jut el a CLCode01-hez. A böngészőfül címe a gateway
nevével kezdődik, így több gateway között is megkülönböztethetők a fülek.

A gateway ehhez a felülethez **saját, külön elemeket** ad (nem a CLCode01
felületének részei):

**Jobb felső panel**
- a gateway **neve**;
- a kerek **"T" jelző**: zöld = a gateway-nek van hálózati ideje, narancs =
  nincs (az egér fölé állva látszik a helyi idő és a CLCode01 indítás
  állapota; telefonon ugyanez a Beállítások oldalon látható);
- a **CLCode01** kapcsolat-jelző (ld. 6. pont);
- a **⚙ Beállítások** gomb (ld. 8. pont).

**Bal alsó sarok – 📜 Soros konzol:** a CLCode01 nyers logja. Másodpercenként
frissül a gateway saját, folyamatosan töltött puffere alapján (nincs
sorvesztés, nem terheli a soros vonalat). A **Frissítés** gomb ezzel szemben
egy valódi, élő parancsot küld a CLCode01-nek, és kiírja, hogy épp most
válaszolt-e. A **Csak Zigbee** jelölőnégyzet a CLCode01 meglévő "csak
Zigbee log" beállítását kapcsolja (a forrásnál szűri a logot).

**Jobb alsó sarok – ⚙ Konfig eszközök:** a szabályok (`rules.txt`) és a
teljes eszköz-/globális konfiguráció (`config.json`) exportja és importja
fájlba. Gyári visszaállítás után ezekkel lehet a beállításokat egyben
visszatölteni.

**Ismert korlátozások**
- A "Log history" (session fájlok listázása/törlése) nem érhető el a
  gateway-en keresztül, mivel ehhez a CLCode01-en nincs soros parancs.
- Ha nincs internet, de a router működik, a helyi hálózaton a gateway-en
  át továbbra is eléred és kezelheted a CLCode01-et; csak az idő nem
  szinkronizálódik (ld. 9. pont). Ilyenkor az eredeti felület
  "Óra szinkronizálása" gombjával a böngésző idejéből be lehet állítani a
  CLCode01 óráját kézzel.

---

## 8. Beállítások oldal

A jobb felső **⚙ Beállítások** gomb a `/gw_settings.html` oldalra visz (a
**← Vissza** gomb a főoldalra tér vissza). Itt van minden, ami a gateway
saját beállítása:

| Mező | Mit csinál |
|---|---|
| **Gateway neve** | A böngészőfül címében és a főoldali panelen jelenik meg. Alapértelmezés: MAC-ból képzett név (pl. `GW-A1B2`). A beállító oldalon (192.168.4.1) is megadható. |
| **OLED kijelző** | Azonnal be/ki kapcsolja a kijelzőt (mentés nélkül). A board BOOT gombjával is kapcsolható. |
| **NTP szerver 1–3** | Az időszerverek listája; az üres mező kimarad. Internet nélküli helyen megadható helyi időszerver is. |
| **Időzóna** | POSIX TZ szöveg. Gyors választó: Közép-Európa (alapértelmezés: `CET-1CEST,M3.5.0,M10.5.0/3`), Kelet-Európa, Nagy-Britannia, UTC, vagy egyéni. |
| **CLCode01 automatikus indítás** | Ld. 9. pont. |
| **TX / RX láb** | A CLCode01-gyel való soros kapcsolat GPIO-i a gateway oldalán. Alatta látszik, hogy a CLCode01 válaszolt-e. |

A **Mentés** az összes mezőt egyszerre menti, az idő-beállítások azonnal
érvénybe lépnek. Az oldalon a helyi idő, a szinkron állapota, a CLCode01
indítás állapota és a soros kapcsolat állapota is látszik.

**A soros lábak módosítása** az egyetlen, ami újraindítással jár: mentéskor
a gateway rákérdez, újraindul, majd az oldal magától újratöltődik. Néhány
tudnivaló:

- A TX és az RX nem lehet ugyanaz a láb.
- A listából hiányoznak a flash, az USB, a soros konzol és a boot-módot
  befolyásoló (strapping) lábak, valamint bekapcsolt OLED esetén az OLED
  lábai. ESP32-C3-on a választható lábak: 0, 1, 3, 4, 5, 6, 7, 10.
- A beépített OLED-es panelen az 5 és 6 akkor is a kijelzőre van kötve, ha
  a firmware-ben az OLED ki van kapcsolva; lehetőleg ne ezeket válaszd.
- Rossz láb esetén sem veszik el az elérés: a weboldal WiFi-n működik
  tovább, ott javítható.
- A mentett érték erősebb a fordítási alapértéknél. Ha az alapértelmezett
  lábpárt mented vissza, újra a fordítási érték érvényes.

---

## 9. Áramszünet utáni újraindulás: idő és a CLCode01 elindítása

A CLCode01 **minden indulásnál beállító módban** kezd (WiFi AP + BLE,
Zigbee leállítva, az órája nincs beállítva), és az automatizálás csak akkor
fut, ha Zigbee módban van és az órája be van állítva. Áramszünet után tehát
magától nem folytatná. A gateway ezt egyszer, indulás után elintézi:

1. A gateway csatlakozik a WiFi hálózathoz (ld. 5. pont).
2. Az SNTP-vel beszerzi a hálózati időt. **Időkorlát nincs:** áramszünet után
   a router rendszerint hamarabb áll fel, mint az internet, ilyenkor a
   gateway addig próbálkozik, amíg sikerül. A "T" jelző addig narancs.
3. Ha az idő megvan és a soros kapcsolat él, lekérdezi a CLCode01 állapotát:
   - **Ha a CLCode01 órája nincs beállítva** (ő is újraindult): beállítja a
     **helyi időt** (a CLCode01 az időt helyi időnek veszi, nem ismeri az
     időzónát), átváltja **Zigbee módba**, majd ellenőrzi az eredményt.
   - **Ha az órája már be van állítva** (csak a gateway indult újra): nem
     nyúl hozzá.
4. Az eredmény a logban (`CLCODE_SYNC: ...`), a "T" jelző tooltipjében és a
   Beállítások oldalon látszik: *kikapcsolva / várakozás a hálózati időre /
   várakozás a CLCode01 kapcsolatra / folyamatban / elindítva / nem volt
   szükség rá / SIKERTELEN*.

**Amit a gateway szándékosan nem csinál:**
- Nincs folyamatos figyelés: ha a CLCode01 **menet közben** összeomlik, az
  egész vezérlés megáll, és ezt nem takarja el semmi. Ilyenkor a hibát a
  programban kell keresni. (A CLCode01 újraindulás után beállító módban
  vár.)
- Internet nélkül nem erőlködik: ha nincs hálózati idő, a CLCode01
  beállító módban marad, a helyszínen kell kézzel beállítani.
- A CLCode01 órája a beállítás után szabadon fut; a nyári/téli időszámítás
  átállását nem követi (a következő beállításig).

**Ha éppen a CLCode01-et állítod közvetlenül** (a saját AP-ján vagy
BLE-n), kapcsold ki a Beállítások oldalon az **automatikus indítást**, különben
a gateway egy újraindítás után visszavihetné Zigbee módba. Az érték élőben
érvényes: ha kikapcsolt állapotban hagytad, és később bekapcsolod, miközben
a CLCode01 órája nincs beállítva, a gateway ekkor hajtja végre az indítást.

---

## 10. Hibaelhárítás

| Tünet | Teendő |
|---|---|
| A WiFi gyakran szakad (`auth -> init`, `run -> init`, sok `reconnecting`) | Az ESP32-C3 SuperMini panelek antennája gyenge lehet. Próbáld csökkenteni az adóteljesítményt: `idf.py menuconfig` → Component config → PHY → *Max WiFi TX power (dBm)*, legkisebb érték: 10. Tartósan: `CONFIG_ESP_PHY_MAX_WIFI_TX_POWER=10` a `sdkconfig.defaults.esp32c3`-ban. Tedd a gateway-t közvetlenül a router mellé: ha ott is szakad, inkább a router beállításait (WPA2/WPA3 vegyes mód, PMF) érdemes nézni. |
| Az OLED sötét marad | Az OLED lábai (`GW_OLED_SDA/SCL_GPIO`) a panel gyártási tételétől függően 5/6 vagy 8/9 lehetnek; a logban `SSD1306 init sequence failed` látszik. |
| A kijelzőn az IP cím egy része hiányzik | Hosszú címnél a kijelző több sorba tördeli; nézd mind a sort. |
| `UART OK` nem jön | Ld. 6. pont. |
| A "T" jelző narancs marad | Nincs elérhető időszerver (internet, DNS, tűzfal?) – a Beállítások oldalon ellenőrizd a szerverneveket, a logban a `TIME_SYNC` sorokat nézd. |
| A CLCode01 nem indul el magától áramszünet után | Nézd a `CLCODE_SYNC` sorokat és a Beállítások oldalon az állapotot; ellenőrizd, hogy az automatikus indítás be van-e kapcsolva. |

---

## 11. Firmware-konfiguráció módosítása (ha szükséges)

Ha más hardvert használsz (pl. más lábkiosztású OLED-variáns), az
alábbi paraméterek `idf.py menuconfig`-ban állíthatók, illetve a
tartós, verziókövetett alapértékük a
[`sdkconfig.defaults.esp32c3`](sdkconfig.defaults.esp32c3) fájlban van.
Ezek **fordítási idejű alapértékek**; a név, a WiFi-adatok, az NTP-szerverek,
az időzóna és a soros lábak futásidőben, a gateway saját NVS-ében
módosíthatók.

| Beállítás | Alapérték | Mit jelent |
|---|---|---|
| `GW_UART_TX_GPIO` | 4 | Gateway → CLCode01 (RX) |
| `GW_UART_RX_GPIO` | 7 | Gateway ← CLCode01 (TX) |
| `GW_OLED_ENABLED` | bekapcsolva | OLED kijelző használata (OLED nélküli panelen `n`) |
| `GW_OLED_SDA_GPIO` | 5 | OLED I2C SDA |
| `GW_OLED_SCL_GPIO` | 6 | OLED I2C SCL |
| `GW_OLED_BUTTON_GPIO` | 9 | Az OLED ki/be kapcsoló gomb (BOOT) |
| `GW_AP_SSID` | `GW_Setup` | Beállítási AP neve |
| `GW_STA_CONNECT_TIMEOUT_SEC` | 30 | Ennyi mp után esik vissza AP módba |
| `GW_SETUP_RETRY_INTERVAL_SEC` | 60 | Beállító módban ilyen gyakran próbálja a mentett hálózatot |
| `GW_SETUP_RETRY_ATTEMPT_SEC` | 15 | Egy újrapróbálás hossza |
| `GW_SETUP_CLIENT_PAUSE_MIN` | 10 | Az AP-n lévő kliens miatti szünet felső határa (az utolsó aktivitástól) |
| `GW_NTP_SERVER_1/2/3` | `hu.pool.ntp.org`, `time.cloudflare.com`, `time.google.com` | Alapértelmezett időszerverek |
| `GW_TIMEZONE` | `CET-1CEST,M3.5.0,M10.5.0/3` | Alapértelmezett időzóna (POSIX TZ) |

A `main/Kconfig.projbuild` fájlban minden opcióhoz tartozik részletes
súgó szöveg is (pl. az OLED lábkiosztás ismert alternatív variánsairól).
