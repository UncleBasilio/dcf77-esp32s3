/*
 * Передатчик точного времени для радио-часов на ESP32-S3 (Zephyr)
 *
 * Два формата, переключаются командой из UART:
 *   DCF77 (77,5 кГц, Германия): провал 100 мс = 0, 200 мс = 1,
 *           на 59-й секунде провала нет — маркер минуты;
 *   MSF   (60 кГц, Британия):   два бита в секунду (A и B),
 *           провал = 100 мс + 100*A + 100*B, маркер минуты — 500 мс.
 *
 * Время приходит по штатному UART0 (USB-UART мост платы) от
 * Python-скрипта; лог идёт туда же, скрипт его просто не читает:
 *   T<unix>\n — unix-время минуты, которая начнётся по синхробайту;
 *   S         — синхробайт: «минута началась прямо сейчас»;
 *   D / M     — переключить формат (по умолчанию DCF77).
 *
 * Оба формата кодируют минуту, СЛЕДУЮЩУЮ за текущей, и оба получают
 * жёстко «зимнее» время без переходов: станция покажет ровно то
 * локальное время, которое мы передали.
 */

#include <string.h>
#include <time.h>

#include <zephyr/device.h>
#include <zephyr/drivers/pwm.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(radioclock, LOG_LEVEL_INF);

/* периоды несущей, нс */
#define PERIOD_DCF77_NS (1000000000U / 77500U)
#define PERIOD_MSF_NS   (1000000000U / 60000U)

enum tx_format { FMT_DCF77, FMT_MSF };

/* несущая — пинmux в overlay, период из DTS = 77,5 кГц */
static const struct pwm_dt_spec carrier = PWM_DT_SPEC_GET(DT_NODELABEL(dcf_carrier));

/* USB Serial/JTAG: сюда приходят команды от скрипта (лог остаётся на UART0) */
static const struct device *const cmd_uart = DEVICE_DT_GET(DT_NODELABEL(usb_serial));

/* --- состояние --- */

static enum tx_format format = FMT_DCF77;
static volatile enum tx_format format_req = FMT_DCF77; /* запрос из UART */
static uint32_t carrier_period_ns = PERIOD_DCF77_NS;

/* время, кодируемое в текущем кадре (выравнено по минуте) */
static int64_t frame_time;
/* unix-время из команды T<unix> */
static int64_t pending_minute;
static bool pending_valid;
static volatile bool just_synced;

/* длительность провала несущей в начале каждой секунды, мс (0 = без провала) */
static uint16_t frame_dip[60];

static K_SEM_DEFINE(sec_sem, 0, 1);

static void sec_tick(struct k_timer *timer)
{
	ARG_UNUSED(timer);
	k_sem_give(&sec_sem);
}

K_TIMER_DEFINE(sec_timer, sec_tick, NULL);

static int64_t get_frame_time(void)
{
	unsigned int key = irq_lock();
	int64_t t = frame_time;

	irq_unlock(key);
	return t;
}

static void set_frame_time(int64_t t)
{
	unsigned int key = irq_lock();

	frame_time = t;
	irq_unlock(key);
}

/* --- DCF77 --- */

/* n бит числа, младшим вперёд; возвращает их XOR (чётность) */
static int put_bits_lsb(uint8_t *bits, int pos, int value, int n)
{
	int parity = 0;

	for (int i = 0; i < n; i++) {
		int b = (value >> i) & 1;

		bits[pos + i] = b;
		parity ^= b;
	}
	return parity;
}

static int put_bcd_lsb(uint8_t *bits, int pos, int value, int unit_bits, int ten_bits)
{
	int parity = put_bits_lsb(bits, pos, value % 10, unit_bits);

	parity ^= put_bits_lsb(bits, pos + unit_bits, value / 10, ten_bits);
	return parity;
}

