#include <zephyr/kernel.h>
#include <zephyr/drivers/pwm.h>
#include <zephyr/net/socket.h>
#include <zephyr/net/net_if.h>
#include <zephyr/sys/printk.h>
#include <soc.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TIM_CLK_MHZ   108   /* APB1 timers: TIM2, TIM3, TIM4 */
#define TIM1_CLK_MHZ  216   /* APB2 timer:  TIM1             */
#define T4(ns) (((ns) * TIM_CLK_MHZ  + 500) / 1000)
#define T1(ns) (((ns) * TIM1_CLK_MHZ + 500) / 1000)
#define CMD_PORT 5006

static const struct pwm_dt_spec osc = PWM_DT_SPEC_GET(DT_PATH(zephyr_user));

static struct {
	uint32_t n, delay_ns, width_ns, k;
	bool running;
} cfg = { 10, 300, 200, 3, true };

/* ---------- apply settings (preload registers: change at end of cycle) ---------- */
static void apply_divider(void)
{
	TIM2->ARR = cfg.n - 1;
}

static void apply_pulses(void)
{
	uint32_t d4 = T4(cfg.delay_ns), w4 = T4(cfg.width_ns);
	TIM4->CCR4 = d4;
	TIM4->ARR  = d4 + w4;

	TIM1->CCR1 = T1(cfg.delay_ns);
	TIM1->CCR2 = T1(cfg.delay_ns + cfg.width_ns);
	TIM1->RCR  = cfg.k - 1;
}

/* ---------- software trigger: TIM2 update interrupt toggles PF13 (D7) ---------- */
static void tim2_isr(const void *arg)
{
	ARG_UNUSED(arg);
	TIM2->SR = ~TIM_SR_UIF;                 /* clear the interrupt flag */
	GPIOF->BSRR = (1u << 13);               /* D7 high */
	for (volatile int i = 0; i < 10; i++) { }
	GPIOF->BSRR = (1u << (13 + 16));        /* D7 low  */
}

static void sw_trigger_init(void)
{
	RCC->AHB1ENR |= RCC_AHB1ENR_GPIOFEN;
	GPIOF->MODER   = (GPIOF->MODER & ~(3u << 26)) | (1u << 26);  /* PF13 output */
	GPIOF->OSPEEDR |= (3u << 26);
	IRQ_CONNECT(TIM2_IRQn, 0, tim2_isr, NULL, 0);
	irq_enable(TIM2_IRQn);
	TIM2->DIER |= TIM_DIER_UIE;             /* interrupt on every divider overflow */
}

/* ---------- one-time timer setup ---------- */
static void timers_init(void)
{
	pwm_set_dt(&osc, PWM_NSEC(1000), PWM_NSEC(200));                  /* TIM3: 1 MHz osc */
	TIM3->CR2 = (TIM3->CR2 & ~TIM_CR2_MMS) | (2u << TIM_CR2_MMS_Pos); /* TRGO = update  */

	/* GPIO: PD15 AF2 (TIM4_CH4, D9), PE9 AF1 (TIM1_CH1, D6) */
	RCC->AHB1ENR |= RCC_AHB1ENR_GPIODEN | RCC_AHB1ENR_GPIOEEN;
	GPIOD->MODER   = (GPIOD->MODER & ~(3u << 30)) | (2u << 30);
	GPIOD->OSPEEDR |= (3u << 30);
	GPIOD->AFR[1]  = (GPIOD->AFR[1] & ~(0xFu << 28)) | (2u << 28);
	GPIOE->MODER   = (GPIOE->MODER & ~(3u << 18)) | (2u << 18);
	GPIOE->OSPEEDR |= (3u << 18);
	GPIOE->AFR[1]  = (GPIOE->AFR[1] & ~(0xFu << 4)) | (1u << 4);

	RCC->APB1ENR |= RCC_APB1ENR_TIM2EN | RCC_APB1ENR_TIM4EN;
	RCC->APB2ENR |= RCC_APB2ENR_TIM1EN;

	/* TIM4: one-pulse delayed trigger, started by TIM2 TRGO (ITR1) */
	TIM4->CR1   = TIM_CR1_OPM | TIM_CR1_ARPE;
	TIM4->PSC   = 0;
	TIM4->CCMR2 = (7u << TIM_CCMR2_OC4M_Pos) | TIM_CCMR2_OC4PE;      /* PWM mode 2 */
	TIM4->CCER  = TIM_CCER_CC4E;
	TIM4->SMCR  = (1u << TIM_SMCR_TS_Pos) | (6u << TIM_SMCR_SMS_Pos);

	/* TIM1: k-pulse burst, started by TIM2 TRGO (ITR1) */
	TIM1->CR1   = TIM_CR1_OPM | TIM_CR1_ARPE;
	TIM1->PSC   = 0;
	TIM1->ARR   = TIM1_CLK_MHZ - 1;                                  /* 1 us period */
	TIM1->CCMR1 = TIM_CCMR1_OC1M_3 | (5u << TIM_CCMR1_OC1M_Pos)      /* combined PWM 2 */
		    | (6u << TIM_CCMR1_OC2M_Pos)
		    | TIM_CCMR1_OC1PE | TIM_CCMR1_OC2PE;
	TIM1->CCER  = TIM_CCER_CC1E;
	TIM1->BDTR  = TIM_BDTR_MOE;
	TIM1->SMCR  = (1u << TIM_SMCR_TS_Pos) | (6u << TIM_SMCR_SMS_Pos);

	apply_pulses();
	TIM4->EGR = TIM_EGR_UG; TIM4->SR = 0;
	TIM1->EGR = TIM_EGR_UG; TIM1->SR = 0;

	/* TIM2: divider, counts TIM3 TRGO (ITR2), TRGO on overflow */
	TIM2->CR1  = TIM_CR1_ARPE;
	TIM2->PSC  = 0;
	TIM2->CNT  = 0;
	TIM2->SMCR = (2u << TIM_SMCR_TS_Pos) | (7u << TIM_SMCR_SMS_Pos);
	TIM2->CR2  = (2u << TIM_CR2_MMS_Pos);
	apply_divider();
	TIM2->EGR  = TIM_EGR_UG; TIM2->SR = 0;
	TIM2->CR1 |= TIM_CR1_CEN;
}

