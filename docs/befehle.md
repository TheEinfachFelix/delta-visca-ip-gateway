# Befehle: Middle Control → Cisco/Tandberg PrecisionHD 1080p 12x

Quellen: Mitschnitt `mitschnitt-middle-control.jsonl` (Middle Control unter Windows, 343 Befehle)
und Cisco-Handbuch D14640.17. Mit einer echten Kamera ist noch nichts davon getestet.
Adressbyte `81` und Ende `ff` sind weggelassen.

## Transport

- UDP 52381, Sony-Header mit 8 Byte: Typ (2), Länge (2), Sequenznummer (4), Big Endian.
- Beim Verbinden kommt `0200` mit Payload `01` (RESET), Antwort `0201` mit `01`.
- Antworten gehen an Quell-IP und Quell-Port. Der Quell-Port ist nicht immer 52381.
- Die Antwort trägt die Sequenznummer des Befehls.
- Middle Control wartet jede Antwort ab. Spitze im Mitschnitt: 26 Befehle pro Sekunde.
- Die Kamera sendet kein ACK. Das Gateway sendet `90 41 ff`, danach `90 51 ff`.

## Unverändert durchreichen

| Funktion | Befehl | Beobachtet |
|---|---|---|
| Pan/Tilt | `01 06 01 VV WW xx yy` | Tempo 01–0e, Kamera nimmt ein Nibble (max. 0f) |
| Pan/Tilt Reset | `01 06 05` | |
| Zoom | `01 04 07 00/2p/3p` | p = 1–4 |
| Fokus nah/fern | `01 04 08 00/2p/3p` | nur `21` und `00` gesehen |
| Autofokus an/aus | `01 04 38 02/03` | |
| Belichtung auto/manuell | `01 04 39 00/03` | |
| Weißabgleich auto | `01 04 35 00` | |
| Gegenlicht, Spiegeln, Flip | `01 04 33/61/66 02/03` | |
| Power | `01 04 00 02/03` | |

## Umrechnen oder ersetzen

| Funktion | Middle Control sendet | Gateway macht |
|---|---|---|
| Blende | `01 04 4b`, Wert 05–19 (hex) | linear auf 4112–4146 (gemessen, siehe unten) |
| Gain | `01 04 4c`, Wert 01–0d (hex) | linear auf 15–36 dB (gemessen, siehe unten) |
| Fokus direkt | `01 04 48`, Wert 0000–c000 | auf 4096–4672, Richtung an der Kamera prüfen |
| Weißabgleich manuell | `01 04 35 05` | `01 04 35 06`, hält die aktuelle Farbe fest |
| Einmal-Weißabgleich | `01 04 35 03`, `01 04 10 05` | Automatik, bis sie sich 2,5 s nicht ändert (max. 20 s), dann festhalten |
| Farbtemperatur | `01 04 20 0p 0q`, bei anderen Kameras 00–37 (hex) für 2500–8000 K | dieselben 32 Stufen, hoher Wert = warm. Änderung um 1 = eine Stufe |
| Weißabgleich-Regler (Rot) | `01 04 43`, Wert 00–ff (hex), Schritte `01 04 03` | 32 Stufen, 0 (warm) bis 31 (kalt). Änderung um 1 = ein Klick = eine Stufe |
| Home | `01 06 04` | `01 06 05` |
| Preset abrufen | `01 04 3f 02 0p` | gespeicherte Position mit `01 06 20` (PTZF) anfahren |
| Preset speichern | nicht im Mitschnitt, bei Sony `01 04 3f 01 0p` | Position abfragen und im ESP ablegen |
| Tally rot | `01 7e 01 0a 00 0p` (nur `03` = aus gesehen) | Call-LED `01 33 01 01/00` |
| IR-Empfang | `01 06 08 02/03` | `01 06 09 02/03`, siehe unten |
| Einmal-Autofokus | `01 04 18 01` | Autofokus kurz an, dann manuell |

**IR niemals durchreichen:** `01 06 08 02` schaltet bei Cisco die IR-*Ausgabe* ein. Die Kamera
schickt dann Tastencodes ungefragt über die serielle Leitung.

## Abfragen

- Zur Kamera: WB-Tabelle `04 75` (für Rot `04 43` und Farbtemperatur `04 20`), Power `04 00`, AE `04 39`, WB `04 35`, Fokusmodus `04 38`, Fokus `04 48`,
  Zoom `04 47`, Position `06 12`, Gegenlicht `04 33`, Spiegeln `04 61`, Flip `04 66`.
- Rückwärts umrechnen: Fokus `04 48` und WB `04 35` (06 → 05).
- Aus dem Speicher des Gateways: Blende `04 4b`, Gain `04 4c`, IR `06 08`. Dafür hat die
  Kamera keine passende Abfrage. Nach dem Einschalten ist der Wert unbekannt, bis er gesetzt wird.
- Tally `7e 01 0a`: Zustand der Call-LED `01 33 01`.
- Alles andere: `90 60 02 ff`. Middle Control graut die Funktion dann aus.

## Nicht unterstützt

