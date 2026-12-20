/*
 * UTS Internet of Things - Sistem Peringatan Dini Kebocoran Gas LPG (Dapur UMKM)
 * ESP32 + sensor MQ-2 | Simulasi Wokwi
 *
 * INTI :
 *   DOUT = HIGH -> AMAN   : LED hijau ON,  LED merah OFF, buzzer OFF
 *   DOUT = LOW  -> BAHAYA : LED hijau OFF, LED merah ON,  buzzer berbunyi
 *   Serial Monitor menampilkan status + nilai DOUT setiap 1 detik
 *   Wi-Fi Wokwi-GUEST, status koneksi + IP tampil di Serial Monitor
 *
 * TAMBAHAN :
 *   1.  LCD I2C 16x2          : status, DOUT, jumlah alarm, katup, Wi-Fi/MQTT
 *   2.  Anti alarm palsu      : status berubah hanya jika pembacaan konsisten
 *   3.  Sirine dua nada       : non-blocking (tanpa delay)
 *   4.  Tombol MUTE           : membungkam buzzer 30 detik (LED merah tetap ON)
 *   5.  Relay katup gas       : fail-safe (relay hidup = katup terbuka), LED katup di NO/COM
 *   6.  MQTT (cloud/IoT)      : telemetri JSON + status retained + perintah remote
 *   7.  Perintah Serial/MQTT  : mute | unmute | status | riwayat | reset | bantuan
 *   8.  Riwayat 5 alarm terakhir (waktu mulai + durasi)
 *   9.  Uji komponen saat boot + pemanasan sensor
 *   10. Auto-reconnect Wi-Fi & MQTT (alarm lokal tidak bergantung jaringan)
 */

#include <WiFi.h>
#include <Wire.h>
#include <string.h>
#include <strings.h>
#include <LiquidCrystal_I2C.h>
#include <PubSubClient.h>

// ===================== PIN (sesuai lampiran soal) =====================
#define PIN_MQ_DOUT    27   // MQ-2 DOUT  (LOW = gas melewati ambang)
#define PIN_LED_HIJAU  18   // LED hijau lewat resistor 220 ohm
#define PIN_LED_MERAH  19   // LED merah lewat resistor 220 ohm
#define PIN_BUZZER     23   // Buzzer (+)

// ===================== PIN TAMBAHAN =====================
#define PIN_TOMBOL     25   // Tombol MUTE (ke GND, pull-up internal)
#define PIN_RELAY      26   // Relay katup gas
#define PIN_SDA        21   // LCD I2C
#define PIN_SCL        22   // LCD I2C

// ===================== KONFIGURASI =====================
const char* WIFI_SSID    = "Wokwi-GUEST";
const char* WIFI_PASS    = "";
const int   WIFI_CHANNEL = 6;

const char*    MQTT_HOST    = "broker.hivemq.com";   // broker publik gratis
const uint16_t MQTT_PORT    = 1883;
const char*    ID_PERANGKAT = "sabiq-if24b";         // ubah agar unik di broker publik

// true  = relay aktif saat IN = HIGH (default modul relay Wokwi)
// false = jika lampu modul relay terbalik, ganti ke false
const bool RELAY_AKTIF_HIGH = true;

const int BUZZER_CH = 0;                          // channel LEDC (core ESP32 versi 2.x)

const unsigned long INTERVAL_SAMPLING  = 100;     // baca DOUT tiap 100 ms
const unsigned long INTERVAL_SERIAL    = 1000;    // cetak Serial tiap 1 detik (soal)
const unsigned long INTERVAL_LCD       = 500;
const unsigned long INTERVAL_MQTT      = 5000;    // telemetri berkala
const unsigned long INTERVAL_RECONNECT = 10000;   // coba sambung ulang MQTT
const unsigned long INTERVAL_WIFI_ULANG = 30000;  // coba sambung ulang Wi-Fi
const unsigned long LAMA_MUTE_MS       = 30000;   // lama buzzer dibungkam
const unsigned long JEDA_BUKA_KATUP_MS = 5000;    // katup dibuka lagi setelah AMAN stabil
const int KONFIRMASI_BAHAYA = 2;                  // 2 x 100 ms -> alarm cepat
const int KONFIRMASI_AMAN   = 5;                  // 5 x 100 ms -> pulih lebih hati-hati
const int WARMUP_DETIK      = 5;                  // MQ-2 asli butuh 20-30 detik
const int JUMLAH_RIWAYAT    = 5;

