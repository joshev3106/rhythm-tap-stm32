#ifndef STM32F411xE
#define STM32F411xE
#endif
#include "stm32f4xx.h"

#define F_CPU        16000000UL   // HSI default
#define LANES        4
#define PERFECT_US   40000
#define GOOD_US      90000
#define DEBOUNCE_US  30000

/* ---------- mode game: 2 tim rebutan 10 poin ---------- */
// Tim A = tombol PB12, PB13 (lane 0, 1) | Tim B = tombol PB14, PB15 (lane 2, 3)
#define WIN_POINTS      10        // tim yang lebih dulu mencapai poin ini menang
#define POINT_PERFECT    2        // poin untuk PERFECT
#define POINT_GOOD       1        // poin untuk GOOD
#define POINT_WRONG      1        // salah tekan: poin dikurangi segini (minimal 0)
#define GAME_MS      12000        // batas waktu ronde (ms); habis = poin tertinggi menang, seri = ZONK

/* ---------- mic MAX9814 (PA1 = ADC1_IN1) ---------- */
// Deteksi tepuk = lonjakan amplitudo (peak-to-peak 5 ms) yang jauh di atas derau latar.
// Cara ini dipakai karena AGC MAX9814 menaikkan gain saat sunyi, sehingga derau bisa besar.
#define CLAP_MIN_P2P  400         // amplitudo minimum (satuan ADC) agar dianggap tepuk
#define CLAP_RATIO    3           // harus >= 3x amplitudo derau rata-rata
#define CLAP_LOCK_US  200000      // kunci deteksi ganda setelah 1 tepukan
#define MIC_DEBUG     0           // 1 = cetak amplitudo & derau tiap 200 ms saat menunggu start

#define LATCH_HIGH   (GPIOA->BSRR = (1U << 4))
#define LATCH_LOW    (GPIOA->BSRR = (1U << 20))

// Pola lagu: tiap byte = 1 langkah, bit0..3 = lane 1..4. Di RAM supaya bisa diganti dari PC
// lewat UART (perintah S, lihat bagian "perintah dari PC"). Isi awal = pola bawaan.
#define CHART_MAX 128
static uint8_t chart[CHART_MAX] = {
    0x1,0x0,0x2,0x0,0x4,0x0,0x8,0x0,
    0x1,0x2,0x4,0x8,0x0,0x0,0x9,0x0,
    0x6,0x0,0xF,0x0,0x0,0x0,0x0,0x0,
};
static volatile uint16_t chart_len = 24;         // jumlah langkah yang dipakai

// TIM3 = tempo lagu (mengambil baris pola berikutnya), TIM2 = kecepatan scroll LED.
// SCROLL_DIV 1 = LED maju satu posisi tiap langkah lagu. 2 = scroll 2x lebih cepat dari tempo
// (not lebih cepat sampai target). Tidak boleh 0.
#define SCROLL_DIV    1

/* ---------- buzzer (PB6) ---------- */
// 0 = buzzer PASIF -> PB6 = PWM TIM4_CH1, nada mengikuti melodi
// 1 = buzzer AKTIF -> PB6 GPIO biasa, nada tetap (PWM tidak mengubah nada buzzer aktif)
#define BUZZER_ACTIVE 0

// frekuensi nada (Hz). Buzzer pasif paling nyaring di sekitar 1-4 kHz.
#define NOTE_GS5   831
#define NOTE_A5    880
#define NOTE_AS5   932
#define NOTE_B5    988
#define NOTE_C6   1047
#define NOTE_D6   1175
#define NOTE_E6   1319
#define NOTE_F6   1397
#define NOTE_G6   1568
#define NOTE_A6   1760
#define NOTE_C7   2093
#define NOTE_E7   2637
#define NOTE_G7   3136

typedef struct { uint16_t f, ms; } Tone;

// Melodi progres (Twinkle Twinkle): tiap PERFECT sebuah tim membunyikan not berikutnya.
// GOOD membunyikan not yang sedang menunggu tanpa memajukan melodi. Melodi berulang dari awal.
static const uint16_t melody[] = {
    NOTE_C6, NOTE_C6, NOTE_G6, NOTE_G6, NOTE_A6, NOTE_A6, NOTE_G6,
    NOTE_F6, NOTE_F6, NOTE_E6, NOTE_E6, NOTE_D6, NOTE_D6, NOTE_C6,
};
#define MELODY_LEN (sizeof(melody) / sizeof(melody[0]))

static const Tone start_tune[] = {      // pembuka ronde
    { NOTE_C6, 100 }, { NOTE_E6, 100 }, { NOTE_G6, 100 },
    { NOTE_C7, 200 }, { NOTE_G6, 100 }, { NOTE_C7, 300 },
};
static const Tone win_tune[] = {        // fanfare naik untuk pemenang
    { NOTE_G6, 120 }, { NOTE_C7, 120 }, { NOTE_E7, 120 },
    { NOTE_G7, 200 }, { NOTE_E7, 100 }, { NOTE_G7, 400 },
};
static const Tone zonk_tune[] = {       // "womp womp" turun kalau tidak ada pemenang
    { NOTE_B5, 250 }, { NOTE_AS5, 250 }, { NOTE_A5, 250 }, { NOTE_GS5, 600 },
};

#define MISS_FREQ    392          // nada rendah (G4) saat MISS (hanya buzzer pasif)

#if BUZZER_ACTIVE
#define PERFECT_MS    80          // bip lebih panjang = perfect
#define GOOD_MS       40          // bip pendek = good
#define MISS_MS      220
#else
#define PERFECT_MS   130          // nada panjang = perfect
#define GOOD_MS      100          // nada sedikit lebih pendek = good
#define MISS_MS      160
#endif

typedef struct { uint32_t t; uint8_t live; } Note;
enum { RES_PERFECT, RES_GOOD, RES_MISS, RES_EMPTY };
typedef struct { uint8_t lane, res; int32_t diff_us; } Event;

