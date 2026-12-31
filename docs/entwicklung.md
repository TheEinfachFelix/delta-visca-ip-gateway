# Entwicklung

## Bauen und aufspielen

ESP-IDF 6.1.1 auf Linux oder WSL:

    git submodule update --init
    tools/build.sh
    python -m esptool --port COM11 -b 460800 write-flash 0x1000 build/flash/bootloader.bin 0x8000 build/flash/partition-table.bin 0xd000 build/flash/ota_data_initial.bin 0x10000 build/flash/delta-visca-ip-gateway.bin

## Testen

- `test/run.sh`: Unit-Tests ohne Hardware, auch mit zufälligen Nachrichten und Leitungsstörungen
- `test/test_device.py 192.168.178.201`: Board und Kameras über das Netzwerk, bewegt nichts
- `test/test_integration.py 192.168.178.201`: alle Funktionen auf allen Kameras gleichzeitig, mit kleinen Bewegungen und
  Rückkehr zur Ausgangsposition. Überschreibt Preset 127. `--seconds 600` hängt einen Dauertest an
- `tools/visca_sim.py`: simulierte Kamera für Tests mit Middle Control

## Veröffentlichen

GitHub führt bei jedem Push die Unit-Tests aus und baut die Firmware, außer wenn sich nur Markdown-Dateien geändert haben.
Klappt beides, kommt der Stand von `main` auf die Flash-Seite. Die Tests mit echten Kameras brauchen das Board im Netzwerk,
sie deshalb vor dem Push auf `main` ausführen.

## Aufbau

- `components/gateway`: Protokoll und Übersetzung, unabhängig von ESP-IDF, siehe [befehle.md](befehle.md)
- `main/visca`: gemeinsamer UART, IP-Block, UDP-Server
- `main/dev`: Pins und Aufbau der Platine

Gegenüber dem Grundgerüst visca-esp (Stand b7091c0) sind MQTT, WLAN und das iota-Update entfernt: iota hätte diese Firmware
durch das Original ersetzen können. Die alten Einstellungen `hardware:type` und `mqtt:uri` liest diese Firmware nicht, sie
lassen sich mit `config delete <name>` löschen.
