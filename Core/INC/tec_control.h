/**
 * @file tec_control.h
 * @brief TEC control task (QuarkTS periodic task).
 *
 * Cold-side temperature control + feedforward + fault protection.
 * The TEC current command (0..100 %) is emitted through the MCP4725 DAC into the
 * power-stage control window; the heatsink fan is decoupled and follows the
 * hot-side temperature instead:
 *   - Controlled variable: COLD side (sdm_mc) - PID feedback + dew-point guard
 *   - Hot side: protection only (danger shutdown, warning, fan ramp) - never
 *     enters the PID error
 *   - Ambient (env_mc): target compensation + common-mode feedforward
 *   - Dynamic target: base + env compensation - SoC compensation (cold-side)
 *   - PID main loop: TecPid_Update() with the cold-side temperature
 *   - Feedforward (optional, NV_TEC_FF_ENABLE): common-mode ambient-target
 *     term only - the former TEC-current term was removed (positive feedback,
 *     loop gain >1 inside the FF band); TEC current is protection-only now
 *   - Fault protection: overtemp full-speed/shutdown, overcurrent cutoff,
 *     fan fault alarm, dew-point minimum-output hold + target floor,
 *     EN anti-hiccup deadband (deep light load drops TEC_VEN)
 *
 * All tunable parameters (PID gains, targets, thresholds, DAC window, fan ramp,
 * sensor scale) live in NVRAM (nv_params.h) and are snapshotted at
 * TecControl_Init() time - there are no tunable macros. Edit them over the I2C
 * parameter window (0x40.., see tres_i2c_slave.h) and save, or via the host
 * command SAVE_PARAMS.
 *
 * A change made over that window takes effect from the NEXT control cycle: the
 * task watches NvParams_GetCacheGeneration() and re-reads the table whenever it
 * moves, so no reboot is needed. Two values are deliberately exempt and stay at
 * their boot-time setting until the MCU is restarted:
 *   - NV_TEC_CONTROL_PERIOD_MS - it defines the running QuarkTS schedule and
 *     normalizes the PID's ki/kd, so it cannot follow a mid-run write;
 *   - NV_TEC_PID_*_Q16 - applied when the gain VALUES change, because
 *     re-applying them clears the PID integrator and history. A write to any
 *     other slot does not disturb the controller.
 * PID gains edited over the window are therefore picked up live (with a
 * deliberate integrator reset); the control period needs a reboot.
 *
 * Dependencies (already implemented):
 *   - AHT20_Get_LastTempMilliCelsius() - environment temperature
 *   - Studio_ADC1_ReadHotMilliCelsius() - TEC hot-side temperature
 *   - Studio_ADC1_ReadCurrentMilliamp(&ma) - TEC current (reports sample
 *     validity: 0 = ADC timeout, the overcurrent guard must not run blind)
 *   - Fan_Get_LastRPM() - fan speed
 *   - TRES_I2C_Slave_GetSdm845TempMilliC() - SDM845 SoC temperature
 *   - TecPid_* - PID controller
 *   - MCP4725_* - DAC actuator (TEC current command, soft-I2C)
 *   - Fan_SetDutyPercent() - fan PWM control (heatsink, decoupled)
 *   - TEC_VEN (PA12) - TEC enable pin
 */
#ifndef __TEC_CONTROL_H__
#define __TEC_CONTROL_H__

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Alarm flags (bitmask) - informational, not tunable. */
#define TEC_ALARM_NONE              0x00
#define TEC_ALARM_OVERTEMP          0x01  /* hot-side > danger, TEC disabled   */
#define TEC_ALARM_HOT_WARNING       0x02  /* hot-side > overtemp, fan full-speed */
#define TEC_ALARM_OVERCURRENT       0x04  /* TEC current > danger, drive cut    */
#define TEC_ALARM_FAN_FAULT         0x08  /* fan RPM < min with duty > min     */
#define TEC_ALARM_THERMAL_WAIT      0x10  /* ambient precheck: TEC held off    */
#define TEC_ALARM_DEWPOINT          0x20  /* cold side < dew point + margin,
                                             minimum cooling held (not a condensation guarantee) */
#define TEC_ALARM_DAC_FAULT         0x40  /* MCP4725 write failed: commanded duty
                                             not applied (mis-actuation)        */
#define TEC_ALARM_SENSOR            0x80  /* temperature/current source invalid:
                                             NTC open/short, ADC timeout - TEC
                                             driven to a safe state               */

/* Bench/build switch: compile out the tachometer stall detection entirely.
 * When no fan is fitted (bench bring-up, no tach pulses -> RPM always 0),
 * the stall logic would latch TEC_ALARM_FAN_FAULT and the sustained-stall
 * interlock would permanently block the first-enable path. Set to 0 to
 * disable FAN_FAULT detection, the stall cut and the spool-up grace timer;
 * the fan PWM itself (hot-side ramp) is unaffected.
 *
 * Default 0: this build checks fan health outside the firmware. Enabling the
 * interlock without a tach wired makes RPM read 0 forever, which latches
 * FAN_FAULT and holds the TEC off permanently (the clear condition needs
 * RPM >= NV_TEC_FAN_MIN_RPM, which never arrives). Set to 1 on a board with a
 * tach, after confirming the 30 % duty speed clears NV_TEC_FAN_MIN_RPM. */
#ifndef TEC_FAN_FAULT_ENABLE
#define TEC_FAN_FAULT_ENABLE        (0u)
#endif
#if (TEC_FAN_FAULT_ENABLE != 0) && (TEC_FAN_FAULT_ENABLE != 1)
#error "TEC_FAN_FAULT_ENABLE must be 0 or 1"
#endif

/**
 * @brief Initialize the TEC control task.
 *
 * Snapshots the NVRAM parameter table (nv_params.h), then creates a QuarkTS
 * periodic task (period from NVRAM, default 1 s, qLowest_Priority) that:
 *   1. Reads all temperature/current getters
 *   2. Computes the dynamic target temperature (cold side)
 *   3. Checks fault conditions (dew point, overtemp, overcurrent, thermal gate)
 *   4. Runs PID control on the cold side
 *   5. Adds feedforward compensation
 *   6. Outputs TEC duty to the MCP4725 DAC; fan duty from hot-side temperature
 *
 * Call after Fan_Task_Init(), AHT20_Task_Init() and MCP4725_Init().
 */
void TecControl_Init(void);

/**
 * @brief Get current alarm flags.
 * @return Bitmask of active alarms (TEC_ALARM_*).
 */
uint8_t TecControl_GetAlarm(void);

/**
 * @brief Clear alarm flags.
 */
void TecControl_ClearAlarm(void);

/**
 * @brief Current TEC current command (0..100 % of the DAC control window).
 * @return Last duty written to the MCP4725 this control cycle.
 */
uint8_t TecControl_GetDacPercent(void);

/**
 * @brief Last hot-side (heatsink) temperature measured by the TEC task.
 * @return Temperature in milli-degC; 0 before the first control cycle.
 */
int32_t TecControl_GetHotMilliCelsius(void);

/**
 * @brief Last cold-side (controlled device) temperature measured by the TEC task.
 * @return Temperature in milli-degC; 0 before the first control cycle.
 */
int32_t TecControl_GetColdMilliCelsius(void);

#ifdef __cplusplus
}
#endif

#endif /* __TEC_CONTROL_H__ */