static volatile uint8_t  lane_bits[LANES];   // bit0 = pos masuk, bit3 = target
static volatile Note     notes[LANES][2];
static volatile uint32_t last_edge[LANES];
static volatile uint8_t  frame_dirty = 1;
static volatile uint16_t chart_idx;
static volatile uint32_t step_us;            // periode tempo lagu / TIM3 (us)
static volatile uint32_t scroll_us;          // periode scroll LED / TIM2 (us) = step_us / SCROLL_DIV
static volatile uint8_t  spawn_row;          // baris pola dari TIM3, disuntik TIM2 ke posisi 1
static uint16_t tempo_bpm = 120;             // tempo lagu, bisa diubah dari PC (perintah T)
static volatile uint8_t  press_flag;         // di-set tiap tombol valid ditekan (buat start)

static uint8_t  score[2];                    // poin per tim: 0 = A, 1 = B
static uint8_t  mel_idx[2];                  // not melodi berikutnya per tim (maju tiap PERFECT)
static uint8_t  winner = 0xFF;               // 0xFF = belum ada pemenang
static uint32_t game_end_at;                 // batas waktu ronde (us)

static uint16_t mic_baseline;                // rata-rata ADC saat sunyi
static uint16_t mic_noise = 100;             // rata-rata amplitudo derau (p2p 5 ms)
static uint16_t mic_last_p2p;                // amplitudo jendela terakhir (buat debug)
static uint32_t buz_off_at;                  // waktu (us) buzzer dimatikan
static uint8_t  buz_on;
static uint32_t clap_lock_until;

#define EVQ_SIZE 16
static volatile Event   evq[EVQ_SIZE];
static volatile uint8_t evq_head, evq_tail;

void Error_Handler(void) { while (1) {} }

/* ---------- util ---------- */
static inline uint32_t micros(void) { return TIM5->CNT; }
static inline int32_t  iabs(int32_t x) { return x < 0 ? -x : x; }

static void delay_ms(uint32_t ms)
{
    uint32_t start = micros();
    while (micros() - start < ms * 1000) {}
}

/* ---------- init ---------- */
static void fpu_init(void)
{
    SCB->CPACR |= (0xFU << 20);   // CP10 & CP11 full access
    __DSB();
    __ISB();
}

static void gpio_init(void)
{
    RCC->AHB1ENR |= RCC_AHB1ENR_GPIOAEN | RCC_AHB1ENR_GPIOBEN;

    // PA4 output (latch), idle high
    GPIOA->MODER = (GPIOA->MODER & ~(3U << 8)) | (1U << 8);
    LATCH_HIGH;

    // PA5, PA7 -> AF5 (SPI1), high speed
    GPIOA->MODER   = (GPIOA->MODER & ~((3U << 10) | (3U << 14))) | (2U << 10) | (2U << 14);
    GPIOA->OSPEEDR |= (3U << 10) | (3U << 14);
    GPIOA->AFR[0]  = (GPIOA->AFR[0] & ~((0xFU << 20) | (0xFU << 28))) | (5U << 20) | (5U << 28);

    // PA9, PA10 -> AF7 (USART1)
    GPIOA->MODER  = (GPIOA->MODER & ~((3U << 18) | (3U << 20))) | (2U << 18) | (2U << 20);
    GPIOA->AFR[1] = (GPIOA->AFR[1] & ~((0xFU << 4) | (0xFU << 8))) | (7U << 4) | (7U << 8);

    // PA1 -> analog (mic MAX9814 OUT)
    GPIOA->MODER |= (3U << 2);

#if BUZZER_ACTIVE
    // PB6 -> output biasa (buzzer aktif), awalnya LOW
    GPIOB->MODER = (GPIOB->MODER & ~(3U << 12)) | (1U << 12);
    GPIOB->BSRR  = (1U << 22);
#else
    // PB6 -> AF2 (TIM4_CH1, buzzer pasif)
    GPIOB->MODER  = (GPIOB->MODER & ~(3U << 12)) | (2U << 12);
    GPIOB->AFR[0] = (GPIOB->AFR[0] & ~(0xFU << 24)) | (2U << 24);
#endif

    // PA2 -> AF3 (TIM9_CH1), sinyal servo
    GPIOA->MODER  = (GPIOA->MODER & ~(3U << 4)) | (2U << 4);
    GPIOA->AFR[0] = (GPIOA->AFR[0] & ~(0xFU << 8)) | (3U << 8);

    // PB8 (SCL), PB9 (SDA) -> AF4 (I2C1), open-drain + pull-up
    GPIOB->MODER    = (GPIOB->MODER & ~((3U << 16) | (3U << 18))) | (2U << 16) | (2U << 18);
    GPIOB->OTYPER  |= (1U << 8) | (1U << 9);
    GPIOB->OSPEEDR |= (3U << 16) | (3U << 18);
    GPIOB->PUPDR    = (GPIOB->PUPDR & ~((3U << 16) | (3U << 18))) | (1U << 16) | (1U << 18);
    GPIOB->AFR[1]   = (GPIOB->AFR[1] & ~((0xFU << 0) | (0xFU << 4))) | (4U << 0) | (4U << 4);

    // PB12..PB15 input pull-up
    GPIOB->MODER &= ~(0xFFU << 24);
    GPIOB->PUPDR = (GPIOB->PUPDR & ~(0xFFU << 24)) | (0x55U << 24);
}

static void spi1_init(void)
{
    RCC->APB2ENR |= RCC_APB2ENR_SPI1EN;
    // master, software NSS, 16-bit frame, fPCLK/8 = 2 MHz, mode 0, MSB first
    SPI1->CR1 = SPI_CR1_MSTR | SPI_CR1_SSM | SPI_CR1_SSI | SPI_CR1_DFF | SPI_CR1_BR_1;
    SPI1->CR1 |= SPI_CR1_SPE;
}

static void uart1_init(void)
{
    RCC->APB2ENR |= RCC_APB2ENR_USART1EN;
    USART1->BRR = (F_CPU + 57600) / 115200;          // 115200 baud
    USART1->CR1 = USART_CR1_TE | USART_CR1_RE | USART_CR1_RXNEIE | USART_CR1_UE;
    NVIC_SetPriority(USART1_IRQn, 2);                  // di bawah TIM2/TIM3/EXTI (prioritas 1)
    NVIC_EnableIRQ(USART1_IRQn);
}

