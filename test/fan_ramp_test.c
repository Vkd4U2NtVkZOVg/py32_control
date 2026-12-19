/* Standalone host test for the fan.c PWM soft ramp + startup kick.
 * Built by run_fan_ramp_test.py: it strips the #include lines out of the
 * production fan.c and compiles it against the stubs below, so the exact
 * production Fan_Init()/Fan_SetDutyPercent() logic is what gets asserted.
 */
#include <stdint.h>
#include <stdio.h>
#include <assert.h>

/* ---- production constants (fan.h defaults, kept in sync by the runner) --- */
#define FAN_PWM_FREQUENCY_HZ      (25000UL)
#define FAN_TIMER_CLOCK_HZ        (32000000UL)
/* The slew rate is a TUNING that lives in Core/INC/fan.h. The runner extracts
 * it from there and defines it before this file, so the assertions below
 * follow the production value instead of pinning one - retuning the rate must
 * not turn this regression red (it must only fail if fan.c stops honouring
 * the rate). The fallback keeps the file self-describing when compiled by
 * hand; it is NOT what the runner uses. */
#ifndef FAN_RAMP_MAX_PCT_PER_S
#define FAN_RAMP_MAX_PCT_PER_S    (30u)
#endif
#define FAN_PWR_ACTIVE_HIGH       (1u)
#define FAN_PWM_PERIOD_TICKS      ((FAN_TIMER_CLOCK_HZ / FAN_PWM_FREQUENCY_HZ) - 1UL)

/* ---- hardware/peripheral stubs ------------------------------------------- */
#define TIM3  ((void *)0)
#define LL_EXTI_LINE_3 0x8u
#define LL_TIM_CHANNEL_CH2 2u
#define FAN_PWR_EN_Port ((void *)0)
#define FAN_PWR_EN_Pin  0x800u
static uint32_t s_compare;                 /* TIM3 CH2 compare written by fan.c */
static uint32_t s_tick;                    /* fake 1 kHz qport_tick */
static int      s_exti3;
static uint32_t s_autoreload, s_cc_enabled, s_counter_enabled;
static uint32_t s_pwr_en;                  /* FAN_PWR_EN level (1 = rail on)  */
static uint32_t s_delay_ms;                /* last LL_mDelay() request        */
static uint32_t __get_PRIMASK(void) { return 0u; }
static void __disable_irq(void) {}
static void __set_PRIMASK(uint32_t m) { (void)m; }
static void LL_TIM_SetAutoReload(void *t, uint32_t v) { (void)t; s_autoreload = v; }
static void LL_TIM_OC_SetCompareCH2(void *t, uint32_t v) { (void)t; s_compare = v; }
static void LL_TIM_CC_EnableChannel(void *t, uint32_t c) { (void)t; s_cc_enabled = c; }
static void LL_TIM_EnableCounter(void *t) { (void)t; s_counter_enabled = 1u; }
static int  LL_EXTI_IsActiveFlag(uint32_t l) { return (s_exti3 & (int)l) != 0; }
static void LL_EXTI_ClearFlag(uint32_t l) { s_exti3 &= ~(int)l; }
static void LL_GPIO_SetOutputPin(void *p, uint32_t pin) { (void)p; (void)pin; s_pwr_en = 1u; }
static void LL_GPIO_ResetOutputPin(void *p, uint32_t pin) { (void)p; (void)pin; s_pwr_en = 0u; }
static void LL_mDelay(uint32_t ms) { s_delay_ms = ms; }

/* ---- qport stub: the only real dependency fan.c needs -------------------- */
uint32_t QOS_Tick_Get(void) { return s_tick; }

#include "fan_impl.inc"    /* fan.c with #include lines stripped by the runner */

static uint32_t expected_compare(uint32_t duty)
{
    uint32_t c = ((FAN_PWM_PERIOD_TICKS + 1UL) * duty) / 100UL;
    if (c > FAN_PWM_PERIOD_TICKS) c = FAN_PWM_PERIOD_TICKS;
    return c;
}

