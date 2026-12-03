# HEX▲STRAIN — bębny i bas

Instrument w przeglądarce (Web Audio API) do budowania ciężkich bębnów i basu, z trzema trybami produkcji:

- **CRIM3S** — DIY, groovebox, lo-fi, twardy clipping, pogłos typu Eventide Space
- **Crystal Castles** — I/II (MPC, kostka DS-1) oraz III (taśma, jedno podejście)
- **Lady Gaga** — The Fame (metoda RedOne/Orton z „Just Dance”) oraz Chromatica (SSL na masterze, Alesis 3630)

Działa na telefonie i komputerze. Otwórz `index.html` albo stronę GitHub Pages tego repozytorium.

## Co jest w środku
- Stopa z warstw (sub, punch, klik, druga cienka stopa) i model obwodu 808 (bridged-T jako filtr rezonansowy)
- Werbel 808 (dwa rezonatory), klaps, hi-hat 808 (6 oscylatorów prostokątnych)
- Cztery silniki basu (limit do C4):
  - **Uniwersalny** — czysty sub (sinus / obwód 808), środek (filtr 24 dB, lampa, dryf), góra
  - **CRIM3S: groovebox** — piła + kwadrat z modulacją kołową, filtr 24 dB, fuzz, lo-fi, szum ataku
  - **Crystal Castles: SID + kostka** — impuls z PWM, krok 8-bit, filtr 12 dB, DS-1, skok oktawy 1/32
  - **Lady Gaga: studio pop** — dwie piły + sinusowy sub, filtr śledzący wysokość, lampa, kontrolowany dół
- Tor każdego kanału: przester, clip, EQ, wysyłki (NY, pogłos, delay); szyny bębnów i basu; master
- Emulacje maszyn: MPC60 (12 bit, 40 kHz), SP-1200 (12 bit, 26 kHz), taśma
- Własne sample (WAV/MP3), wykrywanie wysokości 808
- Analizator na żywo porównujący widmo z pomiarami utworów (AcousticBrainz)
- Tryb oszczędny 32 kHz na telefony
- Tryb uproszczony: suwaki schowane, otwierane dotknięciem
- Własne progresje akordów (nazwy akordów lub stopnie, paleta akordów, zapis na liście)
- 20 rytmów basu i generator wariacji

## Narzędzia analizy (`narzedzia/`)
Renderowanie offline w Chrome (Playwright) i pomiar widma tą samą metodą co AcousticBrainz (27 pasm Bark, ramki 2048).
```
python narzedzia/make_harness.py
python narzedzia/perf.py "$(pwd)/narzedzia/harness.html"   # obciążenie silnika
```
`refgroups.json` i `analyze.py` zawierają pomiary referencyjne utworów.

## Uwaga o źródłach
Ustawienia trybów to rekonstrukcje oparte na wywiadach i raportach z miksów (Sound On Sound, Mix, Equipboard), a nie oryginalne presety. Szczegóły i źródła są w zakładkach „Analiza” i „Jak to robić”.
