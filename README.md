# Sistem Peringatan Dini Kebocoran Gas LPG (Dapur UMKM)

Proyek UTS Internet of Things: deteksi kebocoran gas LPG berbasis **ESP32 + sensor MQ-2**, disimulasikan di Wokwi.

![Rangkaian](docs/rangkaian.png)

Simulasi Wokwi: https://wokwi.com/projects/480584491380440065

## Cara kerja inti
| DOUT MQ-2 | Status | LED hijau | LED merah | Buzzer |
|---|---|---|---|---|
| HIGH | AMAN | ON | OFF | OFF |
| LOW | BAHAYA | OFF | ON | Sirine dua nada |

Serial Monitor menampilkan status dan nilai DOUT tiap 1 detik. Wi-Fi memakai `Wokwi-GUEST`.

## Fitur tambahan
- LCD I2C 16x2: status, DOUT, jumlah alarm, katup, status Wi-Fi/MQTT
- Anti alarm palsu (status berubah hanya jika pembacaan konsisten)
- Sirine dua nada non-blocking (tanpa `delay`)
- Tombol MUTE: membungkam buzzer 30 detik (LED merah tetap ON)
- Relay katup gas fail-safe (relay hidup = katup terbuka)
- MQTT (HiveMQ publik): telemetri JSON, status retained, perintah remote
- Perintah Serial/MQTT: `mute` `unmute` `status` `riwayat` `reset` `bantuan`
- Riwayat 5 alarm terakhir
- Uji komponen dan pemanasan sensor saat boot
- Auto-reconnect Wi-Fi & MQTT (alarm lokal tidak bergantung jaringan)

## Pin
| Komponen | Pin ESP32 |
|---|---|
| MQ-2 DOUT | 27 |
| LED hijau / merah | 18 / 19 |
| Buzzer | 23 |
| Tombol MUTE | 25 (pull-up internal, ke GND) |
| Relay katup | 26 |
| LCD I2C | SDA 21, SCL 22 |

## Topik MQTT
Ganti `ID_PERANGKAT` di kode supaya unik di broker publik.
- `uts-iot/<ID>/lpg/telemetri` (JSON berkala)
- `uts-iot/<ID>/lpg/status` (online/offline, retained)
- `uts-iot/<ID>/lpg/alarm` (AMAN/BAHAYA, retained)
- `uts-iot/<ID>/lpg/perintah` (kirim perintah ke perangkat)

## Menjalankan
- **Wokwi**: buat proyek ESP32, lalu salin `alarm-gas-lpg.ino` (jadikan `sketch.ino`), `diagram.json`, dan `libraries.txt`.
- **Arduino IDE**: pasang library LiquidCrystal I2C dan PubSubClient, buka `alarm-gas-lpg.ino`.
