# Rhythm Tap (STM32F411)

Game ritme dua tim di atas mikrokontroler STM32F411. Not jatuh di 4 lane LED, dua tim menekan tombol tepat waktu, dan tim yang lebih dulu mendapat **3 PERFECT** menang. Dimulai dengan tepuk tangan atau tombol, dengan efek suara dari buzzer pasif.

Dibuat dengan STM32CubeIDE, ditulis dengan akses register langsung (tanpa HAL) di `Src/main.c`.

## Cara bermain

1. Nyalakan board. Buzzer memainkan jingle tes, LED berjalan satu per satu, lalu mic dikalibrasi. **Jaga ruangan tetap sunyi** selama kalibrasi.
2. **Tepuk tangan** atau **tekan salah satu tombol** untuk memulai ronde. Melodi pembuka berbunyi.
3. Not (LED) jatuh dari posisi 1 ke posisi 4 (target) di tiap lane. Tekan tombol lane-nya saat not berada di target.
4. Hasil tiap tekanan:

   | Hasil | Selisih waktu | Efek |
   |---|---|---|
   | PERFECT | sampai 40 ms | Nada melodi berikutnya berbunyi dan hitungan tim naik |
   | GOOD | sampai 90 ms | Nada melodi berbunyi, hitungan tidak naik |
   | MISS | not lewat tanpa ditekan | Nada rendah |
   | EMPTY | tekan tanpa not di jendela | Tidak ada bunyi |

5. Tim pertama yang mencapai **3 PERFECT** menang: LED tim pemenang menyala dan fanfare berbunyi.
6. Kalau dalam **12 detik** belum ada yang mencapai 3 PERFECT, melodi **zonk** berbunyi dan semua LED mati.
7. Setelah hasil, game menunggu tepukan atau tombol untuk ronde baru.

## Tim dan tombol

| Tim | Tombol | Lane |
|---|---|---|
| A | PB12, PB13 | 0, 1 |
| B | PB14, PB15 | 2, 3 |

Chart punya akor (beberapa lane sekaligus) pada beberapa step, jadi akor yang ditekan benar bisa menambah beberapa PERFECT sekaligus untuk satu tim.

## Perangkat keras

- MCU: STM32F411CEUx (clock HSI 16 MHz)
- 2 x 74HC595 yang dirantai, menggerakkan 16 LED (4 LED per lane)
- 4 tombol (aktif LOW, pull-up internal)
- Mic MAX9814 untuk deteksi tepuk
- Buzzer pasif, digerakkan PWM
- USB-serial atau ST-Link VCP untuk log (115200 baud)

### Pin

| Pin | Fungsi | Terhubung ke |
|---|---|---|
| PA1 | ADC1_IN1 | MAX9814 OUT |
| PA4 | GPIO output | Latch 74HC595 (RCLK) |
| PA5 | SPI1_SCK | Clock 74HC595 (SRCLK) |
| PA7 | SPI1_MOSI | Data 74HC595 IC1 (SER) |
| PA9 | USART1_TX | RX USB-serial |
| PA10 | USART1_RX | TX USB-serial |
| PB6 | TIM4_CH1 (PWM) | Buzzer pasif |
| PB12 - PB15 | Input pull-up (EXTI) | Tombol lane 0 - 3 |

Daftar sambungan lengkap (termasuk pin tiap LED dan 74HC595) ada di `docs/rhythm_tap_wiring.xlsx`.

## Konfigurasi

Pengaturan utama ada di bagian atas `Src/main.c`:

| Makro | Nilai | Keterangan |
|---|---|---|
| `WIN_PERFECTS` | 3 | PERFECT untuk menang. Jumlah isi `melody[]` harus sama |
| `GAME_MS` | 12000 | Batas waktu ronde (ms) |
| `PERFECT_US` / `GOOD_US` | 40000 / 90000 | Jendela penilaian (us) |
| `BUZZER_ACTIVE` | 0 | 0 = buzzer pasif (PWM), 1 = buzzer aktif (nada tetap) |
| `CLAP_MIN_P2P`, `CLAP_RATIO` | 400, 3 | Ambang deteksi tepuk |
| `MIC_DEBUG` | 0 | 1 = cetak amplitudo mic lewat UART saat menunggu start |

Tempo diatur di `set_tempo(120, 2)`: 120 BPM, 2 step per beat, jadi satu step 250 ms. Pola not ada di `chart[]`, dan melodi di `melody[]`, `start_tune[]`, `win_tune[]`, serta `zonk_tune[]`.

## Log UART

Setiap kejadian dicetak di 115200 baud, contoh:

```
START: clap
L0 PERFECT +12ms
L2 MISS +0ms
SKOR A +3 B +1
MENANG: TIM A
```

## Build dan flash

1. Impor project ke STM32CubeIDE: **File, Import, General, Existing Projects into Workspace**, lalu pilih folder repo ini.
2. Build dengan **Project, Build Project**.
3. Hubungkan board lewat ST-Link, lalu jalankan **Run, Debug** atau **Run**.

## Struktur

```
Src/       main.c (seluruh logika game)
Inc/       header CMSIS dan device
Startup/   startup file STM32F411
docs/      skema wiring
*.ld       linker script
```

## Catatan

- Mode buzzer aktif (`BUZZER_ACTIVE 1`) tidak mengubah nada, hanya ritme bip.
- Jingle dan melodi hasil memakai `delay_ms()` sehingga hanya dipanggil di luar ronde, supaya penilaian not tidak terganggu.