// ===================== VARIABEL GLOBAL =====================
enum Status { AMAN = 0, BAHAYA = 1 };
const char* NAMA_STATUS[2] = {"AMAN", "BAHAYA"};

struct CatatanAlarm {
  unsigned long mulaiDetik;    // uptime saat alarm mulai
  unsigned long durasiDetik;   // lama alarm
};

Status        statusSaatIni = AMAN;
int           doutTerakhir  = HIGH;
int           hitungBeda    = 0;

unsigned long jumlahAlarm              = 0;
unsigned long waktuMulaiAlarm          = 0;
unsigned long durasiAlarmTerakhirDetik = 0;

CatatanAlarm  riwayat[JUMLAH_RIWAYAT];
int           jumlahRiwayat = 0;
int           idxRiwayat    = 0;

bool          muteAktif  = false;
unsigned long muteSampai = 0;

bool          katupTerbuka = false;
unsigned long waktuAman    = 0;

bool sirineAktif  = false;
int  nadaTerakhir = -1;

unsigned long tSampling = 0, tSerial = 0, tLcd = 0, tMqtt = 0, tCobaMqtt = 0, tWifi = 0;

char topikTelemetri[64];
char topikStatus[64];
char topikAlarm[64];
char topikPerintah[64];
char clientId[48];

LiquidCrystal_I2C lcd(0x27, 16, 2);
WiFiClient netClient;
PubSubClient mqtt(netClient);

// ===================== FUNGSI BANTU =====================

// Cetak teks ke satu baris LCD dan hapus sisa karakter lama
void lcdBaris(uint8_t baris, const char* teks) {
  char buf[17];
  snprintf(buf, sizeof(buf), "%-16s", teks);
  lcd.setCursor(0, baris);
  lcd.print(buf);
}

bool wifiOk() {
  return WiFi.status() == WL_CONNECTED;
}

unsigned long sisaMuteDetik() {
  if (!muteAktif) return 0;
  long sisa = (long)(muteSampai - millis());
  return (sisa > 0) ? (unsigned long)(sisa + 999) / 1000 : 0;
}

// Buzzer lewat LEDC yang di-attach SEKALI di setup().
// Sengaja tidak memakai tone()/noTone()/pinMode() berulang: attach-detach
// peripheral LEDC setiap alarm berganti memicu "CORRUPT HEAP" saat noTone().
void buzzerInit() {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcAttach(PIN_BUZZER, 2000, 8);
#else
  ledcSetup(BUZZER_CH, 2000, 8);
  ledcAttachPin(PIN_BUZZER, BUZZER_CH);
#endif
}

// frekuensi 0 = buzzer diam
void buzzerNada(unsigned int frekuensi) {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcWriteTone(PIN_BUZZER, frekuensi);
#else
  ledcWriteTone(BUZZER_CH, frekuensi);
#endif
}

// AMAN: hijau ON, merah OFF | BAHAYA: hijau OFF, merah ON
void setLampu(Status s) {
  digitalWrite(PIN_LED_HIJAU, (s == AMAN)   ? HIGH : LOW);
  digitalWrite(PIN_LED_MERAH, (s == BAHAYA) ? HIGH : LOW);
}

// energize = true -> relay dialiri arus -> katup gas TERBUKA (fail-safe)
void setRelay(bool energize) {
  digitalWrite(PIN_RELAY, (energize == RELAY_AKTIF_HIGH) ? HIGH : LOW);
}

// ===================== OUTPUT SERIAL & MQTT =====================

void cetakStatus() {
  Serial.printf("Status: %s | DOUT = %d | Katup: %s | WiFi: %s | MQTT: %s | Alarm: %lu x",
                NAMA_STATUS[statusSaatIni], doutTerakhir,
                katupTerbuka ? "TERBUKA" : "TERTUTUP",
                wifiOk() ? "OK" : "PUTUS",
                mqtt.connected() ? "OK" : "OFF",
                jumlahAlarm);
  if (muteAktif) Serial.printf(" | MUTE %lu dtk", sisaMuteDetik());
  Serial.println();
}