/* ---------- commands ---------- */
static int status(char *r, size_t len)
{
	uint32_t f = 1000000 / cfg.n;
	return snprintf(r, len, "OK div=%u (%u Hz) delay=%u ns width=%u ns burst=%u %s\n",
			cfg.n, f, cfg.delay_ns, cfg.width_ns, cfg.k,
			cfg.running ? "RUNNING" : "STOPPED");
}

static int handle(char *cmd, char *r, size_t len)
{
	char *nl = strpbrk(cmd, "\r\n");
	if (nl) *nl = '\0';
	char *arg = strchr(cmd, ' ');
	long v = 0;
	if (arg) { *arg++ = '\0'; v = strtol(arg, NULL, 10); }

	if (!strcmp(cmd, "div")) {
		if (!arg || v < 2 || v > 1000000) return snprintf(r, len, "ERR div 2..1000000\n");
		cfg.n = v; apply_divider();
	} else if (!strcmp(cmd, "delay")) {
		if (!arg || v < 0 || v > 800 || v + cfg.width_ns > 950)
			return snprintf(r, len, "ERR delay 0..800 ns, delay+width <= 950\n");
		cfg.delay_ns = v; apply_pulses();
	} else if (!strcmp(cmd, "width")) {
		if (!arg || v < 20 || v > 500 || cfg.delay_ns + v > 950)
			return snprintf(r, len, "ERR width 20..500 ns, delay+width <= 950\n");
		cfg.width_ns = v; apply_pulses();
	} else if (!strcmp(cmd, "burst")) {
		if (!arg || v < 1 || v > 100 || (uint32_t)v >= cfg.n)
			return snprintf(r, len, "ERR burst 1..100 and < div\n");
		cfg.k = v; apply_pulses();
	} else if (!strcmp(cmd, "stop")) {
		TIM2->CR1 &= ~TIM_CR1_CEN; cfg.running = false;
	} else if (!strcmp(cmd, "start")) {
		TIM2->CR1 |= TIM_CR1_CEN;  cfg.running = true;
	} else if (strcmp(cmd, "status")) {
		return snprintf(r, len, "ERR unknown '%s' (div, delay, width, burst, start, stop, status)\n", cmd);
	}
	return status(r, len);
}

/* ---------- main ---------- */
int main(void)
{
	if (!pwm_is_ready_dt(&osc)) { printk("PWM not ready\n"); return 0; }

	timers_init();
	sw_trigger_init();          /* after timers_init: TIM2 clock must be on */
	printk("timing simulator running: osc D12, trigger D9, burst D6, sw trigger D7\n");

	struct net_if *iface = net_if_get_default();
	while (!net_if_is_up(iface) || !net_if_is_carrier_ok(iface)) k_sleep(K_MSEC(50));
	k_sleep(K_MSEC(200));

	int s = zsock_socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	struct sockaddr_in me = { .sin_family = AF_INET, .sin_port = htons(CMD_PORT) };
	if (s < 0 || zsock_bind(s, (struct sockaddr *)&me, sizeof(me)) < 0) {
		printk("socket error %d\n", errno); return 0;
	}
	printk("commands on UDP port %d\n", CMD_PORT);

	char rx[64], tx[128];
	while (1) {
		struct sockaddr_in from; socklen_t fl = sizeof(from);
		int n = zsock_recvfrom(s, rx, sizeof(rx) - 1, 0, (struct sockaddr *)&from, &fl);
		if (n <= 0) continue;
		rx[n] = '\0';
		int m = handle(rx, tx, sizeof(tx));
		zsock_sendto(s, tx, m, 0, (struct sockaddr *)&from, fl);
	}
}
