#ifndef STM32F411xE
#define STM32F411xE
#endif
#include "stm32f4xx.h"

#define F_CPU        16000000UL   // HSI default
#define LANES        4
#define PERFECT_US   40000
#define GOOD_US      90000
#define DEBOUNCE_US  30000

/* ---------- mode game: 2 tim rebutan 3 PERFECT ---------- */
// Tim A = tombol PB12, PB13 (lane 0, 1) | Tim B = tombol PB14, PB15 (lane 2, 3)
#define WIN_PERFECTS 3            // jumlah PERFECT yang dibutuhkan untuk menang
#define GAME_MS      12000        // batas waktu ronde (ms), lewat = ZONK

/* ---------- mic MAX9814 (PA1 = ADC1_IN1) ---------- */
// Deteksi tepuk = lonjakan amplitudo (peak-to-peak 5 ms) yang jauh di atas derau latar.
// Cara ini dipakai karena AGC MAX9814 menaikkan gain saat sunyi, sehingga derau bisa besar.
#define CLAP_MIN_P2P  400         // amplitudo minimum (satuan ADC) agar dianggap tepuk
#define CLAP_RATIO    3           // harus >= 3x amplitudo derau rata-rata
#define CLAP_LOCK_US  200000      // kunci deteksi ganda setelah 1 tepukan
#define MIC_DEBUG     0           // 1 = cetak amplitudo & derau tiap 200 ms saat menunggu start

#define LATCH_HIGH   (GPIOA->BSRR = (1U << 4))
#define LATCH_LOW    (GPIOA->BSRR = (1U << 20))

// tiap byte = 1 step, bit0..3 = lane 0..3
static const uint8_t chart[] = {
    0x1,0x0,0x2,0x0,0x4,0x0,0x8,0x0,
    0x1,0x2,0x4,0x8,0x0,0x0,0x9,0x0,
    0x6,0x0,0xF,0x0,0x0,0x0,0x0,0x0,
};
#define CHART_LEN (sizeof(chart))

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

// Melodi progres: tiap PERFECT sebuah tim membunyikan not berikutnya (Twinkle: C C G)
// Jumlah isi harus sama dengan WIN_PERFECTS
static const uint16_t melody[WIN_PERFECTS] = {
    NOTE_C6, NOTE_C6, NOTE_G6
};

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
static volatile uint32_t step_us;
static volatile uint8_t  press_flag;         // di-set tiap tombol valid ditekan (buat start)

static uint8_t  score_perfect[2];            // PERFECT per tim: 0 = A, 1 = B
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
    USART1->CR1 = USART_CR1_TE | USART_CR1_RE | USART_CR1_UE;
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
    uint32_t ticks = 600000UL / ((uint32_t)bpm * steps_per_beat);  // satuan 0.1 ms
    step_us   = ticks * 100;
    TIM2->ARR = ticks - 1;
    TIM2->EGR = TIM_EGR_UG;                            // reload ARR, reset CNT
    TIM2->CR1 |= TIM_CR1_CEN;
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
    evq_tail = evq_head;
    frame_dirty = 1;
    __enable_irq();
    score_perfect[0] = score_perfect[1] = 0;
    winner = 0xFF;
}

/* ---------- ISR ---------- */
void TIM2_IRQHandler(void)
{
    if (!(TIM2->SR & TIM_SR_UIF)) return;
    TIM2->SR = ~TIM_SR_UIF;

    uint32_t now = micros();
    uint8_t row = chart[chart_idx];
    chart_idx = (chart_idx + 1) % CHART_LEN;

    for (int l = 0; l < LANES; l++) {
        uint8_t b = ((lane_bits[l] << 1) | ((row >> l) & 1)) & 0xF;
        lane_bits[l] = b;
        if (b & 0x4) {                     // nyampe pos 2 -> masuk target tick berikutnya
            for (int s = 0; s < 2; s++) {
                if (!notes[l][s].live) {
                    notes[l][s].t = now + step_us;
                    notes[l][s].live = 1;
                    break;
                }
            }
        }
    }
    frame_dirty = 1;
}