static void tim5_init(void)                            // timestamp 1 MHz, 32-bit
{
    RCC->APB1ENR |= RCC_APB1ENR_TIM5EN;
    TIM5->PSC = F_CPU / 1000000 - 1;
    TIM5->ARR = 0xFFFFFFFF;
    TIM5->EGR = TIM_EGR_UG;
    TIM5->CR1 = TIM_CR1_CEN;
}

static void tim2_init(void)                            // scroll, 10 kHz tick
{
    RCC->APB1ENR |= RCC_APB1ENR_TIM2EN;
    TIM2->PSC  = F_CPU / 10000 - 1;
    TIM2->CR1  = TIM_CR1_URS;                          // UG gak nge-trigger interrupt
    TIM2->DIER = TIM_DIER_UIE;
    NVIC_SetPriority(TIM2_IRQn, 1);
    NVIC_EnableIRQ(TIM2_IRQn);
}

static void tim3_init(void)                            // tempo lagu, 10 kHz tick
{
    RCC->APB1ENR |= RCC_APB1ENR_TIM3EN;
    TIM3->PSC  = F_CPU / 10000 - 1;
    TIM3->CR1  = TIM_CR1_URS;                          // UG gak nge-trigger interrupt
    TIM3->DIER = TIM_DIER_UIE;
    NVIC_SetPriority(TIM3_IRQn, 1);                    // sama dgn TIM2/EXTI -> gak saling preempt
    NVIC_EnableIRQ(TIM3_IRQn);
}

static void exti_init(void)
{
    RCC->APB2ENR |= RCC_APB2ENR_SYSCFGEN;
    SYSCFG->EXTICR[3] = 0x1111;                        // EXTI12..15 -> port B
    EXTI->IMR  |= 0xF000;
    EXTI->RTSR |= 0xF000;                              // dua edge, buat debounce
    EXTI->FTSR |= 0xF000;
    NVIC_SetPriority(EXTI15_10_IRQn, 1);               // sama dgn TIM2 -> gak saling preempt
    NVIC_EnableIRQ(EXTI15_10_IRQn);
}

static void adc1_init(void)                            // mic: ADC1 kanal 1 (PA1), single conversion
{
    RCC->APB2ENR |= RCC_APB2ENR_ADC1EN;
    ADC1->SQR1  = 0;                                   // 1 konversi
    ADC1->SQR3  = 1;                                   // kanal 1 = PA1
    ADC1->SMPR2 = (4U << 3);                           // kanal 1: 84 siklus
    ADC1->CR2   = ADC_CR2_ADON;
    delay_ms(1);                                       // tunggu ADC stabil (butuh tim5_init dulu)
}

static void buzzer_init(void)
{
#if BUZZER_ACTIVE
    GPIOB->BSRR = (1U << 22);                          // PB6 LOW, buzzer diam
#else
    // TIM4 CH1 PWM, tick 1 MHz, awalnya diam
    RCC->APB1ENR |= RCC_APB1ENR_TIM4EN;
    TIM4->PSC   = F_CPU / 1000000 - 1;
    TIM4->ARR   = 999;
    TIM4->CCR1  = 0;                                   // duty 0 = diam
    TIM4->CCMR1 = TIM_CCMR1_OC1M_1 | TIM_CCMR1_OC1M_2 | TIM_CCMR1_OC1PE;   // PWM mode 1
    TIM4->CCER  = TIM_CCER_CC1E;
    TIM4->EGR   = TIM_EGR_UG;
    TIM4->CR1   = TIM_CR1_CEN;
#endif
}

static void set_tempo(uint16_t bpm, uint8_t steps_per_beat)
{
    uint32_t ticks  = 600000UL / ((uint32_t)bpm * steps_per_beat);  // periode tempo, satuan 0.1 ms
    uint32_t sticks = ticks / SCROLL_DIV;                           // periode scroll
    step_us   = ticks * 100;
    scroll_us = sticks * 100;
    TIM3->ARR = ticks - 1;                             // tempo lagu
    TIM2->ARR = sticks - 1;                            // kecepatan scroll
    TIM3->EGR = TIM_EGR_UG;                            // reload ARR, reset CNT
    TIM2->EGR = TIM_EGR_UG;
    TIM2->CR1 |= TIM_CR1_CEN;                          // dimulai berurutan agar fasenya sejajar
    TIM3->CR1 |= TIM_CR1_CEN;
}

/* ---------- driver ---------- */
static void leds_write(uint16_t frame)
{
    LATCH_LOW;
    while (!(SPI1->SR & SPI_SR_TXE)) {}
    SPI1->DR = frame;                                  // high byte keluar duluan -> IC2
    while (!(SPI1->SR & SPI_SR_TXE)) {}
    while (SPI1->SR & SPI_SR_BSY) {}
    LATCH_HIGH;                                        // rising edge = latch
}

static void uart_putc(char c)
{
    while (!(USART1->SR & USART_SR_TXE)) {}
    USART1->DR = c;
}

static void uart_puts(const char *s) { while (*s) uart_putc(*s++); }

static void uart_putint(int32_t v)
{
    char buf[12];
    int i = 0;
    if (v < 0) { uart_putc('-'); v = -v; } else uart_putc('+');
    do { buf[i++] = '0' + v % 10; v /= 10; } while (v);
    while (i) uart_putc(buf[--i]);
}

/* ---------- servo SG90 (PA2 = TIM9_CH1) ---------- */
#define SERVO_MID_US   1500       // pulsa 1,5 ms = posisi tengah (skor seri)
#define SERVO_SPAN_US   500       // simpangan maksimum: 1000 us (tim A unggul) .. 2000 us (tim B unggul)

static void servo_init(void)
{
    RCC->APB2ENR |= RCC_APB2ENR_TIM9EN;
    TIM9->PSC   = F_CPU / 1000000 - 1;                 // tick 1 MHz
    TIM9->ARR   = 19999;                               // 20 ms = 50 Hz
    TIM9->CCR1  = SERVO_MID_US;
    TIM9->CCMR1 = TIM_CCMR1_OC1M_1 | TIM_CCMR1_OC1M_2 | TIM_CCMR1_OC1PE;   // PWM mode 1
    TIM9->CCER  = TIM_CCER_CC1E;
    TIM9->EGR   = TIM_EGR_UG;
    TIM9->CR1   = TIM_CR1_CEN;
}