void cetakRiwayat() {
  Serial.println("--- RIWAYAT ALARM ---");
  if (statusSaatIni == BAHAYA) {
    Serial.printf("* SEDANG BERLANGSUNG: mulai uptime %lu dtk, sudah %lu dtk\n",
                  waktuMulaiAlarm / 1000, (millis() - waktuMulaiAlarm) / 1000);
  }
  if (jumlahRiwayat == 0) {
    Serial.println("(belum ada alarm yang selesai)");
  }
  for (int i = 0; i < jumlahRiwayat; i++) {
    int idx = (idxRiwayat - 1 - i + JUMLAH_RIWAYAT) % JUMLAH_RIWAYAT;   // terbaru dulu
    Serial.printf("%d. mulai uptime %lu dtk | durasi %lu dtk\n",
                  i + 1, riwayat[idx].mulaiDetik, riwayat[idx].durasiDetik);
  }
  Serial.printf("Total alarm: %lu x\n", jumlahAlarm);
  Serial.println("---------------------");
}

void kirimTelemetri() {
  if (!mqtt.connected()) return;

  unsigned long durasi = (statusSaatIni == BAHAYA)
                           ? (millis() - waktuMulaiAlarm) / 1000
                           : durasiAlarmTerakhirDetik;
  char payload[320];
  snprintf(payload, sizeof(payload),
           "{\"device\":\"%s\",\"status\":\"%s\",\"dout\":%d,\"katup\":\"%s\",\"mute\":%s,"
           "\"alarm_total\":%lu,\"durasi_alarm_s\":%lu,\"uptime_s\":%lu,\"rssi\":%d}",
           ID_PERANGKAT, NAMA_STATUS[statusSaatIni], doutTerakhir,
           katupTerbuka ? "TERBUKA" : "TERTUTUP", muteAktif ? "true" : "false",
           jumlahAlarm, durasi, millis() / 1000, WiFi.RSSI());
  mqtt.publish(topikTelemetri, payload);
}

// Status AMAN/BAHAYA sebagai pesan retained: pelanggan baru langsung tahu kondisi terakhir
void kirimStatusAlarm() {
  if (!mqtt.connected()) return;
  mqtt.publish(topikAlarm, NAMA_STATUS[statusSaatIni], true);
}

// ===================== LOGIKA STATUS =====================

void simpanRiwayat(unsigned long mulaiMs, unsigned long durasiDetik) {
  riwayat[idxRiwayat].mulaiDetik  = mulaiMs / 1000;
  riwayat[idxRiwayat].durasiDetik = durasiDetik;
  idxRiwayat = (idxRiwayat + 1) % JUMLAH_RIWAYAT;
  if (jumlahRiwayat < JUMLAH_RIWAYAT) jumlahRiwayat++;
}

void ubahStatus(Status baru) {
  Status lama = statusSaatIni;
  statusSaatIni = baru;
  unsigned long now = millis();

  if (baru == BAHAYA) {
    jumlahAlarm++;
    waktuMulaiAlarm = now;
  } else {
    if (lama == BAHAYA) {
      durasiAlarmTerakhirDetik = (now - waktuMulaiAlarm) / 1000;
      simpanRiwayat(waktuMulaiAlarm, durasiAlarmTerakhirDetik);
    }
    waktuAman = now;
  }
  muteAktif = false;          // alarm baru / pulih -> mute dibatalkan
  setLampu(baru);

  Serial.printf(">>> PERUBAHAN STATUS: %s -> %s\n", NAMA_STATUS[lama], NAMA_STATUS[baru]);
  kirimStatusAlarm();
  kirimTelemetri();           // kirim segera saat status berubah
}

// Baca DOUT; ubah status hanya jika pembacaan konsisten (anti alarm palsu)
void bacaSensor() {
  doutTerakhir = digitalRead(PIN_MQ_DOUT);
  Status baca = (doutTerakhir == LOW) ? BAHAYA : AMAN;

  if (baca == statusSaatIni) {
    hitungBeda = 0;
    return;
  }
  hitungBeda++;
  int perlu = (baca == BAHAYA) ? KONFIRMASI_BAHAYA : KONFIRMASI_AMAN;
  if (hitungBeda >= perlu) {
    hitungBeda = 0;
    ubahStatus(baca);
  }
}

// ===================== AKTUATOR =====================