static void handle_edge(int l, uint32_t now)
{
    uint32_t dt = now - last_edge[l];
    last_edge[l] = now;
    if (dt < DEBOUNCE_US) return;                       // bounce
    if (GPIOB->IDR & (1U << (12 + l))) return;          // release, bukan press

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
        if (pend & (1U << (12 + l))) handle_edge(l, now);
}

/* ---------- start sync: tepuk tangan ATAU tombol ---------- */
static void wait_for_start(void)
{
    uart_puts("Tepuk tangan atau tekan tombol untuk mulai\r\n");
    clap_lock_until = micros() + 1000000;               // abaikan tepukan 1 detik pertama

    __disable_irq();
    press_flag = 0;
    __enable_irq();

    uint32_t last_dbg = micros();

    while (1) {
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
    exti_init();
    buzzer_init();

    uart_puts("Rhythm Tap ready\r\n");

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

    // kalibrasi mic (ruangan sunyi)
    delay_ms(500);                                      // tunggu AGC mic stabil
    mic_calibrate();
    uart_puts("mic baseline "); uart_putint(mic_baseline);
    uart_puts(" noise "); uart_putint(mic_noise); uart_puts("\r\n");

    while (1) {                                         // satu putaran = satu ronde
        game_reset();
        leds_write(0);
        wait_for_start();

        play_tune(start_tune, sizeof(start_tune) / sizeof(start_tune[0]));
        __disable_irq(); evq_tail = evq_head; __enable_irq();

        set_tempo(120, 2);                              // 250 ms per step
        game_end_at = micros() + (uint32_t)GAME_MS * 1000;

        while (winner == 0xFF && (int32_t)(micros() - game_end_at) < 0) {
            if (buz_on && (int32_t)(micros() - buz_off_at) >= 0) buz_stop();

            if (frame_dirty) {
                uint16_t f = 0;
                __disable_irq();
                frame_dirty = 0;
                for (int l = 0; l < LANES; l++) f |= (uint16_t)lane_bits[l] << (4 * l);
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
                uint8_t team = e.lane >> 1;             // lane 0,1 -> A ; lane 2,3 -> B

                uart_putc('L'); uart_putc('0' + e.lane); uart_putc(' ');
                uart_puts(res_name[e.res]); uart_putc(' ');
                uart_putint(e.diff_us / 1000); uart_puts("ms\r\n");

                if (e.res == RES_PERFECT) {
                    buz_play(melody[score_perfect[team]], PERFECT_MS);
                    if (++score_perfect[team] >= WIN_PERFECTS) winner = team;
                } else if (e.res == RES_GOOD) {
                    buz_play(melody[score_perfect[team]], GOOD_MS);   // tidak memajukan hitungan
                } else if (e.res == RES_MISS) {
                    buz_play(MISS_FREQ, MISS_MS);
                }
            }
        }

        // ronde selesai: hentikan scroll, lalu bunyikan hasil
        TIM2->CR1 &= ~TIM_CR1_CEN;
        while (buz_on && (int32_t)(micros() - buz_off_at) < 0) {}   // biarkan not terakhir selesai
        buz_stop();

        uart_puts("SKOR A "); uart_putint(score_perfect[0]);
        uart_puts(" B ");     uart_putint(score_perfect[1]); uart_puts("\r\n");

        if (winner != 0xFF) {
            uart_puts(winner == 0 ? "MENANG: TIM A\r\n" : "MENANG: TIM B\r\n");
            leds_write(winner == 0 ? 0x00FF : 0xFF00);  // LED tim pemenang menyala
            play_tune(win_tune, sizeof(win_tune) / sizeof(win_tune[0]));
        } else {
            uart_puts("ZONK\r\n");
            leds_write(0);
            play_tune(zonk_tune, sizeof(zonk_tune) / sizeof(zonk_tune[0]));
        }
        delay_ms(1500);
    }
}