static void servo_set_us(uint16_t us) { TIM9->CCR1 = us; }

static void servo_follow_score(void)                   // servo menunjuk tim yang unggul
{
    int diff = (int)score[1] - (int)score[0];          // positif = tim B unggul
    if (diff >  WIN_POINTS) diff =  WIN_POINTS;
    if (diff < -WIN_POINTS) diff = -WIN_POINTS;
    servo_set_us((uint16_t)(SERVO_MID_US + diff * SERVO_SPAN_US / WIN_POINTS));
}

/* ---------- I2C1 (PB8 = SCL, PB9 = SDA) ---------- */
#define I2C_FAST      1           // 1 = ~380 kHz, 0 = 100 kHz (pakai 0 kalau layar tidak stabil)
#define I2C_TO_US     3000        // batas tunggu per langkah, supaya tidak hang kalau OLED tidak ada

static void i2c1_init(void)
{
    RCC->APB1ENR |= RCC_APB1ENR_I2C1EN;
    I2C1->CR1 = I2C_CR1_SWRST;
    I2C1->CR1 = 0;
    I2C1->CR2 = 16;                                    // fPCLK1 = 16 MHz
#if I2C_FAST
    I2C1->CCR   = I2C_CCR_FS | 14;                     // 16 MHz / (3 x 14) = ~381 kHz
    I2C1->TRISE = 5;
#else
    I2C1->CCR   = 80;                                  // 16 MHz / (2 x 80) = 100 kHz
    I2C1->TRISE = 17;
#endif
    I2C1->CR1 = I2C_CR1_PE;
}

static int i2c_wait(uint32_t mask)                     // 1 = flag muncul, 0 = NACK atau timeout
{
    uint32_t t0 = micros();
    while (!(I2C1->SR1 & mask)) {
        if (I2C1->SR1 & I2C_SR1_AF) return 0;
        if (micros() - t0 > I2C_TO_US) return 0;
    }
    return 1;
}

static int i2c_begin(uint8_t addr7)                    // START + alamat (tulis)
{
    I2C1->CR1 |= I2C_CR1_START;
    if (!i2c_wait(I2C_SR1_SB)) return 0;
    I2C1->DR = (uint8_t)(addr7 << 1);
    if (!i2c_wait(I2C_SR1_ADDR)) return 0;
    (void)I2C1->SR1;                                   // baca SR1 lalu SR2 = hapus flag ADDR
    (void)I2C1->SR2;
    return 1;
}

static int i2c_put(uint8_t b)
{
    if (!i2c_wait(I2C_SR1_TXE)) return 0;
    I2C1->DR = b;
    return 1;
}

static int i2c_end(void)                               // tunggu byte terakhir keluar, lalu STOP
{
    int ok = i2c_wait(I2C_SR1_BTF);
    I2C1->CR1 |= I2C_CR1_STOP;
    return ok;
}

/* ---------- OLED SSD1306 128x64 (alamat I2C 0x3C) ---------- */
#define OLED_ADDR   0x3C

static uint8_t oled_buf[8][128];                       // framebuffer: 8 halaman x 128 kolom
static uint8_t oled_dirty;                             // bit n = halaman n perlu dikirim
static uint8_t oled_ok;                                // 0 = OLED tidak terdeteksi, semua fungsi OLED dilewati

static int oled_write(uint8_t ctrl, const uint8_t *d, uint16_t n)   // ctrl: 0x00 = perintah, 0x40 = data
{
    int ok = i2c_begin(OLED_ADDR) && i2c_put(ctrl);
    for (uint16_t i = 0; ok && i < n; i++) ok = i2c_put(d[i]);
    if (ok) ok = i2c_end();
    else {
        I2C1->CR1 |= I2C_CR1_STOP;
        I2C1->SR1 &= ~I2C_SR1_AF;
    }
    return ok;
}

static void oled_pixel(int x, int y)
{
    if ((unsigned)x >= 128 || (unsigned)y >= 64) return;
    oled_buf[y >> 3][x] |= (uint8_t)(1U << (y & 7));
    oled_dirty |= (uint8_t)(1U << (y >> 3));
}

static void oled_clear_pages(uint8_t first, uint8_t last)
{
    for (uint8_t p = first; p <= last; p++) {
        for (int x = 0; x < 128; x++) oled_buf[p][x] = 0;
        oled_dirty |= (uint8_t)(1U << p);
    }
}

// font 5x7, per kolom, bit0 = baris paling atas. Urutan harus sama dengan font_chars.
static const char font_chars[] = " -!0123456789:ABCEGHIKLMNOPRSTUYZ";
static const uint8_t font5x7[][5] = {
    {0x00,0x00,0x00,0x00,0x00}, {0x08,0x08,0x08,0x08,0x08}, {0x00,0x00,0x5F,0x00,0x00},
    {0x3E,0x51,0x49,0x45,0x3E}, {0x00,0x42,0x7F,0x40,0x00}, {0x42,0x61,0x51,0x49,0x46},
    {0x21,0x41,0x45,0x4B,0x31}, {0x18,0x14,0x12,0x7F,0x10}, {0x27,0x45,0x45,0x45,0x39},
    {0x3C,0x4A,0x49,0x49,0x30}, {0x01,0x71,0x09,0x05,0x03}, {0x36,0x49,0x49,0x49,0x36},
    {0x06,0x49,0x49,0x29,0x1E}, {0x00,0x36,0x36,0x00,0x00},
    {0x7E,0x11,0x11,0x11,0x7E}, /* A */ {0x7F,0x49,0x49,0x49,0x36}, /* B */
    {0x3E,0x41,0x41,0x41,0x22}, /* C */ {0x7F,0x49,0x49,0x49,0x41}, /* E */
    {0x3E,0x41,0x49,0x49,0x7A}, /* G */ {0x7F,0x08,0x08,0x08,0x7F}, /* H */
    {0x00,0x41,0x7F,0x41,0x00}, /* I */ {0x7F,0x08,0x14,0x22,0x41}, /* K */
    {0x7F,0x40,0x40,0x40,0x40}, /* L */ {0x7F,0x02,0x0C,0x02,0x7F}, /* M */
    {0x7F,0x04,0x08,0x10,0x7F}, /* N */ {0x3E,0x41,0x41,0x41,0x3E}, /* O */
    {0x7F,0x09,0x09,0x09,0x06}, /* P */ {0x7F,0x09,0x19,0x29,0x46}, /* R */
    {0x46,0x49,0x49,0x49,0x31}, /* S */ {0x01,0x01,0x7F,0x01,0x01}, /* T */
    {0x3F,0x40,0x40,0x40,0x3F}, /* U */ {0x03,0x04,0x78,0x04,0x03}, /* Y */
    {0x61,0x51,0x49,0x45,0x43}, /* Z */
};

