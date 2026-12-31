# delta-visca-ip-gateway

Steuert ältere Cisco/Tandberg-PrecisionHD-Kameras über das Netzwerk. Die Firmware für die Platine *visca-esp v1.1* (ESP32)
macht aus bis zu vier Kameras mit serieller Schnittstelle einzelne VISCA-over-IP-Kameras, z. B. für Middle Control.

**➡ [Firmware im Browser aufspielen](https://theeinfachfelix.github.io/delta-visca-ip-gateway/)**

## Was du brauchst

- eine Platine *visca-esp v1.1* mit Netzwerkkabel
- bis zu vier Cisco/Tandberg PrecisionHD 1080p 12x (TTC8-02), angeschlossen an die RS-232-Ports. Andere Modelle sind nicht
  getestet
- vier aufeinanderfolgende freie IP-Adressen außerhalb des DHCP-Bereichs
- zum Aufspielen ein USB-Kabel und Chrome, Edge oder Firefox auf einem Computer

## Einrichten

1. Platine per USB anschließen, die [Flash-Seite](https://theeinfachfelix.github.io/delta-visca-ip-gateway/) öffnen und die
   Firmware aufspielen.
2. Dort **Logs & Console** öffnen und die Zeilen einzeln eingeben, mit eigenem Namen und eigener Adresse:

       config set hal:sname PTZ-01 -s
       config set visca:ip:base 192.168.178.201 -s
       restart

   Erst nach `restart` gelten die neuen Werte.
3. Die Kameras in der Steuerung als VISCA-over-IP-Kameras eintragen, Port **52381** (UDP).

| Einstellung | Bedeutung |
|---|---|
| `hal:sname` | Name der Platine, im Netzwerk erscheint sie als `visca-PTZ-01` |
| `visca:ip:base` | Adresse von Kamera 1. Die Kameras 2 bis 4 bekommen die drei folgenden, hier .202 bis .204 |
| `visca:ip:mask` | Netzmaske, nur nötig, wenn sie nicht 255.255.255.0 ist |

`config list` zeigt alle Einstellungen, `version` die Version der Firmware.

**Update:** genauso aufspielen, aber „Erase device“ nicht ankreuzen. Dann bleiben Einstellungen und Presets erhalten.

## Was funktioniert

- Schwenken, Neigen, Zoom, Fokus und Autofokus
- Blende, Gain und automatische Belichtung
- Weißabgleich: automatisch, einmalig oder in 32 Stufen über die Farbtemperatur
- Presets, Home, Gegenlicht, Spiegeln und Flip
- Tally über die Ruf-LED der Kamera

Nicht möglich sind Tint und das Kameramenü. Während die Kamera zoomt oder ein Preset anfährt, nimmt sie bis zu drei Sekunden
lang keine Befehle an. Das Gateway holt sie danach nach.

## Wenn etwas nicht geht

Je Port zeigt eine grüne LED, dass die Kamera antwortet, eine gelbe zeigt Datenverkehr.

- **Port leuchtet nicht grün:** Kabel und Stromversorgung der Kamera prüfen.
- **Nur Kamera 1 ist erreichbar:** `visca:ip:base` ist nicht gesetzt. Kamera 1 liegt dann auf der DHCP-Adresse der Platine.
- **Kein USB-Anschluss im Browser:** Meist fehlt der Treiber für den USB-Baustein, oder ein anderes Programm benutzt den
  Anschluss.

## Mehr

- [Entwicklung](docs/entwicklung.md): bauen, testen, Aufbau des Codes
- [Befehle](docs/befehle.md): Übersetzung der VISCA-Befehle und Messungen an der Kamera

Basiert auf [visca-esp](https://git.ccmob.net/delta/software/visca-esp) (MIT, siehe [LICENSE.visca-esp](LICENSE.visca-esp)).