/* One 500 ms control cycle's worth of slew, derived from the production rate
 * limit. fan.c floors the step at 1 % so even a very slow rate still moves. */
static uint32_t slew_step_ms(uint32_t ms)
{
    uint32_t step = ((uint32_t)FAN_RAMP_MAX_PCT_PER_S * ms) / 1000u;
    return (step < 1u) ? 1u : step;
}

/* The duty one rate-limited call after `ms` elapsed moves from `from` toward
 * `to` - the same arithmetic Fan_SetDutyPercent() applies, including landing
 * exactly on the target instead of stepping past it. */
static uint32_t slew_after_ms(uint32_t from, uint32_t to, uint32_t ms)
{
    uint32_t step = slew_step_ms(ms);

    if (to > from) {
        return ((from + step) > to) ? to : (from + step);
    }
    if (to < from) {
        return ((from - step) < to) ? to : (from - step);
    }
    return from;
}

static uint32_t slew_after_500ms(uint32_t from, uint32_t to)
{
    return slew_after_ms(from, to, 500u);
}

int main(void)
{
    /* Gross-typo guard only. The rate is a tuning, so this must not pin it:
     * the physically useful bracket for a 2 % duty deadband is ~1.2..2.5 %/s,
     * and anything near 30 %/s is "no effective limit" for a 2 % step. */
    assert((FAN_RAMP_MAX_PCT_PER_S >= 1u) && (FAN_RAMP_MAX_PCT_PER_S <= 60u));

    /* Fan_Init() only powers the rail: no start-up kick, no blocking delay.
     * The pin stays at 0 % until something commands a duty. */
    Fan_Init();
    assert(s_autoreload == FAN_PWM_PERIOD_TICKS);
    assert(s_pwr_en == 1);                        /* rail powered            */
    assert(s_compare == 0u);                      /* no kick: pin at 0 %     */
    assert(s_delay_ms == 0u);                     /* boot not delayed        */

    /* TecControl_Init() publishes the NVRAM base airflow as the duty floor,
     * which lifts the pin off 0 % for the first time. */
    Fan_SetMinDutyPercent(30u);
    assert(Fan_GetMinDutyPercent() == 30u);
    assert(s_compare == expected_compare(30u));

    /* A call that asks for the duty already on the pin is a no-op whatever
     * the elapsed time (the ramp is a rate limit, not a forced move); park
     * the floor at 0 for the ordinary slew cases below. */
    s_tick = 600u;
    Fan_SetDutyPercent(30u);
    assert(s_compare == expected_compare(30u));
    Fan_SetMinDutyPercent(0u);

    /* After a long writer gap the ramp budget (elapsed time x rate) covers
     * the whole distance, so 100 % is reached; the descent is rate-limited:
     * every 500 ms call moves by exactly one step of the production rate and
     * the last one lands ON the target instead of stepping past it. The step
     * is derived from FAN_RAMP_MAX_PCT_PER_S (fed from fan.h), so this case
     * tracks the tuning - at 30 %/s it is the classic 85/70/55/40/30 walk, at
     * 2 %/s it is 70 one-percent calls. */
    s_tick += 100000u;
    Fan_SetDutyPercent(100u);
    assert(s_compare == expected_compare(100u));
    {
        uint32_t duty  = 100u;
        uint32_t calls = 0u;

        while (duty > 30u) {
            duty = slew_after_500ms(duty, 30u);
            s_tick += 500u;
            Fan_SetDutyPercent(30u);
            assert(s_compare == expected_compare(duty));
            assert(++calls < 200u);   /* must terminate for any sane rate */
        }
    }
    s_tick += 500u; Fan_SetDutyPercent(30u);
    assert(s_compare == expected_compare(30u));   /* stays at target         */

    /* Small target change (30 -> 32) moves by the bounded step, not a jump. */
    s_tick += 500u; Fan_SetDutyPercent(32u);
    assert(s_compare == expected_compare(slew_after_500ms(30u, 32u)));

    /* A writer at the 1 s NVRAM CONTROL_PERIOD boundary gets the ramp too:
     * a delta of 1000 ms moves by the rate-limited step, never a jump to the
     * target (the gross-typo guard caps the rate at 60 %/s, so 10 -> 100
     * cannot land in one call). */
    Fan_SetDutyPercentImmediate(10u);
    assert(s_compare == expected_compare(10u));
    s_tick += 1000u;
    Fan_SetDutyPercent(100u);
    assert(s_compare == expected_compare(slew_after_ms(10u, 100u, 1000u)));
    assert(s_compare != expected_compare(100u));

    /* Long gap: the elapsed time x rate exceeds the remaining distance, so
     * the rate limit itself lands on the target (no separate jump path). */
    s_tick += 100000u;   /* +100 s */
    Fan_SetDutyPercent(60u);
    assert(s_compare == expected_compare(60u));

    /* Disabled fan: the compare is forced to 0 AND the slew state is
     * re-anchored to 0 (ramp clock restarted), so the pin really is at 0 %
     * while disabled. A later enable ramps from that 0 % at the production
     * rate - the parked time does not count as ramp budget. */
    s_tick += 100000u;                    /* long gap: the ramp reaches 100 % */
    Fan_SetDutyPercent(100u);
    assert(s_compare == expected_compare(100u));
    Fan_SetEnabled(0);
    assert(s_compare == 0u);
    Fan_SetEnabled(1);
    s_tick += 500u;
    Fan_SetDutyPercent(30u);              /* ramps from the re-anchored 0 */
    assert(s_compare == expected_compare(slew_after_500ms(0u, 30u)));

    /* From the re-anchored state the ordinary slew applies again. */
    s_tick += 500u;
    Fan_SetDutyPercent(0u);
    assert(s_compare == expected_compare(slew_after_500ms(slew_after_500ms(0u, 30u), 0u)));

    /* Protection writer: lands in the same call and re-anchors the slew
     * state, so the next normal write ramps from the forced duty (100) and
     * not from the value the ramp held before (15). */
    s_tick += 500u;
    Fan_SetDutyPercentImmediate(100u);
    assert(s_compare == expected_compare(100u));
    s_tick += 500u;
    Fan_SetDutyPercent(40u);
    assert(s_compare == expected_compare(slew_after_500ms(100u, 40u)));

    /* Clamp >100 input to 100. The 1 s gap gives a one-second rate budget,
     * which covers the remaining step left by the previous 500 ms slew - no
     * special jump path involved. */
    s_tick += 1000u;
    Fan_SetDutyPercent(250u);
    assert(s_compare == expected_compare(100u));

    /* Duty floor (NV_TEC_FAN_DUTY_BASE): no writer may stop the fan. Both the
     * ramped and the immediate writer clamp to it, and 0 % is unreachable
     * through the duty API - only Fan_SetEnabled(0) parks the pin. */
    Fan_SetMinDutyPercent(30u);
    assert(Fan_GetMinDutyPercent() == 30u);
    s_tick += 1000u;
    Fan_SetDutyPercent(0u);                 /* target floored to 30, ramped  */
    assert(s_compare == expected_compare(slew_after_ms(100u, 30u, 1000u)));
    s_tick += 1000u;
    Fan_SetDutyPercentImmediate(0u);
    assert(s_compare == expected_compare(30u));           /* floored, not 0  */
    /* Raising the floor while the pin sits below it lifts the pin at once
     * (raising airflow is the safe direction), and the explicit off switch
     * still wins over the floor. */
    s_tick += 1000u;
    Fan_SetDutyPercent(35u);
    Fan_SetMinDutyPercent(60u);
    assert(s_compare == expected_compare(60u));
    Fan_SetEnabled(0);
    assert(s_compare == 0u);
    Fan_SetEnabled(1);
    Fan_SetMinDutyPercent(0u);

    printf("fan ramp tests passed\n");
    return 0;
}