static void oled_glyph(int x, int y, char c, int sc)   // sc = skala (1 = 5x7 piksel)
{
    const uint8_t *g = font5x7[0];                     // karakter tak dikenal = spasi
    for (unsigned i = 0; i < sizeof(font_chars) - 1; i++)
        if (font_chars[i] == c) { g = font5x7[i]; break; }
    for (int col = 0; col < 5; col++)
        for (int row = 0; row < 7; row++)
            if (g[col] & (1U << row))
                for (int dx = 0; dx < sc; dx++)
                    for (int dy = 0; dy < sc; dy++)
                        oled_pixel(x + col * sc + dx, y + row * sc + dy);
}

static void oled_text(int x, int y, const char *str, int sc)
{
    while (*str) { oled_glyph(x, y, *str++, sc); x += 6 * sc; }
}

static void oled_service(void)                         // kirim SATU halaman kotor per panggilan (maks ~3 ms)
{
    if (!oled_ok || !oled_dirty) return;
    uint8_t p = 0;
    while (!(oled_dirty & (1U << p))) p++;
    const uint8_t cmd[6] = { 0x21, 0, 127, 0x22, p, p };   // kolom 0-127, halaman p
    if (oled_write(0x00, cmd, sizeof(cmd)) && oled_write(0x40, oled_buf[p], 128))
        oled_dirty &= (uint8_t)~(1U << p);
    else
        oled_ok = 0;
}

static void oled_flush_all(void)                       // blocking, hanya di luar ronde
{
    while (oled_ok && oled_dirty) oled_service();
}

static const uint8_t oled_init_cmds[] = {
    0xAE,             // display off
    0xD5, 0x80,       // clock divide
    0xA8, 0x3F,       // multiplex 1/64
    0xD3, 0x00,       // display offset
    0x40,             // start line 0
    0x8D, 0x14,       // charge pump on
    0x20, 0x00,       // horizontal addressing mode
    0xA1,             // segment remap
    0xC8,             // COM scan terbalik
    0xDA, 0x12,       // COM pins
    0x81, 0xCF,       // kontras
    0xD9, 0xF1,       // pre-charge
    0xDB, 0x40,       // VCOMH
    0xA4,             // tampilkan isi RAM
    0xA6,             // normal (bukan inverse)
    0xAF,             // display on
};

static void oled_init(void)
{
    delay_ms(100);                                     // tunggu OLED siap setelah dinyalakan
    if (oled_write(0x00, oled_init_cmds, sizeof(oled_init_cmds))) {
        oled_ok = 1;
        oled_clear_pages(0, 7);
        oled_flush_all();
        uart_puts("OLED ok\r\n");
    } else {
        oled_ok = 0;
        uart_puts("OLED tidak ditemukan (cek PB8/PB9, 3V3, GND)\r\n");
    }
}

/* ---------- tampilan skor ---------- */
static void ui_num(int x, int y, uint8_t v)            // angka 0..99, skala 3 (15x21 piksel per digit)
{
    char b[3];
    if (v > 99) v = 99;
    if (v >= 10) { b[0] = (char)('0' + v / 10); b[1] = (char)('0' + v % 10); b[2] = 0; }
    else         { b[0] = (char)('0' + v); b[1] = 0; }
    oled_text(x, y, b, 3);
}

static void ui_scores(void)                            // halaman 2-4 = skor besar
{
    oled_clear_pages(2, 4);
    ui_num(14, 16, score[0]);
    ui_num(78, 16, score[1]);
}

static void ui_status(const char *msg)                 // halaman 7 = baris status
{
    oled_clear_pages(7, 7);
    oled_text(2, 56, msg, 1);
}

static void ui_idle(void)                              // layar sebelum ronde dimulai
{
    oled_clear_pages(0, 7);
    oled_text(14, 0, "TIM A", 1);
    oled_text(78, 0, "TIM B", 1);
    ui_scores();
    oled_text(2, 56, "TEPUK UNTUK MULAI", 1);
    oled_flush_all();
}

/* ---------- mic ---------- */
static uint16_t mic_read(void)
{
    ADC1->CR2 |= ADC_CR2_SWSTART;
    while (!(ADC1->SR & ADC_SR_EOC)) {}
    return (uint16_t)ADC1->DR;                         // 0-4095 (baca DR membersihkan EOC)
}

static uint16_t mic_p2p(void)                          // amplitudo peak-to-peak dalam jendela 5 ms
{
    uint16_t mn = 4095, mx = 0;
    uint32_t t0 = micros();
    while (micros() - t0 < 5000) {
        uint16_t v = mic_read();
        if (v < mn) mn = v;
        if (v > mx) mx = v;
    }
    return (uint16_t)(mx - mn);
}

static void mic_calibrate(void)                        // panggil saat ruangan sunyi
{
    uint32_t sum = 0;
    for (int i = 0; i < 64; i++) { sum += mic_read(); delay_ms(2); }
    mic_baseline = (uint16_t)(sum / 64);

    uint32_t acc = 0;                                  // derau latar: 100 jendela x 5 ms = 0.5 s
    for (int i = 0; i < 100; i++) acc += mic_p2p();
    mic_noise = (uint16_t)(acc / 100);
}

