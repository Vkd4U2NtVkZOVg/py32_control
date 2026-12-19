/**
 * @file fan.h
 * @brief Four-wire fan PWM control and tachometer.
 *
 * The fan PWM is driven exclusively by the PY32 (TIM3 CH2); the hardware
 * no longer routes it to the SDM845 side (the FAN_CH_SW channel switch was
 * removed). Fan_SetDutyPercent() writes the TIM3 CH2 compare value directly
 * and always reaches the fan.
 *
 * Fan_SetDutyPercent() applies a rate-limited soft ramp on top of the raw
 * compare write: a requested duty is slewed toward the target at no more
 * than FAN_RAMP_MAX_PCT_PER_S per second, using the 1 kHz QOS_Tick_Get()
 * time base. EVERY call is rate-limited (no first-call / long-gap jump), so
 * the TEC hot-side ramp reaches the fan through the same smooth ramp at any
 * control period instead of an audible step.
 *
 * Fan_SetDutyPercentImmediate() bypasses the slew and lands the requested
 * duty in this call. It is reserved for the paths where the full airflow is
 * the point right now: the TEC protection paths (overtemp, invalid sensor,
 * overcurrent, stalled fan) and the power-up thermal precheck, which commands
 * 100 % unconditionally as soon as it is entered and drops straight back to
 * the base airflow when it passes (no slow ramp-down). Through the soft ramp
 * those demands would crawl up/down at FAN_RAMP_MAX_PCT_PER_S (2 %/s:
 * 30 -> 100 % takes ~35 s) exactly when they must not wait.
 *
 * Fan power rail and duty floor:
 *  - Fan_Init() only powers the rail (FAN_PWR_EN, active-high). The fan's
 *    driver accepts any duty as soon as the rail is up, so there is NO
 *    start-up kick and no blocking delay: the boot sequence is not delayed
 *    and the pin stays at 0 % until something commands a duty.
 *  - The fan must NEVER be commanded below the base airflow from
 *    NV_TEC_FAN_DUTY_BASE. That floor lives here, not at the call sites:
 *    Fan_SetMinDutyPercent() is refreshed from NVRAM whenever the TEC
 *    parameters load (TecControl_Init() also uses it to lift the pin off 0 %
 *    for the first time), and every duty writer clamps to it, so no path
 *    (TEC ramp, protection, boot FSM, a future caller) can stop the fan by
 *    accident. 0 % is therefore unreachable through the duty API - only
 *    Fan_SetEnabled(0), which nothing in the firmware calls, parks the pin.
 */
#ifndef __FAN_H__
#define __FAN_H__

#include <stdint.h>
#include "main.h"
#include "gpio.h"
#include "tim.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef FAN_TACH_PULSES_PER_REV
#define FAN_TACH_PULSES_PER_REV  (2U)
#endif
#ifndef FAN_PWM_FREQUENCY_HZ
#define FAN_PWM_FREQUENCY_HZ      (25000UL)
#endif
#ifndef FAN_TIMER_CLOCK_HZ
#define FAN_TIMER_CLOCK_HZ        (32000000UL)
#endif
/* Soft-ramp rate limit: the fan duty slews toward the requested value at no
 * more than this many percent per second. 2 %/s moves 2..100 % in ~48 s,
 * which is smooth enough to remove audible steps in the normal hot-side ramp.
 * The protection paths do NOT rely on it - they use the immediate writer. */
#ifndef FAN_RAMP_MAX_PCT_PER_S
#define FAN_RAMP_MAX_PCT_PER_S    (2u)
#endif
/* Fan power-enable polarity. The current board drives a high-side switch:
 * FAN_PWR_EN high = rail on. On an inverting board set this to 0. */
#ifndef FAN_PWR_ACTIVE_HIGH
#define FAN_PWR_ACTIVE_HIGH       (1u)
#endif

void Fan_Init(void);
void Fan_SetEnabled(uint8_t enabled);
/** Lowest duty any writer may command (the NVRAM base airflow). */
void Fan_SetMinDutyPercent(uint8_t pct);
uint8_t Fan_GetMinDutyPercent(void);
void Fan_SetDutyPercent(uint8_t duty_percent);
void Fan_SetDutyPercentImmediate(uint8_t duty_percent);
uint8_t Fan_GetDutyPercent(void);

uint32_t Fan_GetTachPulses(void);
void Fan_ClearTachPulses(void);
void Fan_Tach_IRQHandler(void);
void fan_pwr_enable(uint8_t on);
#ifdef __cplusplus
}
#endif
#endif /* __FAN_H__ */