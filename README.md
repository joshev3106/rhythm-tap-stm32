# Rhythm Tap (STM32F411)

Game ritme dua tim di atas STM32F411. Nyala LED bergerak di 4 lane, tiap tim menekan tombol saat nyala sampai di target, dan tim yang lebih dulu mencapai **10 poin** menang. Skor tampil di **OLED**, **servo** menunjuk tim yang unggul, dan **buzzer pasif** memainkan nada. Game dimulai dengan tepuk tangan atau tombol.

Dibuat dengan STM32CubeIDE, ditulis dengan akses register langsung (tanpa HAL) di `Src/main.c`.

## Cara bermain

1. Nyalakan board. Buzzer memainkan jingle tes, 16 LED menyala berurutan sebagai tes kabel, lalu mic dikalibrasi. **Jaga ruangan tetap sunyi** sampai kalibrasi selesai.
2. **Tepuk tangan** atau **tekan salah satu tombol** untuk memulai. Melodi pembuka berbunyi.
3. Nyala LED bergerak dari posisi 1 ke posisi 4 (target) di tiap lane. Tekan tombol lane-nya saat nyala berada di target. Kalau beberapa lane menyala sekaligus, tekan semuanya.
4. Setelah ronde selesai, game menunggu tepukan atau tombol untuk ronde baru.

| Tim | Tombol | Lane |
|---|---|---|
| A | PB12, PB13 | 1, 2 |
| B | PB14, PB15 | 3, 4 |

## Aturan penilaian

Selisih diukur dari saat nyala LED tiba di target.

| Hasil | Selisih waktu | Poin | Bunyi |
|---|---|---|---|
| PERFECT | sampai 40 ms | +2 | Not melodi berikutnya (melodi maju) |
| GOOD | lebih dari 40 sampai 90 ms | +1 | Not melodi yang sedang menunggu (melodi tidak maju) |
| MISS | not terlewat | 0 | Nada rendah |
| Salah tekan | di luar 90 ms atau tidak ada not | -1 (minimal 0) | Nada rendah pendek |

## Pemenang

- Tim pertama yang mencapai **10 poin** menang. Karena PERFECT bernilai 2, skor akhir bisa 11.
- Kalau **12 detik** habis, tim dengan poin tertinggi menang.
- Kalau seri, melodi zonk berbunyi dan servo kembali ke tengah.

## Servo dan OLED

- **Servo SG90** menunjuk tim yang unggul. Pulsa 1,5 ms = tengah (seri), menuju 1,0 ms saat Tim A unggul, dan 2,0 ms saat Tim B unggul. Saat ada pemenang, servo ke ujung sisi pemenang.
- **OLED SSD1306 128x64** menampilkan label TIM A dan TIM B, skor besar di tengah, dan satu baris status (misalnya "TEPUK UNTUK MULAI" atau "MENANG: TIM A").
- OLED bersifat opsional. Kalau tidak terdeteksi, UART mencetak `OLED tidak ditemukan` dan game tetap berjalan tanpa layar.

## Perangkat keras

STM32F411CEUx, 2 x 74HC595, 16 LED, 4 pushbutton, mic MAX9814, buzzer pasif, OLED SSD1306 128x64 (I2C), servo SG90.

| Pin | Fungsi |
|---|---|
| PA1 | ADC: mic OUT |
| PA2 | PWM (TIM9_CH1): sinyal servo |
| PA4, PA5, PA7 | Latch, clock, data 74HC595 |
| PA9, PA10 | UART: log keluar dan perintah masuk dari PC (115200 baud) |
| PB6 | PWM (TIM4_CH1): buzzer pasif |
| PB8, PB9 | I2C1: SCL, SDA OLED |
| PB12 - PB15 | Tombol lane 1 - 4 |

Servo memakai suplai 5 V, OLED 3,3 V. Semua GND disambung bersama. LED diberi nomor 1 sampai 16: LED 1-4 untuk lane 1, LED 5-8 lane 2, LED 9-12 lane 3, dan LED 13-16 lane 4 (LED 4, 8, 12, 16 adalah LED target). Daftar sambungan lengkap, termasuk pin tiap 74HC595, ada di `docs/rhythm_tap_wiring.xlsx`.

## Konfigurasi

Pengaturan utama ada di bagian atas `Src/main.c`:

| Makro | Nilai | Keterangan |
|---|---|---|
| `WIN_POINTS` | 10 | Poin untuk menang |
| `POINT_PERFECT`, `POINT_GOOD`, `POINT_WRONG` | 2, 1, 1 | Poin per hasil (salah tekan mengurangi) |
| `GAME_MS` | 12000 | Batas waktu ronde (ms) |
| `SCROLL_DIV` | 1 | Kecepatan scroll LED = SCROLL_DIV x tempo lagu (1 = sama, tidak boleh 0) |
| `CHART_MAX` | 128 | Panjang maksimum pola lagu (langkah) |
| `PERFECT_US`, `GOOD_US` | 40000, 90000 | Jendela penilaian (us) |
| `BUZZER_ACTIVE` | 0 | 0 = buzzer pasif (nada berubah), 1 = buzzer aktif (nada tetap) |
| `SERVO_MID_US`, `SERVO_SPAN_US` | 1500, 500 | Posisi tengah dan simpangan servo |
| `I2C_FAST` | 1 | 1 = sekitar 380 kHz, 0 = 100 kHz (pakai 0 kalau layar tidak stabil) |
| `CLAP_MIN_P2P`, `CLAP_RATIO` | 400, 3 | Ambang deteksi tepuk |
| `MIC_DEBUG` | 0 | 1 = cetak amplitudo mic lewat UART saat menunggu start |

Tempo lagu dipegang **TIM3** dan kecepatan scroll LED dipegang **TIM2**. Tempo bawaan 120 BPM dengan 2 langkah per ketukan (satu langkah 250 ms), dan bisa diubah dari PC. Pola not bawaan ada di `chart[]`, dan melodi di `melody[]`, `start_tune[]`, `win_tune[]`, serta `zonk_tune[]`.

## Memuat lagu dari PC (UART)

Saat game menunggu start, PC bisa mengganti pola lagu dan tempo lewat terminal serial (115200, 8N1). Tiap perintah diakhiri Enter.

| Perintah | Fungsi | Contoh |
|---|---|---|
| `S<hex>` | Pola lagu: 1 digit hex = 1 langkah, bit 0-3 = lane 1-4 (maks 128 langkah) | `S1020408012480090600F` |
| `T<bpm>` | Tempo lagu 40 sampai 240 BPM | `T140` |
| `?` | Tampilkan tempo dan pola yang aktif | `?` |

Pada contoh pertama, `1` menyalakan lane 1, `2` lane 2, `4` lane 3, `8` lane 4, `0` kosong, dan `F` semua lane (akor). Pola atau tempo yang salah ditolak dan pola lama tetap dipakai. Pola dan tempo disimpan di RAM, jadi kembali ke bawaan setelah board di-reset.

## Log UART

Tiap kejadian dicetak pada 115200 baud (8N1), dengan lane bernomor 1 sampai 4. Contoh format:

```
START: clap
L1 PERFECT +12ms
L3 MISS +0ms
SKOR A +4 B +1
MENANG: TIM A
```

## Build dan flash

1. Impor project ke STM32CubeIDE: **File, Import, General, Existing Projects into Workspace**, lalu pilih folder repo ini.
2. Build dengan **Project, Build Project**.
3. Hubungkan board lewat ST-Link, lalu **Run** atau **Debug**.

## Struktur

```
Src/       main.c (seluruh logika game)
Inc/       header CMSIS dan device
Startup/   startup file STM32F411
docs/      skema wiring (xlsx)
*.ld       linker script
```

## Catatan

- Mode buzzer aktif (`BUZZER_ACTIVE 1`) tidak mengubah nada, hanya ritme bip.
- Penerimaan UART memakai interupsi RX (prioritas di bawah TIM2, TIM3, dan EXTI) dengan antrean 256 byte, jadi perintah dari PC tidak mengganggu penilaian.
- Jingle dan melodi hasil memakai `delay_ms()`, jadi hanya dipanggil di luar ronde supaya penilaian not tidak terganggu.
- Pin 5V board hanya bertegangan kalau board dinyalakan lewat USB. Servo menarik arus lonjakan, jadi kalau board sering reset saat servo bergerak, beri servo suplai 5 V sendiri dan sambungkan GND-nya ke GND board.