static uint8_t mic_clap(void)                          // 1 kali per tepukan (ada lock), blocking 5 ms
{
    uint32_t now = micros();
    if ((int32_t)(now - clap_lock_until) < 0) return 0;

    uint16_t p = mic_p2p();
    mic_last_p2p = p;

    if (p > CLAP_MIN_P2P && p > (uint32_t)mic_noise * CLAP_RATIO) {
        clap_lock_until = micros() + CLAP_LOCK_US;
        return 1;
    }
    mic_noise = (uint16_t)((int32_t)mic_noise + ((int32_t)p - (int32_t)mic_noise) / 16);  // ikuti derau pelan-pelan
    return 0;
}

/* ---------- buzzer ---------- */
static void buz_stop(void)
{
#if BUZZER_ACTIVE
    GPIOB->BSRR = (1U << 22);                          // PB6 LOW
#else
    TIM4->CCR1 = 0;                                    // duty 0 -> pin tetap LOW
    TIM4->EGR  = TIM_EGR_UG;
#endif
    buz_on = 0;
}

static void buz_play(uint16_t freq_hz, uint16_t dur_ms)   // non-blocking, dimatikan dari main loop
{
#if BUZZER_ACTIVE
    (void)freq_hz;                                     // buzzer aktif: nada tetap
    GPIOB->BSRR = (1U << 6);                           // PB6 HIGH
#else
    if (freq_hz < 50) freq_hz = 50;                    // batas bawah aman (ARR 16-bit)
    uint32_t arr = (1000000UL + freq_hz / 2) / freq_hz - 1;   // dibulatkan agar nada akurat
    TIM4->ARR  = arr;
    TIM4->CCR1 = arr / 2;                              // duty 50%
    TIM4->EGR  = TIM_EGR_UG;                           // terapkan sekarang
#endif
    buz_off_at = micros() + (uint32_t)dur_ms * 1000;
    buz_on = 1;
}

static void play_tune(const Tone *t, unsigned n)       // blocking: hanya dipakai di luar ronde
{
    for (unsigned i = 0; i < n; i++) {
        buz_play(t[i].f, t[i].ms);
        delay_ms(t[i].ms + 20);                        // jeda 20 ms antar nada
        buz_stop();
    }
}

static void ev_push(uint8_t lane, uint8_t res, int32_t diff_us)
{
    uint8_t next = (evq_head + 1) % EVQ_SIZE;
    if (next == evq_tail) return;
    evq[evq_head].lane = lane;
    evq[evq_head].res = res;
    evq[evq_head].diff_us = diff_us;
    evq_head = next;
}

static void game_reset(void)                           // bersihkan state sebelum ronde baru
{
    __disable_irq();
    for (int l = 0; l < LANES; l++) {
        lane_bits[l] = 0;
        notes[l][0].live = 0;
        notes[l][1].live = 0;
    }
    chart_idx = 0;
    spawn_row = 0;
    evq_tail = evq_head;
    frame_dirty = 1;
    __enable_irq();
    score[0] = score[1] = 0;
    mel_idx[0] = mel_idx[1] = 0;
    winner = 0xFF;
}

/* ---------- ISR ---------- */
void TIM2_IRQHandler(void)
{
    if (!(TIM2->SR & TIM_SR_UIF)) return;
    TIM2->SR = ~TIM_SR_UIF;

    uint32_t now = micros();
    uint8_t row = spawn_row;                           // baris dari TIM3 (tempo lagu), disuntik ke posisi 1
    spawn_row = 0;

    for (int l = 0; l < LANES; l++) {
        uint8_t b = ((lane_bits[l] << 1) | ((row >> l) & 1)) & 0xF;
        lane_bits[l] = b;
        if (b & 0x4) {                     // nyampe pos 2 -> masuk target tick berikutnya
            for (int s = 0; s < 2; s++) {
                if (!notes[l][s].live) {
                    notes[l][s].t = now + scroll_us;
                    notes[l][s].live = 1;
                    break;
                }
            }
        }
    }
    frame_dirty = 1;
}

void TIM3_IRQHandler(void)                             // tempo lagu: ambil baris pola berikutnya
{
    if (!(TIM3->SR & TIM_SR_UIF)) return;
    TIM3->SR = ~TIM_SR_UIF;

    spawn_row = chart[chart_idx];                      // masuk ke lane pada langkah scroll berikutnya (TIM2)
    chart_idx = (uint16_t)((chart_idx + 1) % chart_len);
}

#define RXQ_SIZE 256
static volatile uint8_t  rxq[RXQ_SIZE];                // antrean byte dari PC
static volatile uint16_t rx_head, rx_tail;

void USART1_IRQHandler(void)                           // terima byte dari PC (RXNEIE)
{
    uint32_t sr = USART1->SR;
    if (sr & (USART_SR_RXNE | USART_SR_ORE)) {
        uint8_t c = (uint8_t)USART1->DR;               // baca SR lalu DR = hapus RXNE / ORE
        if (sr & USART_SR_RXNE) {
            uint16_t next = (uint16_t)((rx_head + 1) % RXQ_SIZE);
            if (next != rx_tail) { rxq[rx_head] = c; rx_head = next; }
        }
    }
}

// pin tombol untuk line 1, 2, 3, 4
static const uint8_t btn_pin[LANES] = { 15, 12, 14, 13 };

static void handle_edge(int l, uint32_t now)
{
    uint32_t dt = now - last_edge[l];
    last_edge[l] = now;
    if (dt < DEBOUNCE_US) return;                       // bounce
    if (GPIOB->IDR & (1U << btn_pin[l])) return;          // release, bukan press

    press_flag = 1;                                     // ada tombol valid ditekan (dipakai buat start)

    int best = -1;
    int32_t best_d = 0;
    for (int s = 0; s < 2; s++) {
        if (!notes[l][s].live) continue;
        int32_t d = (int32_t)(now - notes[l][s].t);
        if (best < 0 || iabs(d) < iabs(best_d)) { best = s; best_d = d; }
    }

    if (best < 0 || iabs(best_d) > GOOD_US) {
        ev_push(l, RES_EMPTY, 0);
        return;
    }

    notes[l][best].live = 0;
    lane_bits[l] &= (best_d < 0) ? ~0x4 : ~0x8;         // matiin LED not yg kena
    frame_dirty = 1;
    ev_push(l, iabs(best_d) <= PERFECT_US ? RES_PERFECT : RES_GOOD, best_d);
}

