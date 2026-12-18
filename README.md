# IoT sistem za analizu akustičke aktivnosti i kvaliteta vazduha

IoT sistem zasnovan na ESP32 mikrokontroleru koji prati akustičku aktivnost ljudi u zatvorenom prostoru u odnosu na kvalitet vazduha, sa autonomnim alarmnim sistemom.

**Autor:** Mihajlo Marković

## Sadržaj

- [Pregled](#pregled)
- [Arhitektura](#arhitektura)
- [Hardver](#hardver)
- [Obrada zvuka](#obrada-zvuka)
- [Kvalitet vazduha i alarm](#kvalitet-vazduha-i-alarm)
- [Komunikacija](#komunikacija)
- [Desktop aplikacija](#desktop-aplikacija)
- [Pokretanje](#pokretanje)
- [Zahtevi sistema](#zahtevi-sistema)
- [Ograničenja i moguća proširenja](#ograničenja-i-moguća-proširenja)

## Pregled

Uređaj se postavlja u prostoriju i u realnom vremenu prati:

- **prisustvo i kategoriju govora** (muškarac, žena ili dete)
- **parametre vazduha**: temperaturu, relativnu vlažnost, atmosferski pritisak i indeks kvaliteta vazduha (IAQ)

Sva obrada signala odvija se lokalno na mikrokontroleru (Edge obrada). Rezultati se preko Wi-Fi mreže šalju na računar, gde se čuvaju u bazi, prikazuju na grafikonima i koriste za izveštaje.

> **Privatnost:** Audio signal se obrađuje isključivo u radnoj memoriji ESP32, ne snima se i ne napušta uređaj. Računar dobija samo oznaku kategorije glasa: `MUSKO`, `ZENSKO`, `DETE` ili `NIJE`.

## Arhitektura

Sistem čine hardverski čvor (ESP32) i Windows desktop aplikacija, povezani preko lokalne Wi-Fi mreže (2,4 GHz).

- **ESP32** obrađuje zvuk (FFT, procena osnovne frekvencije F0 metodom HPS), izračunava IAQ pomoću Bosch BSEC biblioteke i upravlja LED diodama i zujalicom.
- **C# aplikacija** (.NET 8, Windows Forms) sadrži ugrađeni MQTT broker, pa eksterni server nije potreban. Primljene podatke upisuje u SQLite bazu i prikazuje ih korisniku.

![Dijagram sekvenci](images/dijagram-sekvenci.png)

### Otpornost na prekide mreže

Ako padne Wi-Fi veza ili se aplikacija zatvori, ESP32 nastavlja da meri, klasifikuje govor i upravlja alarmom. Na svakih 10 sekundi pokušava ponovo da se poveže sa brokerom (funkcija `odrzavajVezu()` ne blokira rad).

## Hardver

### Komponente

- ESP32-DevKit
- INMP441 digitalni MEMS mikrofon (I2S)
- Bosch BME680 senzor okoline (I2C)
- zelena, žuta i crvena LED dioda sa otpornicima od 220 do 330 Ω
- aktivna zujalica (do 20 mA)

### Povezivanje

| Komponenta | Interfejs  | Pinovi na ESP32                           | Napomena                                  |
| ---------- | ---------- | ----------------------------------------- | ----------------------------------------- |
| INMP441    | I2S        | SCK → GPIO 26, WS → GPIO 25, SD → GPIO 33 | VDD na 3V3, GND i L/R na GND (levi kanal) |
| BME680     | I2C        | SDA → GPIO 27, SCL → GPIO 32              | VCC na 3V3, adresa `0x76` ili `0x77`      |
| Crvena LED | GPIO izlaz | GPIO 23                                   | preko otpornika R1                        |
| Žuta LED   | GPIO izlaz | GPIO 18                                   | preko otpornika R2                        |
| Zelena LED | GPIO izlaz | GPIO 5                                    | preko otpornika R3                        |
| Zujalica   | GPIO izlaz | GPIO 19 (+), GND (-)                      | aktivna zujalica                          |

### Električna šema

![Električna šema](images/elektricna-sema.png)

## Obrada zvuka

1. Zvuk se akvizira preko I2S drajvera (`driver/i2s.h`) u 32-bitnom formatu, sa 16 DMA bafera po 256 odbiraka.
2. Funkcija `readFrame()` učitava okvir od 1024 odbirka, pomera ih udesno za 14 bita, uklanja DC komponentu i računa RMS.
3. Primenjuju se Hamming prozor i FFT (biblioteka `arduinoFFT`).
4. Okvir se smatra zvučnim samo ako važi sve sledeće:
   - RMS je iznad kalibrisanog praga
   - najmanje 70% energije spektra je u opsegu 80–4000 Hz (`speechRatio()`)
   - izraženost HPS vrha u opsegu 75–500 Hz je najmanje 8,0 (`estimateF0()`, uz paraboličnu interpolaciju)
5. Posle 16 okvira (oko 1,02 s) funkcija `decide()` uzima medijanu F0 zvučnih okvira (potrebno ih je najmanje 5) i određuje kategoriju.

### Parametri

| Parametar                                | Vrednost              |
| ---------------------------------------- | --------------------- |
| Frekvencija uzorkovanja (`SAMPLE_RATE`)  | 16000 Hz              |
| Veličina okvira (`SAMPLES`)              | 1024 uzorka (64 ms)   |
| Rezolucija FFT (`BIN_HZ`)                | 15,625 Hz             |
| Okvira po odluci (`FRAMES_PER_DECISION`) | 16                    |
| Prag glasnoće (`rmsThreshold`)           | 3 × srednja buka + 20 |

### Kategorije glasa

| Medijana F0            | Kategorija |
| ---------------------- | ---------- |
| ispod 165 Hz           | `MUSKO`    |
| od 165 do ispod 255 Hz | `ZENSKO`   |
| 255 Hz i više          | `DETE`     |

> **Kalibracija:** Pri pokretanju uređaj meri ambijentalnu buku i sam postavlja prag glasnoće. Posle testa dioda (3 s) u prostoriji treba da bude tišina oko 1 sekunde.

## Kvalitet vazduha i alarm

BSEC biblioteka radi u režimu niske potrošnje (`BSEC_SAMPLE_RATE_LP`, očitavanje na svake 3 s). Senzoru je posle uključivanja potrebno nekoliko minuta da se stabilizuje.

| IAQ                | Stanje          | LED         | Zujalica                                 |
| ------------------ | --------------- | ----------- | ---------------------------------------- |
| `iaqAccuracy == 0` | Stabilizacija   | žuta trepće | isključena                               |
| 0–100              | Dobar vazduh    | zelena      | isključena                               |
| 101–200            | Umereno zagađen | žuta        | isključena                               |
| iznad 200          | Loš vazduh      | crvena      | posle 30 s: impuls od 30 ms na svake 2 s |

Posle svakog oglašavanja zujalice odbacuju se 3 audio okvira (oko 192 ms), kako pisak ne bi bio prepoznat kao govor.

> Granice 100 i 200 preuzete su iz dokumentacije proizvođača (Bosch BSEC) i ne predstavljaju zakonsku normu.

## Komunikacija

| Parametar   | Vrednost                   |
| ----------- | -------------------------- |
| Protokol    | MQTT                       |
| Port        | TCP 1883                   |
| Tema        | `prostor/podaci`           |
| ID klijenta | `esp32-senzor`             |
| Učestalost  | približno jednom u sekundi |

Primer poruke:

```json
{
  "glas": "MUSKO",
  "temp": 24.5,
  "vlaznost": 45.1,
  "pritisak": 1017.3,
  "iaq": 52,
  "tacnost": 2,
  "alarm": 0
}
```

| Polje      | Tip    | Značenje                                                      |
| ---------- | ------ | ------------------------------------------------------------- |
| `glas`     | string | `MUSKO`, `ZENSKO`, `DETE` ili `NIJE`                          |
| `temp`     | float  | temperatura (°C)                                              |
| `vlaznost` | float  | relativna vlažnost (%)                                        |
| `pritisak` | float  | atmosferski pritisak (hPa)                                    |
| `iaq`      | int    | IAQ indeks                                                    |
| `tacnost`  | int    | pouzdanost IAQ merenja (0 = stabilizacija, 1–3 = radni režim) |
| `alarm`    | int    | 1 kada je IAQ > 200, inače 0                                  |

> **Bezbednost:** Veza je u lokalnoj mreži, bez lozinke i enkripcije na MQTT nivou.

## Desktop aplikacija

Aplikacija **Monitor prostora** koristi biblioteke `MQTTnet` i `Microsoft.Data.Sqlite`. Omogućava:

- prikaz trenutnih vrednosti
- upozorenje na alarm (svetlocrvena pozadina i sistemsko obaveštenje)
- grafikon IAQ indeksa, temperature i vlažnosti za izabrani interval (najviše 2000 tačaka)
- grafikon broja merenja po kategoriji glasa
- izvoz izveštaja u `.txt` (statistika), `.csv` (sirovi podaci) i `.png` (grafikon)

![Glavni prozor aplikacije](images/monitor-prostora.png)

### Baza podataka

Merenja se čuvaju u bazi `monitor.db`, u tabeli `merenja` sa indeksom `ix_vreme`.

| Kolona     | Tip           | Sadržaj                               |
| ---------- | ------------- | ------------------------------------- |
| `vreme`    | TEXT NOT NULL | vreme prijema (`yyyy-MM-dd HH:mm:ss`) |
| `glas`     | TEXT          | kategorija glasa                      |
| `temp`     | REAL          | temperatura (°C)                      |
| `vlaznost` | REAL          | relativna vlažnost (%)                |
| `pritisak` | REAL          | pritisak (hPa)                        |
| `iaq`      | REAL          | IAQ indeks                            |
| `tacnost`  | INTEGER       | pouzdanost BSEC proračuna (0–3)       |
| `alarm`    | INTEGER       | status alarma (0 ili 1)               |

## Pokretanje

1. Povežite komponente prema tabeli i šemi.
2. Pokrenite desktop aplikaciju na Windows računaru sa instaliranim .NET 8.
3. U datoteci `secrets.h` unesite `WIFI_IME`, `WIFI_LOZINKA` i `BROKER_IP` (lokalna IP adresa računara).
4. Otpremite firmver na ESP32.
5. Obezbedite da uređaj i računar budu na istoj Wi-Fi mreži (2,4 GHz za ESP32). Ako veza ne radi, proverite da li Windows firewall propušta TCP port 1883.

## Zahtevi sistema

### Funkcionalni

| Oznaka | Zahtev                                                            |
| ------ | ----------------------------------------------------------------- |
| F1     | Stalna akvizicija zvuka i odluka o govoru na približno svaku 1 s  |
| F2     | Razvrstavanje govora u `MUSKO`, `ZENSKO` ili `DETE`, inače `NIJE` |
| F3     | Periodično merenje temperature, vlažnosti, pritiska i IAQ indeksa |
| F4     | Prikaz kvaliteta vazduha LED diodama                              |
| F5     | Aktiviranje zujalice kada je IAQ > 200 duže od 30 s               |
| F6     | Slanje podataka preko MQTT-a otprilike jednom u sekundi           |
| F7     | Upis svakog merenja u SQLite bazu                                 |
| F8     | Prikaz trenutnih vrednosti i obaveštenje o alarmu                 |
| F9     | Grafikoni za izabrani interval                                    |
| F10    | Izvoz izveštaja u `.txt`, `.csv` i `.png`                         |

### Ostali

- Alarm radi autonomno, i bez aplikacije ili Wi-Fi veze.
- Ponovno povezivanje sa brokerom na svakih 10 s, bez prekida merenja.
- Zvuk sopstvene zujalice ne sme se tumačiti kao govor.
- Prag glasnoće se pri pokretanju prilagođava buci prostorije.
- Audio se ne snima i ne šalje van mikrokontrolera.

## Ograničenja i moguća proširenja

**Ograničenja**

- Klasifikacija na osnovu F0 je procena. Glasovi odraslih i dece se delimično preklapaju, a istovremeni govor ili muzika mogu dati pogrešan rezultat.
- Vreme merenja određuje sat računara, jer ESP32 ne šalje vremensku oznaku.

**Moguća proširenja**

- Fotodioda ili fotootpornik za merenje osvetljenosti.
- Ventilator za automatsko provetravanje, povezan preko tranzistora ili relejnog modula (ne direktno na GPIO pin).
