# Rhythm Tap (STM32F411)

Game ritme dua tim. Nyala LED bergerak di 4 lane, pemain menekan tombol saat sampai di target. Skor tampil di OLED, servo menunjukkan tim yang unggul, dan buzzer memainkan nada.

## Cara bermain

1. Nyalakan board dan jaga ruangan tetap sunyi sampai mic selesai dikalibrasi.
2. Tepuk tangan atau tekan salah satu tombol untuk mulai.
3. Setelah melodi pembuka, nyala LED bergerak dari posisi 1 ke posisi 4 (target).
4. Tekan tombol sesuai lane saat nyala LED ada di target. Kalau beberapa lane menyala, tekan semuanya.

| Tim | Tombol | Lane |
|---|---|---|
| A | PB12, PB13 | 1, 2 |
| B | PB14, PB15 | 3, 4 |

## Aturan penilaian

Selisih diukur dari tengah nyala LED target.

| Hasil | Selisih waktu | Poin |
|---|---|---|
| PERFECT | sampai 40 ms | +2 |
| GOOD | lebih dari 40 sampai 90 ms | +1 |
| MISS | not terlewat | 0 |
| Salah tekan | di luar 90 ms atau tidak ada not | -1 (minimal 0) |

## Pemenang

- Tim pertama yang mencapai **10 poin** menang.
- Kalau **12 detik** habis, skor tertinggi menang.
- Kalau seri, terdengar melodi zonk.

## Perangkat keras

STM32F411CEUx, 2 x 74HC595, 16 LED, 4 pushbutton, mic MAX9814, buzzer pasif, OLED SSD1306 128x64 (I2C), servo SG90.

| Pin | Fungsi |
|---|---|
| PA1 | ADC: mic OUT |
| PA2 | PWM (TIM9): sinyal servo |
| PA4, PA5, PA7 | Latch, clock, data 74HC595 |
| PA9, PA10 | UART: log (115200 baud) |
| PB6 | PWM (TIM4): buzzer |
| PB8, PB9 | I2C: SCL, SDA OLED |
| PB12 - PB15 | Tombol |

Servo memakai suplai 5 V, OLED 3,3 V. Semua GND disambung bersama.

## Build

Di STM32CubeIDE: File, Import, Existing Projects into Workspace, pilih folder repo, lalu Build dan Run.