// Sirine dua nada non-blocking; hanya saat BAHAYA dan tidak di-mute
void updateBuzzer() {
  bool harusBunyi = (statusSaatIni == BAHAYA) && !muteAktif;

  if (harusBunyi) {
    int langkah = (millis() / 300) % 2;
    if (!sirineAktif || langkah != nadaTerakhir) {
      buzzerNada(langkah ? 2600 : 1800);
      sirineAktif  = true;
      nadaTerakhir = langkah;
    }
  } else if (sirineAktif) {
    buzzerNada(0);
    sirineAktif  = false;
    nadaTerakhir = -1;
  }
}

// Katup gas fail-safe: tertutup saat BAHAYA, dibuka lagi setelah AMAN stabil
void updateKatup() {
  bool mauBuka = (statusSaatIni == AMAN) && (millis() - waktuAman >= JEDA_BUKA_KATUP_MS);
  if (mauBuka != katupTerbuka) {
    katupTerbuka = mauBuka;
    setRelay(katupTerbuka);
    Serial.printf("Katup gas: %s\n", katupTerbuka ? "TERBUKA" : "TERTUTUP (otomatis)");
    kirimTelemetri();
  }
}

// ===================== MUTE & PERINTAH =====================

void aktifkanMute() {
  if (statusSaatIni != BAHAYA) {
    Serial.println("MUTE diabaikan: tidak ada alarm aktif");
    return;
  }
  muteAktif  = true;
  muteSampai = millis() + LAMA_MUTE_MS;
  Serial.printf("Buzzer di-MUTE %lu detik (LED merah tetap ON, status tetap BAHAYA)\n",
                LAMA_MUTE_MS / 1000);
  kirimTelemetri();
}

void batalkanMute() {
  if (!muteAktif) {
    Serial.println("UNMUTE diabaikan: buzzer tidak sedang di-mute");
    return;
  }
  muteAktif = false;
  Serial.println("UNMUTE -> buzzer berbunyi kembali");
  kirimTelemetri();
}

void cekMuteBerakhir() {
  if (muteAktif && (long)(millis() - muteSampai) >= 0) {
    muteAktif = false;
    Serial.println("MUTE berakhir -> buzzer berbunyi kembali");
    kirimTelemetri();
  }
}

void cekTombol() {
  static bool terakhir = HIGH;
  static unsigned long tUbah = 0;

  bool sekarang = digitalRead(PIN_TOMBOL);
  if (sekarang != terakhir && millis() - tUbah > 50) {   // debounce 50 ms
    tUbah    = millis();
    terakhir = sekarang;
    if (sekarang == LOW) {
      Serial.println("[TOMBOL] MUTE ditekan");
      aktifkanMute();
    }
  }
}

void resetStatistik() {
  if (statusSaatIni == BAHAYA) {
    Serial.println("RESET ditolak: alarm sedang aktif");
    return;
  }
  jumlahAlarm = 0;
  durasiAlarmTerakhirDetik = 0;
  jumlahRiwayat = 0;
  idxRiwayat = 0;
  Serial.println("Statistik alarm & riwayat direset");
  kirimTelemetri();
}

void prosesPerintah(const char* perintah) {
  if (strcasecmp(perintah, "mute") == 0) {
    aktifkanMute();
  } else if (strcasecmp(perintah, "unmute") == 0) {
    batalkanMute();
  } else if (strcasecmp(perintah, "status") == 0) {
    cetakStatus();
    kirimTelemetri();
  } else if (strcasecmp(perintah, "riwayat") == 0) {
    cetakRiwayat();
  } else if (strcasecmp(perintah, "reset") == 0) {
    resetStatistik();
  } else if (strcasecmp(perintah, "bantuan") == 0) {
    Serial.println("Perintah: mute | unmute | status | riwayat | reset | bantuan");
  } else {
    Serial.println("Perintah tidak dikenal. Ketik 'bantuan'.");
  }
}

void bacaSerial() {
  static char buf[16];
  static uint8_t n = 0;
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n' || c == '\r') {
      if (n > 0) {
        buf[n] = '\0';
        prosesPerintah(buf);
        n = 0;
      }
    } else if (c == ' ') {
      continue;                              // abaikan spasi
    } else if (n < sizeof(buf) - 1) {
      buf[n++] = c;
    }
  }
}

// ===================== JARINGAN =====================