Tint (Blauanteil `04 44`, `04 04`; die Kamera hat dafür nichts. Middle Control sendet dann auch kein Rot
mehr, fragt aber stattdessen die Farbtemperatur ab), Menü (`01 06 06 ..`) und `01 7e 01 02 00 01`: ablehnen.

## Zuverlässigkeit

- Alle wartenden Nachrichten kommen in eine Warteschlange je Kamera. Von mehreren Tempo- oder Reglerbefehlen derselben Art
  wird nur der letzte ausgeführt, beantwortet werden alle. Ein Stopp geht so auch bei schnellen Eingaben nicht verloren.
- Beantwortet die Kamera einen Befehl nicht, wird er einmal wiederholt, eine Abfrage mit dem letzten Wert beantwortet. Nach drei Fehlversuchen gilt sie als getrennt, das
  Gateway schweigt dann und sucht sie weiter.
- Hängt das Gateway, startet ein Watchdog das Board nach 15 s neu. Ein Neustart dauert rund 4 s.

## Lücken

- Der Simulator hat jeden Weißabgleich-Modus angenommen, die echte Kamera kennt nur 00 und 06.
- Der Zoom- und Fokus-Tempobereich ist im Handbuch unklar („a (low) to b (high)“).

## Messungen an einer echten Kamera (30.12.2026, Port 4)

- Abfragen dauern über das Gateway rund 23 ms (9600 Baud), Fahren und Stopp rund 35 ms.
- Während einer Direktfahrt von Zoom, Home oder Preset beantwortet die Kamera **nichts**. Die Fertigmeldung kommt am
  Ziel, nach 1,6 bis 3,1 s. Jede Nachricht währenddessen verlängert die Taubheit. Das Gateway sendet deshalb so lange
  nichts, beantwortet Abfragen aus dem Gedächtnis und holt Befehle danach nach (von jeder Art nur den letzten).
- Eine Direktfahrt von Pan/Tilt wird nach rund 0,4 s bestätigt, noch vor dem Ziel. Danach greift ein Stopp sofort.
- **Blende**: Der Bereich ist 4096 (zu) bis 4146 (offen). Das Handbuch nennt nur 0–50, ohne den Versatz von 4096; kleinere
  Werte schließen die Blende ganz. Bis etwa 4114 ist das Bild schwarz, das Gateway nutzt deshalb 4112–4146.
  Der erste Blendenbefehl nach dem Einschalten dauert einige Sekunden, spätere 0,2 bis über 0,3 s.
- Die **Automatik bewegt die Blende nie**. Beim Wechsel auf Automatik öffnet das Gateway sie deshalb zuerst.
- **Gain** geht bis 36, nicht bis 21 wie im Handbuch: 36 ist so hell wie die Automatik, darüber und unter 15 ändert sich
  nichts mehr.
- Blende und Gain nimmt die Kamera nur bei manueller Belichtung an, Gegenlicht nur bei automatischer (sonst `60 41`).
- Position: rechts und hoch zählen aufwärts, Tele vergrößert den Zoomwert.
- `Power_Off`/`Power_On` schalten nicht aus, sie setzen nur Zoom- und Fokusmotor zurück (Handbuch).
- Im Bild geprüft: Blende, Gain, Zoom, Fokus nah/fern/direkt, One-Push-Autofokus. Gegenlicht wird angenommen, änderte an der
  Testszene aber nichts Sichtbares. Fokus-Direktfahrten belegen die Kamera bis zu 1,3 s.
- **Weißabgleich** (Software S01718-4.0): Die Kamera hat 32 Stufen, 0 (warm) bis 31 (kalt). `04 75` nimmt die halbe Nummer
  an und meldet die ganze, direkt setzen lassen sich also nur gerade Stufen (und 31 mit dem Wert 16). Ungerade erreicht das
  Gateway über die Automatik: Sie wandert in festem Takt etwa zwei Stufen pro Sekunde, `04 35 06` hält sie an. Das passiert
  erst, wenn der Regler 150 ms ruht, dauert meist unter 0,7 s und wird geprüft und nötigenfalls wiederholt.
- **Farbtemperatur in Middle Control:** Es setzt laufend Modus `04 35 20` und zählt bei schnellen Klicks von seinem eigenen
  Wert weiter, den gelesenen übernimmt es erst nach einer Pause. Das Gateway meldet deshalb den gesetzten Modus zurück und
  wertet eine Änderung um 1 als Klick, wenn die Befehle mindestens 80 ms auseinander ankamen, sonst als Ziehen.
- Kurz nach dem Wechsel von Automatik auf manuell kann die Kamera eine gesetzte Stufe wieder verwerfen. Das Gateway liest
  jede gesetzte Stufe deshalb zurück und wiederholt sie nötigenfalls.
- **Flip** beantwortet die Kamera erst nach mehr als 0,6 s.
- **Gamma** (`04 51`, `04 52`, nicht eingebaut): gerade Nummern sehen aus wie die Automatik, ungerade hellen die Schatten auf.
- Tally: Die Kamera meldet die Call-LED nach `01 33 01 01/00` als an/aus. Ob man sie gut sieht, ist nicht geprüft.