/* Кадр DCF77: 59 бит (секунды 0..58), время — следующая минута */
static void build_dcf77(int64_t when)
{
	struct tm tm;
	uint8_t bits[59];

	memset(bits, 0, sizeof(bits));
	gmtime_r(&when, &tm);

	/* бит 0 = 0: маркер начала минуты */
	/* биты 1..14: погода/служебные — нули */
	/* бит 15 (R) = 0: штатная работа */
	/* бит 16 (A1) = 0: переходов на летнее время не предвидится, никогда */
	/* бит 17 (Z2) = 0, бит 18 (Z1) = 1: жёстко CET («зимнее» немецкое) */
	bits[18] = 1;
	/* бит 19 (A2) = 0: високосной секунды нет */
	bits[20] = 1; /* бит достоверности времени */

	bits[28] = put_bcd_lsb(bits, 21, tm.tm_min, 4, 3);  /* P1: минуты */
	bits[35] = put_bcd_lsb(bits, 29, tm.tm_hour, 4, 2); /* P2: часы */

	int p3 = put_bcd_lsb(bits, 36, tm.tm_mday, 4, 2);

	/* день недели: 1=пн .. 7=вс */
	p3 ^= put_bits_lsb(bits, 42, tm.tm_wday == 0 ? 7 : tm.tm_wday, 3);
	p3 ^= put_bcd_lsb(bits, 45, tm.tm_mon + 1, 4, 1);
	p3 ^= put_bcd_lsb(bits, 50, (tm.tm_year + 1900) % 100, 4, 4);
	bits[58] = p3; /* P3: дата */

	for (int i = 0; i < 59; i++) {
		frame_dip[i] = bits[i] ? 200 : 100;
	}
	frame_dip[59] = 0; /* секунда 59 без провала — маркер минуты */
}

/* --- MSF --- */

/* n бит числа, СТАРШИМ вперёд (в MSF так); возвращает XOR битов */
static int put_bits_msb(uint8_t *bits, int pos, int value, int n)
{
	int parity = 0;

	for (int i = 0; i < n; i++) {
		int b = (value >> (n - 1 - i)) & 1;

		bits[pos + i] = b;
		parity ^= b;
	}
	return parity;
}

/*
 * Кадр MSF: 60 секунд, по два бита (A и B) в секунду.
 * DUT1 = 0 (биты 01B..16B нули), летнее время выключено (53B, 58B — нули).
 * Чётности 54B..57B — НЕчётные (odd parity).
 */
static void build_msf(int64_t when)
{
	struct tm tm;
	uint8_t a[60], b[60];

	memset(a, 0, sizeof(a));
	memset(b, 0, sizeof(b));
	gmtime_r(&when, &tm);

	/* 01A..16A = 0 (DUT1 кодируется в B, а он у нас 0) */

	int year = (tm.tm_year + 1900) % 100;
	int py = put_bits_msb(a, 17, year / 10, 4) ^   /* 17A..20A: десятки года */
		 put_bits_msb(a, 21, year % 10, 4);     /* 21A..24A: единицы года */

	int pmd = put_bits_msb(a, 25, (tm.tm_mon + 1) / 10, 1) ^ /* 25A: десятки мес. */
		  put_bits_msb(a, 26, (tm.tm_mon + 1) % 10, 4) ^ /* 26A..29A */
		  put_bits_msb(a, 30, tm.tm_mday / 10, 2) ^      /* 30A..31A */
		  put_bits_msb(a, 32, tm.tm_mday % 10, 4);       /* 32A..35A */

	/* день недели: воскресенье = 0 — совпадает с tm_wday */
	int pdow = put_bits_msb(a, 36, tm.tm_wday, 3);  /* 36A..38A */

	int ptm = put_bits_msb(a, 39, tm.tm_hour / 10, 2) ^ /* 39A..40A */
		  put_bits_msb(a, 41, tm.tm_hour % 10, 4) ^ /* 41A..44A */
		  put_bits_msb(a, 45, tm.tm_min / 10, 3) ^  /* 45A..47A */
		  put_bits_msb(a, 48, tm.tm_min % 10, 4);   /* 48A..51A */

	/* 52A..59A: фиксированный хвост 01111110 */
	a[53] = a[54] = a[55] = a[56] = a[57] = a[58] = 1;

	/* нечётные чётности */
	b[54] = py ^ 1;   /* год (17A..24A) */
	b[55] = pmd ^ 1;  /* месяц+день (25A..35A) */
	b[56] = pdow ^ 1; /* день недели (36A..38A) */
	b[57] = ptm ^ 1;  /* время (39A..51A) */
	/* 53B = 0 (нет предупреждения), 58B = 0 (зимнее время) */

	frame_dip[0] = 500; /* маркер минуты */
	for (int i = 1; i < 60; i++) {
		frame_dip[i] = 100 + a[i] * 100 + b[i] * 100;
	}
}