void onMqttPesan(char* topic, byte* payload, unsigned int len) {
  char buf[16];
  unsigned int n = (len < sizeof(buf) - 1) ? len : (unsigned int)(sizeof(buf) - 1);
  memcpy(buf, payload, n);
  buf[n] = '\0';
  Serial.printf("[MQTT] Perintah diterima: %s\n", buf);
  prosesPerintah(buf);
}

bool connectMqtt() {
  if (!wifiOk()) return false;

  Serial.print("[MQTT] Menghubungkan ke ");
  Serial.print(MQTT_HOST);
  Serial.print(" ... ");

  // Last Will: jika perangkat mati mendadak, broker menandai "offline"
  bool ok = mqtt.connect(clientId, topikStatus, 0, true, "offline");
  if (ok) {
    mqtt.publish(topikStatus, "online", true);
    mqtt.subscribe(topikPerintah);
    Serial.println("TERHUBUNG");
    kirimStatusAlarm();
    kirimTelemetri();
  } else {
    Serial.printf("GAGAL (rc=%d), alarm lokal tetap berjalan\n", mqtt.state());
  }
  return ok;
}

void connectWiFi() {
  Serial.print("Menghubungkan ke Wi-Fi ");
  Serial.print(WIFI_SSID);
  lcdBaris(0, "Menghubungkan...");
  lcdBaris(1, "Wi-Fi");

  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS, WIFI_CHANNEL);

  unsigned long mulai = millis();
  while (!wifiOk() && millis() - mulai < 15000) {
    delay(500);
    Serial.print(".");
  }
  Serial.println();

  if (wifiOk()) {
    Serial.println("Status Wi-Fi : TERHUBUNG");
    Serial.print("Alamat IP    : ");
    Serial.println(WiFi.localIP());
    lcdBaris(0, "Wi-Fi TERHUBUNG");
    lcdBaris(1, WiFi.localIP().toString().c_str());
  } else {
    Serial.println("Status Wi-Fi : GAGAL TERHUBUNG (sistem tetap berjalan)");
    lcdBaris(0, "Wi-Fi GAGAL");
    lcdBaris(1, "Sistem tetap jalan");
  }
  delay(1500);
}

// Pantau perubahan Wi-Fi saat runtime + sambung ulang berkala
void cekWifi() {
  static bool awal = true;
  static bool sebelumnya = false;
  bool kini = wifiOk();

  if (awal) {
    awal = false;
    sebelumnya = kini;
    return;
  }

  if (kini != sebelumnya) {
    sebelumnya = kini;
    if (kini) {
      Serial.print("[WiFi] Tersambung kembali, IP: ");
      Serial.println(WiFi.localIP());
      tCobaMqtt = millis() - INTERVAL_RECONNECT;   // langsung coba MQTT lagi
    } else {
      Serial.println("[WiFi] Terputus, alarm lokal tetap berjalan");
    }
  }

  if (!kini && millis() - tWifi >= INTERVAL_WIFI_ULANG) {
    tWifi = millis();
    WiFi.reconnect();
  }
}

// ===================== TAMPILAN LCD =====================

void tampilLCD() {
  char b[32];

  if (statusSaatIni == AMAN) {
    lcdBaris(0, "STATUS: AMAN");
  } else {
    lcdBaris(0, ((millis() / 500) % 2) ? ">> BAHAYA <<" : "!! BAHAYA !!");
  }

  if (muteAktif) {
    snprintf(b, sizeof(b), "Buzzer MUTE %2lus", sisaMuteDetik());
  } else {
    switch ((millis() / 2000) % 3) {
      case 0:
        snprintf(b, sizeof(b), "DOUT:%d Alarm:%lu", doutTerakhir, jumlahAlarm);
        break;
      case 1:
        snprintf(b, sizeof(b), "Katup:%s", katupTerbuka ? "TERBUKA" : "TERTUTUP");
        break;
      default:
        snprintf(b, sizeof(b), "WiFi:%s MQTT:%s", wifiOk() ? "OK" : "--", mqtt.connected() ? "OK" : "--");
        break;
    }
  }
  lcdBaris(1, b);
}

// ===================== STARTUP =====================

// Uji cepat LED & buzzer (katup TIDAK disentuh, tetap tertutup)
void ujiKomponen() {
  lcdBaris(0, "Uji komponen...");
  lcdBaris(1, "LED + buzzer");
  digitalWrite(PIN_LED_HIJAU, HIGH);
  delay(250);
  digitalWrite(PIN_LED_HIJAU, LOW);
  digitalWrite(PIN_LED_MERAH, HIGH);
  buzzerNada(2000);
  delay(250);
  buzzerNada(0);
  digitalWrite(PIN_LED_MERAH, LOW);
}