void EXTI15_10_IRQHandler(void)
{
    uint32_t now  = micros();
    uint32_t pend = EXTI->PR & 0xF000;
    EXTI->PR = pend;                                    // write 1 to clear

    for (int l = 0; l < LANES; l++)
        if (pend & (1U << btn_pin[l])) handle_edge(l, now);
}

/* ---------- perintah dari PC lewat UART (diproses saat menunggu start) ---------- */
// S<hex> : pola lagu. 1 digit hex = 1 langkah, bit0..3 = lane 1..4, maks 128 langkah.
//          Contoh: S1020408012480090600F
// T<bpm> : tempo lagu 40..240 BPM. Contoh: T140
// ?      : tampilkan tempo dan pola yang aktif
// Akhiri tiap perintah dengan Enter.
static char     cmd_line[CHART_MAX + 4];
static uint16_t cmd_len;

static void uart_putu(uint32_t v)                      // angka tanpa tanda
{
    char buf[11];
    int i = 0;
    do { buf[i++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (i) uart_putc(buf[--i]);
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static void cmd_run(void)
{
    cmd_line[cmd_len] = 0;
    char c0 = cmd_line[0];

    if (c0 == 'S' || c0 == 's') {
        uint16_t n = 0;
        int ok = 1;
        for (uint16_t i = 1; i < cmd_len; i++) {       // validasi dulu, pola lama tidak rusak kalau ada salah
            if (cmd_line[i] == ' ') continue;
            if (hexval(cmd_line[i]) < 0 || n >= CHART_MAX) { ok = 0; break; }
            n++;
        }
        if (ok && n > 0) {
            n = 0;
            for (uint16_t i = 1; i < cmd_len; i++)
                if (cmd_line[i] != ' ') chart[n++] = (uint8_t)hexval(cmd_line[i]);
            chart_len = n;
            chart_idx = 0;
            uart_puts("OK pola "); uart_putu(n); uart_puts(" langkah\r\n");
        } else {
            uart_puts("ERR pola (hanya digit 0-9 A-F, maks 128 langkah)\r\n");
        }
    } else if (c0 == 'T' || c0 == 't') {
        int v = 0;
        int ok = (cmd_len > 1);
        for (uint16_t i = 1; i < cmd_len; i++) {
            if (cmd_line[i] < '0' || cmd_line[i] > '9' || v > 999) { ok = 0; break; }
            v = v * 10 + (cmd_line[i] - '0');
        }
        if (ok && v >= 40 && v <= 240) {
            tempo_bpm = (uint16_t)v;
            uart_puts("OK tempo "); uart_putu((uint32_t)v); uart_puts(" BPM\r\n");
        } else {
            uart_puts("ERR tempo (40-240 BPM)\r\n");
        }
    } else if (c0 == '?') {
        uart_puts("tempo "); uart_putu(tempo_bpm); uart_puts(" BPM, pola "); uart_putu(chart_len);
        uart_puts(" langkah: ");
        for (uint16_t i = 0; i < chart_len; i++) uart_putc("0123456789ABCDEF"[chart[i] & 0xF]);
        uart_puts("\r\n");
    } else {
        uart_puts("Perintah: S<hex> pola, T<bpm> tempo, ? status\r\n");
    }
}

static void uart_commands(void)                        // ambil byte dari antrean, jalankan per baris
{
    while (rx_tail != rx_head) {
        char c = (char)rxq[rx_tail];
        rx_tail = (uint16_t)((rx_tail + 1) % RXQ_SIZE);
        if (c == '\r' || c == '\n') {
            if (cmd_len > 0) cmd_run();
            cmd_len = 0;
        } else if (cmd_len < sizeof(cmd_line) - 1) {
            cmd_line[cmd_len++] = c;
        } else {
            cmd_len = 0;                               // baris terlalu panjang: buang
            uart_puts("ERR baris terlalu panjang\r\n");
        }
    }
}

/* ---------- start sync: tepuk tangan ATAU tombol ---------- */
static void wait_for_start(void)
{
    uart_puts("Tepuk tangan atau tekan tombol untuk mulai\r\n");
    uart_puts("Perintah PC: S<hex> pola lagu, T<bpm> tempo, ? status\r\n");
    clap_lock_until = micros() + 1000000;               // abaikan tepukan 1 detik pertama

    __disable_irq();
    press_flag = 0;
    __enable_irq();

    uint32_t last_dbg = micros();

    while (1) {
        uart_commands();                                // pola / tempo dari PC
        if (mic_clap()) {
            uart_puts("START: clap\r\n");
            break;
        }
        if (press_flag) {
            if ((int32_t)(micros() - clap_lock_until) >= 0) {   // masa kunci 1 detik udah lewat
                uart_puts("START: tombol\r\n");
                break;
            }
            press_flag = 0;                                     // masih masa kunci, abaikan
        }
#if MIC_DEBUG
        if (micros() - last_dbg > 200000) {
            last_dbg = micros();
            uart_puts("mic p2p "); uart_putint(mic_last_p2p);
            uart_puts(" noise "); uart_putint(mic_noise); uart_puts("\r\n");
        }
#else
        (void)last_dbg;
#endif
    }

    // buang event sisa (tekanan tombol waktu menunggu)
    __disable_irq();
    press_flag = 0;
    evq_tail = evq_head;
    __enable_irq();
}

/* ---------- main ---------- */
int main(void)
{
    static const char *res_name[] = { "PERFECT", "GOOD", "MISS", "EMPTY" };

    fpu_init();
    gpio_init();
    spi1_init();
    uart1_init();
    tim5_init();                                        // harus sebelum adc1_init (delay_ms)
    adc1_init();
    tim2_init();
    tim3_init();
    exti_init();
    buzzer_init();
    servo_init();
    i2c1_init();

    uart_puts("Rhythm Tap ready\r\n");
    oled_init();

    {                                                   // jingle tes buzzer: C-E-G
        static const uint16_t jingle[3] = { NOTE_C6, NOTE_E6, NOTE_G6 };
        for (int i = 0; i < 3; i++) {
            buz_play(jingle[i], 150);
            delay_ms(160);
            buz_stop();
            delay_ms(30);
        }
    }

    // tes urutan LED: harus nyala lane0 pos0 -> lane3 pos3
    for (int i = 0; i < 16; i++) { leds_write(1U << i); delay_ms(150); }
    leds_write(0);

    if (oled_ok) {                                      // layar kalibrasi
        oled_clear_pages(0, 7);
        oled_text(4, 16, "RHYTHM TAP", 2);
        oled_text(4, 48, "KALIBRASI MIC", 1);
        oled_flush_all();
    }

    // kalibrasi mic (ruangan sunyi)
    delay_ms(500);                                      // tunggu AGC mic stabil
    mic_calibrate();
    uart_puts("mic baseline "); uart_putint(mic_baseline);
    uart_puts(" noise "); uart_putint(mic_noise); uart_puts("\r\n");

    while (1) {                                         // satu putaran = satu ronde
        game_reset();
        leds_write(0);
        servo_follow_score();                           // skor 0-0 -> servo di tengah
        ui_idle();
        wait_for_start();

        play_tune(start_tune, sizeof(start_tune) / sizeof(start_tune[0]));
        __disable_irq(); evq_tail = evq_head; __enable_irq();   // buang tekanan saat melodi pembuka
        ui_status("");                                  // hapus teks "tepuk untuk mulai"
        oled_flush_all();

        set_tempo(tempo_bpm, 2);                        // bawaan 120 BPM = 250 ms per langkah
        game_end_at = micros() + (uint32_t)GAME_MS * 1000;

        while (winner == 0xFF && (int32_t)(micros() - game_end_at) < 0) {
            if (buz_on && (int32_t)(micros() - buz_off_at) >= 0) buz_stop();

            oled_service();                             // kirim 1 halaman OLED per putaran

            if (frame_dirty) {
                uint16_t f = 0;
                __disable_irq();
                frame_dirty = 0;
                for (int l = 0; l < LANES; l++) {
                    uint8_t b = lane_bits[l];
                    if (l & 1)                      // line 2 dan 4 (sisi bawah): balik urutan LED
                        b = ((b & 1) << 3) | ((b & 2) << 1) | ((b & 4) >> 1) | ((b & 8) >> 3);
                    f |= (uint16_t)b << (4 * l);
                }
                __enable_irq();
                leds_write(f);
            }

            // miss: not lewat window GOOD tanpa ditekan
            uint32_t now = micros();
            __disable_irq();
            for (int l = 0; l < LANES; l++)
                for (int s = 0; s < 2; s++)
                    if (notes[l][s].live && (int32_t)(now - notes[l][s].t) > GOOD_US) {
                        notes[l][s].live = 0;
                        ev_push(l, RES_MISS, 0);
                    }
            __enable_irq();

            while (evq_tail != evq_head && winner == 0xFF) {
                Event e = evq[evq_tail];
                evq_tail = (evq_tail + 1) % EVQ_SIZE;
                uint8_t team = (e.lane & 1) ? 0 : 1;    // line 2,4 (bawah) -> A ; line 1,3 (atas) -> B

                uart_putc('L'); uart_putc((char)('1' + e.lane)); uart_putc(' ');   // lane dicetak 1-4
                uart_puts(res_name[e.res]); uart_putc(' ');
                uart_putint(e.diff_us / 1000); uart_puts("ms\r\n");

                uint8_t changed = 0;
                if (e.res == RES_PERFECT) {
                    buz_play(melody[mel_idx[team]], PERFECT_MS);
                    mel_idx[team] = (uint8_t)((mel_idx[team] + 1) % MELODY_LEN);
                    score[team] += POINT_PERFECT;
                    changed = 1;
                } else if (e.res == RES_GOOD) {
                    buz_play(melody[mel_idx[team]], GOOD_MS);    // tidak memajukan melodi
                    score[team] += POINT_GOOD;
                    changed = 1;
                } else if (e.res == RES_MISS) {
                    buz_play(MISS_FREQ, MISS_MS);                // not terlewat: tanpa pengurangan poin
                } else {                                         // RES_EMPTY = salah tekan
                    buz_play(MISS_FREQ, 80);
                    if (score[team] > 0) {
                        score[team] = (score[team] > POINT_WRONG) ? (uint8_t)(score[team] - POINT_WRONG) : 0;
                        changed = 1;
                    }
                }
                if (changed) {
                    if (score[team] >= WIN_POINTS) winner = team;
                    ui_scores();
                    servo_follow_score();
                }
            }
        }

        // ronde selesai: hentikan scroll, lalu bunyikan hasil
        TIM2->CR1 &= ~TIM_CR1_CEN;
        TIM3->CR1 &= ~TIM_CR1_CEN;
        while (buz_on && (int32_t)(micros() - buz_off_at) < 0) {}   // biarkan not terakhir selesai
        buz_stop();

        if (winner == 0xFF && score[0] != score[1])     // waktu habis: poin tertinggi menang
            winner = (score[0] > score[1]) ? 0 : 1;

        uart_puts("SKOR A "); uart_putint(score[0]);
        uart_puts(" B ");     uart_putint(score[1]); uart_puts("\r\n");

        if (winner != 0xFF) {
            uart_puts(winner == 0 ? "MENANG: TIM A\r\n" : "MENANG: TIM B\r\n");
            servo_set_us(winner == 0 ? SERVO_MID_US - SERVO_SPAN_US : SERVO_MID_US + SERVO_SPAN_US);
            ui_status(winner == 0 ? "MENANG: TIM A" : "MENANG: TIM B");
            oled_flush_all();
            leds_write(winner == 0 ? 0xF0F0 : 0x0F0F);  // LED tim pemenang menyala
            play_tune(win_tune, sizeof(win_tune) / sizeof(win_tune[0]));
        } else {
            uart_puts("ZONK\r\n");
            servo_set_us(SERVO_MID_US);
            ui_status("SERI - ZONK");
            oled_flush_all();
            leds_write(0);
            play_tune(zonk_tune, sizeof(zonk_tune) / sizeof(zonk_tune[0]));
        }
        delay_ms(1500);
    }
}