static void build_frame(int64_t when)
{
	if (format == FMT_MSF) {
		build_msf(when);
	} else {
		build_dcf77(when);
	}
}

/* --- приём команд из UART --- */

static void handle_byte(uint8_t c)
{
	static bool in_t;
	static int64_t acc;

	if (c == 'T') {
		in_t = true;
		acc = 0;
		return;
	}

	if (in_t) {
		if (c >= '0' && c <= '9') {
			acc = acc * 10 + (c - '0');
			return;
		}
		in_t = false;
		if ((c == '\n' || c == '\r') && acc > 0) {
			pending_minute = acc;
			pending_valid = true;
		}
		return;
	}

	switch (c) {
	case 'M':
		format_req = FMT_MSF;
		break;
	case 'D':
		format_req = FMT_DCF77;
		break;
	case 'S':
		if (pending_valid) {
			/* кадр, стартующий этой минутой, кодирует СЛЕДУЮЩУЮ минуту */
			set_frame_time(pending_minute + 60);
			just_synced = true;

			/* перезапускаем секундную сетку от этого момента */
			k_timer_stop(&sec_timer);
			k_timer_start(&sec_timer, K_SECONDS(1), K_SECONDS(1));
			k_sem_reset(&sec_sem);
			k_sem_give(&sec_sem); /* нулевая секунда начинается немедленно */
		}
		break;
	}
}

static void uart_isr(const struct device *dev, void *user_data)
{
	ARG_UNUSED(user_data);

	uart_irq_update(dev);
	while (uart_irq_is_pending(dev)) {
		if (uart_irq_rx_ready(dev)) {
			uint8_t buf[64];
			int len = uart_fifo_read(dev, buf, sizeof(buf));

			for (int i = 0; i < len; i++) {
				handle_byte(buf[i]);
			}
		}
		uart_irq_update(dev);
	}
}

/* --- передающий цикл --- */

static void carrier_on(void)
{
	pwm_set_pulse_dt(&carrier, carrier_period_ns / 2);
}

static void carrier_off(void)
{
	pwm_set_pulse_dt(&carrier, 0);
}

static void tx_loop(void)
{
	int sec_idx = 0;

	for (;;) {
		k_sem_take(&sec_sem, K_FOREVER);

		if (format_req != format) {
			format = format_req;
			carrier_period_ns = (format == FMT_MSF) ? PERIOD_MSF_NS
								: PERIOD_DCF77_NS;
			pwm_set_dt(&carrier, carrier_period_ns, carrier_period_ns / 2);
			build_frame(get_frame_time());
			LOG_INF("формат: %s", format == FMT_MSF ? "MSF 60 кГц"
								: "DCF77 77,5 кГц");
		}

		if (just_synced) {
			just_synced = false;
			sec_idx = 0;
			build_frame(get_frame_time());
			LOG_INF("sync: кадр на unix=%lld", get_frame_time());
		} else if (++sec_idx == 60) {
			/* минута прошла без синхронизации — едем дальше сами */
			sec_idx = 0;
			set_frame_time(get_frame_time() + 60);
			build_frame(get_frame_time());
		}

		if (frame_dip[sec_idx] > 0) {
			carrier_off();
			k_msleep(frame_dip[sec_idx]);
			carrier_on();
		}
	}
}

int main(void)
{
	int ret;

	if (!pwm_is_ready_dt(&carrier)) {
		LOG_ERR("PWM (LEDC) не готов");
		return 0;
	}

	/* сразу включаем несущую, заполнение 50% */
	ret = pwm_set_dt(&carrier, carrier_period_ns, carrier_period_ns / 2);
	if (ret) {
		LOG_ERR("pwm_set_dt: %d", ret);
		return 0;
	}

	if (!device_is_ready(cmd_uart)) {
		LOG_ERR("UART не готов");
		return 0;
	}

	uart_irq_callback_set(cmd_uart, uart_isr);
	uart_irq_rx_enable(cmd_uart);

	LOG_INF("Передатчик запущен (DCF77), жду T/S по UART");

	tx_loop();
	return 0;
}