void pemanasanSensor() {
  Serial.printf("Pemanasan sensor MQ-2 %d detik...\n", WARMUP_DETIK);
  for (int i = WARMUP_DETIK; i > 0; i--) {
    char b[20];
    snprintf(b, sizeof(b), "Pemanasan %2d dtk", i);
    lcdBaris(0, "Sensor MQ-2");
    lcdBaris(1, b);
    delay(1000);
  }
}

void setup() {
  Serial.begin(115200);

  pinMode(PIN_MQ_DOUT, INPUT);
  pinMode(PIN_LED_HIJAU, OUTPUT);
  pinMode(PIN_LED_MERAH, OUTPUT);
  pinMode(PIN_TOMBOL, INPUT_PULLUP);
  pinMode(PIN_RELAY, OUTPUT);

  digitalWrite(PIN_LED_HIJAU, LOW);
  digitalWrite(PIN_LED_MERAH, LOW);
  buzzerInit();               // buzzer: LEDC di-attach sekali, awalnya diam
  buzzerNada(0);
  setRelay(false);            // fail-safe: katup tertutup sampai sistem yakin AMAN

  Wire.begin(PIN_SDA, PIN_SCL);
  lcd.init();
  lcd.backlight();
  lcdBaris(0, "Alarm Gas LPG");
  lcdBaris(1, "ESP32 + MQ-2");

  Serial.println("=== SISTEM PERINGATAN DINI GAS LPG ===");
  delay(1200);
  ujiKomponen();

  snprintf(topikTelemetri, sizeof(topikTelemetri), "uts-iot/%s/lpg/telemetri", ID_PERANGKAT);
  snprintf(topikStatus,    sizeof(topikStatus),    "uts-iot/%s/lpg/status",    ID_PERANGKAT);
  snprintf(topikAlarm,     sizeof(topikAlarm),     "uts-iot/%s/lpg/alarm",     ID_PERANGKAT);
  snprintf(topikPerintah,  sizeof(topikPerintah),  "uts-iot/%s/lpg/perintah",  ID_PERANGKAT);
  snprintf(clientId,       sizeof(clientId),       "esp32-%s",                 ID_PERANGKAT);

  mqtt.setServer(MQTT_HOST, MQTT_PORT);
  mqtt.setCallback(onMqttPesan);
  mqtt.setBufferSize(448);
  mqtt.setKeepAlive(30);
  mqtt.setSocketTimeout(2);   // batasi blocking saat broker tidak terjangkau

  connectWiFi();
  if (wifiOk()) connectMqtt();

  pemanasanSensor();

  // Status awal langsung dari DOUT
  doutTerakhir = digitalRead(PIN_MQ_DOUT);
  if (doutTerakhir == LOW) {
    ubahStatus(BAHAYA);
  } else {
    setLampu(AMAN);
    waktuAman = millis();
    kirimStatusAlarm();
  }

  Serial.println("Sistem siap. Ketik 'bantuan' di Serial Monitor untuk daftar perintah.");
  Serial.println("----------------------------------------");
  tCobaMqtt = millis();
  tWifi = millis();
}

// ===================== LOOP =====================

void loop() {
  unsigned long now = millis();

  if (now - tSampling >= INTERVAL_SAMPLING) {
    tSampling = now;
    bacaSensor();
  }

  cekTombol();
  bacaSerial();
  cekMuteBerakhir();
  updateKatup();
  updateBuzzer();
  cekWifi();

  // Jaringan: alarm lokal tidak bergantung pada Wi-Fi/MQTT
  if (wifiOk()) {
    if (mqtt.connected()) {
      mqtt.loop();
      if (now - tMqtt >= INTERVAL_MQTT) {
        tMqtt = now;
        kirimTelemetri();
      }
    } else if (now - tCobaMqtt >= INTERVAL_RECONNECT) {
      tCobaMqtt = now;
      connectMqtt();
    }
  }

  if (now - tSerial >= INTERVAL_SERIAL) {
    tSerial = now;
    cetakStatus();
  }

  if (now - tLcd >= INTERVAL_LCD) {
    tLcd = now;
    tampilLCD();
  }
}
