# delta-visca-ip-gateway

Firmware für die Platine *visca-esp v1.1* (ESP32, Ethernet, vier RS-232-Ports). Sie macht aus bis zu vier
Cisco/Tandberg-PrecisionHD-Kameras (TTC8-02 und ähnliche) VISCA-over-IP-Kameras, z. B. für Middle Control.
Ein MQTT-Broker oder ein Bridge-Skript ist nicht nötig.

## Aufspielen

Am einfachsten im Browser (Chrome, Edge, Firefox): <https://theeinfachfelix.github.io/delta-visca-ip-gateway/>. Adressen und
Presets bleiben bei einem Update erhalten, solange „Erase device“ nicht angekreuzt ist.

## Adressen

Jeder Port hat eine eigene IP-Adresse, UDP-Port 52381. Die Adresse von Kamera 1 wird über die serielle Konsole
(115200 Baud) gesetzt, die anderen folgen direkt darauf:

    config set visca:ip:base 192.168.178.201 -s
    restart

Der Block muss außerhalb des DHCP-Bereichs liegen. Eine andere Netzmaske als 255.255.255.0 steht in `visca:ip:mask`.
Das Board selbst bekommt zusätzlich eine Adresse per DHCP. Ohne `visca:ip:base` ist nur Kamera 1 unter dieser
DHCP-Adresse erreichbar.

LEDs je Port: grün = Kamera antwortet, gelb = Datenverkehr.

## Bauen, aufspielen, testen

ESP-IDF 6.1.1 auf Linux oder WSL:

    git submodule update --init
    tools/build.sh
    python -m esptool --port COM11 -b 460800 write-flash 0x1000 build/flash/bootloader.bin 0x8000 build/flash/partition-table.bin 0xd000 build/flash/ota_data_initial.bin 0x10000 build/flash/delta-visca-ip-gateway.bin

- `test/run.sh`: Unit-Tests ohne Hardware, auch mit zufälligen Nachrichten und Leitungsstörungen
- `test/test_device.py 192.168.178.201`: Board und Kameras über das Netzwerk, bewegt nichts
- `test/test_integration.py 192.168.178.201`: alle Funktionen auf allen Kameras gleichzeitig, mit kleinen Bewegungen und
  Rückkehr zur Ausgangsposition. `--seconds 600` hängt einen Dauertest an
- `tools/visca_sim.py`: simulierte Kamera für Tests mit Middle Control

GitHub führt bei jedem Push die Unit-Tests aus und baut die Firmware. Klappt beides, kommt der Stand von `main` auf die Seite
zum Aufspielen. Die Tests mit echten Kameras brauchen das Board im Netzwerk, sie deshalb vor dem Push auf `main` ausführen.

## Aufbau

- `components/gateway`: Protokoll und Übersetzung, unabhängig von ESP-IDF, siehe [docs/befehle.md](docs/befehle.md)
- `main/visca`: gemeinsamer UART, IP-Block, UDP-Server
- `main/dev`: Pins und Aufbau der Platine

Grundgerüst aus [visca-esp](https://git.ccmob.net/delta/software/visca-esp) (Stand b7091c0, MIT, siehe
`LICENSE.visca-esp`). MQTT, WLAN und das iota-Update sind entfernt: iota hätte diese Firmware durch das Original ersetzen
können.
