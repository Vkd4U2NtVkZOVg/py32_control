"""Run production C functions with hardware stubs; no translated algorithms.

Usage: python test/run_boundary_tests.py --cc /path/to/zig cc
"""
import argparse
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def read(name):
    return (ROOT / name).read_text(encoding='utf-8')


def function(source, name):
    match = re.search(r'^.*\b' + name + r'\([^;]*?\)\s*\n\{', source, re.M)
    assert match, name
    end = source.index('\n}', match.end()) + 2
    return source[match.start():end] + '\n'


COMMON = '''
#include <stdint.h>
#include <stddef.h>
#include <limits.h>
#include <assert.h>
#include <string.h>
#include <stdio.h>
static uint32_t tick;
static uint32_t QOS_Tick_Get(void) { return tick; }
static uint32_t __get_PRIMASK(void) { return 0; }
static void __disable_irq(void) {}
static void __set_PRIMASK(uint32_t p) { (void)p; }
'''


def cases():
    yield 'pid_output_tracking', COMMON + read('Drivers/Embedded-PID/src/pid.c') + '\n' + read('Core/SRC/tec_pid.c') + '''
int main(void) {
    TecPid_t pid;
    assert(TecPid_Init(&pid, .01f, .001f, 0, 1, -12000,
                      0, 100, -10, 10, .2f) == 0);
    TecPid_SetSetpoint(&pid, -5000);
    for (int i = 0; i < 100; ++i) TecPid_Update(&pid, -45000);
    assert(TecPid_GetOutput(&pid) == 100);
    TecPid_TrackOutput(&pid, -12000, 12);
    assert(TecPid_GetOutput(&pid) == 12 && pid.last_measure == -12000);
    assert(pid.lpf.lpf.y == 0);
    TecPid_SetSetpoint(&pid, -12000);
    TecPid_Update(&pid, -12000);
    assert(TecPid_GetOutput(&pid) == 12);
    TecPid_TrackOutput(&pid, -12000, 1000);
    assert(TecPid_GetOutput(&pid) == 100);
    TecPid_TrackOutput(&pid, -12000, -1);
    assert(TecPid_GetOutput(&pid) == 0);
}
'''
    yield 'pid_seed_from_measure', COMMON + read('Drivers/Embedded-PID/src/pid.c') + '\n' + read('Core/SRC/tec_pid.c') + '''
int main(void) {
    TecPid_t pid;
    /* No measurement history yet: a "track the dew point" target (200 C) and
     * the first real sample (45 C) look like a step to the incremental P/D
     * terms, which saturate the output for one cycle. Reproduces the hazard
     * the control path must never expose. */
    assert(TecPid_Init(&pid, .01f, .01f, .25f, .5f, 0.0f,
                       0, 100, -25, 25, .33f) == 0);
    TecPid_SetSetpoint(&pid, -200000);
    TecPid_Update(&pid, -45000);
    assert(TecPid_GetOutput(&pid) == 100);
    /* The control path's contract: seed the history from the real measure
     * before the first update. Only the clamped I term may act. */
    assert(TecPid_Init(&pid, .01f, .01f, .25f, .5f, 0.0f,
                       0, 100, -25, 25, .33f) == 0);
    TecPid_SetSetpoint(&pid, -200000);
    TecPid_Reset(&pid, -45000);
    TecPid_Update(&pid, -45000);
    assert(TecPid_GetOutput(&pid) == 0);
}
'''
    src = read('Core/SRC/sdm845_boot.c')
    prefix = COMMON + '#include "sdm845_boot.h"\n' + '''
typedef int qSM_Status_t;
typedef struct { int Signal; void *NextState; } Handler;
typedef Handler *qSM_Handler_t;
#define QSM_SIGNAL_ENTRY 1
#define SDM845_TIMEOUT 2
#define qSM_STATUS_SIGNAL_HANDLED 1
#define qSM_STATUS_EXIT_SUCCESS 0
#define SDM845_BOOT_MAX_RETRIES 3
#define SDM845_T_STAGE5_SETTLE_MS 10000
#define USART2_TXSRC_PY32 0
#define USART2_TXSRC_CH343 1
#define GPIOB 0
#define SOM_BOOTED_Pin 0
/* The stage-1 check reads the pin through the gpio.h port macro, not the GPIOB
 * literal; both name the same port, so the stub maps one onto the other. */
#define SOM_BOOTED_Port GPIOB
static int stBootSuccess, stPwrPress, stStage2Wait, stStage3Wait,
    stStage4Wait, stStage5Wait, stBootReset, stStrapFail;
static struct { uint8_t stateId, retryCount; } s_boot;
static int seen;        /* stage-1 banner latch (and stage 3..5 latches) */
static int som_booted;  /* SOM_BOOTED pin level                          */
static unsigned fan_duty_writes;
static const char SDM845_CMD_ACCOUNT[] = "account";
static const char SDM845_CMD_PASSWORD[] = "password";
static const char SDM845_CMD_AMIXER[] = "amixer";
static int LL_GPIO_IsInputPinSet(int p, int n) { (void)p; (void)n; return som_booted; }
static int Sdm845_Detect_IsStage1Seen(void) { return seen; }
static int Sdm845_Detect_IsBooted(void) { return seen; }
static int Sdm845_Detect_IsStage3Seen(void) { return seen; }
static int Sdm845_Detect_IsStage4Seen(void) { return seen; }
static int Sdm845_Detect_IsStage5Seen(void) { return seen; }
static void Pin_PwrKey(int p) {}
static void Pin_RstKey(int p) {}
static void USART2_SetTxSource(int p) {}
static void Fan_SetEnabled(int on) { (void)on; }
static void Fan_SetDutyPercent(int duty) { (void)duty; ++fan_duty_writes; }
static void Sdm845_Detect_ResetStage345(void) {}
static void sdm845_stage_send(const char *p, size_t n, unsigned ms) {}
static void sdm845_stage_send_retry(void) {}
'''
    functions = ''.join(function(src, 'st_' + state + '_Cb') for state in
                        ('PowerOnWait', 'BootCheck', 'Stage2Wait',
                         'Stage3Wait', 'Stage4Wait', 'Stage5Wait'))
    functions += function(src, 'st_StrapFail_Cb')
    yield 'boot_timeout', prefix + functions + '''
int main(void) {
    qSM_Status_t (*cb[])(qSM_Handler_t) = {st_Stage2Wait_Cb, st_Stage3Wait_Cb,
                                         st_Stage4Wait_Cb, st_Stage5Wait_Cb};
    void *next[] = {&stStage3Wait, &stStage4Wait, &stStage5Wait, &stBootSuccess};
    Handler h = {SDM845_TIMEOUT, NULL};
    for (int i = 0; i < 4; ++i) {
        seen = 0; cb[i](&h); assert(h.NextState == &stStrapFail);
        seen = 1; cb[i](&h); assert(h.NextState == next[i]);
    }
    seen = 0; som_booted = 0; s_boot.retryCount = 0; st_BootCheck_Cb(&h);
    assert(h.NextState == &stBootReset);
    s_boot.retryCount = 3; st_BootCheck_Cb(&h);
    assert(h.NextState == &stStrapFail);
    seen = 1; st_BootCheck_Cb(&h); assert(h.NextState == &stStage2Wait);
    /* Poll branch (Signal is neither ENTRY nor TIMEOUT): SOM_BOOTED high
     * alone satisfies stage 1 immediately - no banner, no waiting out the
     * 15 s timeout. */
    h.Signal = 0; h.NextState = NULL;
    seen = 0; som_booted = 1;
    st_BootCheck_Cb(&h); assert(h.NextState == &stStage2Wait);
    som_booted = 0; h.NextState = NULL;
    st_BootCheck_Cb(&h); assert(h.NextState == NULL);
    /* The timeout delivery keeps the same condition. */
    h.Signal = SDM845_TIMEOUT; som_booted = 1; h.NextState = NULL;
    st_BootCheck_Cb(&h); assert(h.NextState == &stStage2Wait);
    st_PowerOnWait_Cb(&h); assert(h.NextState == &stBootSuccess);
    som_booted = 0; st_PowerOnWait_Cb(&h); assert(h.NextState == &stPwrPress);

    /* STRAP_FAIL must not command the fan: the TEC loop owns it and keeps
     * regulating in this state. A duty write here only went through the slew
     * limiter (15 % at a 500 ms period) and was undone by the next TEC cycle -
     * a one-cycle blip with no airflow benefit. */
    fan_duty_writes = 0;
    h.Signal = QSM_SIGNAL_ENTRY;
    st_StrapFail_Cb(&h);
    assert(fan_duty_writes == 0);
    assert(s_boot.stateId == SDM845_STRAP_FAIL);
}
'''
    # SDM845 thermal precheck: the five thresholds are NVRAM slots now, so the
    # loader has to reject a record whose relations would make the state
    # machine either cool forever or pass on the first poll. Also pins the
    # hysteresis (hot -> cool -> clear) and the fail-open timeout.
    yield 'precheck_params', COMMON + '#include "sdm845_boot.h"\n#include "nv_params.h"\n' + '''
typedef int qSM_Status_t;
typedef struct { int Signal; void *NextState; } Handler;
typedef Handler *qSM_Handler_t;
#define QSM_SIGNAL_ENTRY 1
#define SDM845_TIMEOUT 2
#define qSM_STATUS_SIGNAL_HANDLED 1
#define qSM_STATUS_EXIT_SUCCESS 0
#define SDM845_PRECHECK_POLL_MS 1000u

static int stPowerOnWait;
static struct {
    uint8_t  stateId;
    uint8_t  thermalReady;
    uint8_t  precheckCooling;
    uint16_t precheckPolls;
} s_boot;
static int32_t  ambient_mc;
static int      fan_enabled, fan_duty;
static uint32_t nv[ NV_PARAM_COUNT_MARKER ];
static uint32_t nv_def[ NV_PARAM_COUNT_MARKER ];

/* The file's own statics: function() slices the two functions but not the
 * variables they share, so they are declared here with the same names. */
static int32_t  s_precheckTempMc;
static int32_t  s_precheckClearMc;
static int32_t  s_precheckValidMinMc;
static int32_t  s_precheckValidMaxMc;
static uint32_t s_precheckMaxS;

static qSM_Status_t st_ThermalPrecheck_Cb(qSM_Handler_t h);

uint32_t NvParams_Get(uint8_t id) { return nv[ id ]; }
uint32_t NvParams_GetDefault(uint8_t id) { return nv_def[ id ]; }
static void Pin_PwrKey(int p) { (void)p; }
static void Pin_RstKey(int p) { (void)p; }
static int fan_ramp_calls;
static int fan_min_duty = 5;   /* NV_TEC_FAN_DUTY_BASE stand-in */
static void Fan_SetEnabled(int on) { fan_enabled = on; }
static void Fan_SetDutyPercent(int d) { fan_duty = d; ++fan_ramp_calls; }
static void Fan_SetDutyPercentImmediate(int d) { fan_duty = d; }
static int Fan_GetMinDutyPercent(void) { return fan_min_duty; }
static int32_t AHT20_Get_LastTempMilliCelsius(void) { return ambient_mc; }

/* Same numbers as s_defaults[] in nv_params.c. */
static void defaults_init(void)
{
    nv_def[ NV_SDM845_PRECHECK_TEMP_MILLIC ]      = 70000u;
    nv_def[ NV_SDM845_PRECHECK_CLEAR_MILLIC ]     = 60000u;
    nv_def[ NV_SDM845_PRECHECK_VALID_MIN_MILLIC ] = (uint32_t)( -20000 );
    nv_def[ NV_SDM845_PRECHECK_VALID_MAX_MILLIC ] = 120000u;
    nv_def[ NV_SDM845_PRECHECK_MAX_S ]            = 300u;
}

static void nv_reset_good(void)
{
    nv[ NV_SDM845_PRECHECK_TEMP_MILLIC ]      = 70000u;
    nv[ NV_SDM845_PRECHECK_CLEAR_MILLIC ]     = 60000u;
    nv[ NV_SDM845_PRECHECK_VALID_MIN_MILLIC ] = (uint32_t)( -20000 );
    nv[ NV_SDM845_PRECHECK_VALID_MAX_MILLIC ] = 120000u;
    nv[ NV_SDM845_PRECHECK_MAX_S ]            = 300u;
}

static void precheck_enter(Handler *h)
{
    fan_duty = 0;
    h->Signal = QSM_SIGNAL_ENTRY;
    h->NextState = NULL;
    st_ThermalPrecheck_Cb(h);
}

/* One poll; returns 1 when the state machine moved on to POWER_ON_WAIT. */
static int precheck_poll(Handler *h, int32_t amb)
{
    ambient_mc   = amb;
    h->Signal    = SDM845_TIMEOUT;
    h->NextState = NULL;
    st_ThermalPrecheck_Cb(h);
    return h->NextState == &stPowerOnWait;
}
''' + function(src, 'precheck_params_load') + function(src, 'st_ThermalPrecheck_Cb') + '''
int main(void) {
    Handler h;

    defaults_init();
    nv_reset_good();

    /* 1. Cool board: the fan runs at 100 % from the precheck's ENTRY
     *    (unconditional power-up cooling, immediate write - not the ramp);
     *    the first poll passes and the fan drops STRAIGHT to the base
     *    airflow - no ramp-down. */
    precheck_params_load();
    precheck_enter(&h);
    assert(fan_enabled == 1);
    assert(fan_duty == 100);
    assert(precheck_poll(&h, 65000) == 1);
    assert(fan_duty == fan_min_duty);
    assert(fan_ramp_calls == 0);   /* precheck never uses the ramped writer */

    /* 2. Hysteresis: 75 C starts cooling, 65 C is inside the band and keeps
     *    cooling, exactly CLEAR releases. */
    precheck_enter(&h);
    assert(precheck_poll(&h, 75000) == 0);
    assert(fan_duty == 100);
    assert(s_boot.precheckCooling == 1u);
    assert(precheck_poll(&h, 65000) == 0);
    assert(fan_duty == 100);                    /* still cooling: 100 %     */
    assert(precheck_poll(&h, 60000) == 1);
    assert(fan_duty == fan_min_duty);           /* safe: straight to base   */

    /* 3. clear > temp would pass instantly at 75 C; the loader must fall back
     *    to the defaults (70/60) and therefore keep cooling. */
    nv_reset_good();
    nv[ NV_SDM845_PRECHECK_CLEAR_MILLIC ] = 80000u;
    precheck_params_load();
    precheck_enter(&h);
    assert(precheck_poll(&h, 75000) == 0);
    assert(fan_duty == 100);

    /* 4. valid_min >= valid_max is a broken envelope: defaults again. */
    nv_reset_good();
    nv[ NV_SDM845_PRECHECK_VALID_MIN_MILLIC ] = 130000u;
    precheck_params_load();
    precheck_enter(&h);
    assert(precheck_poll(&h, 75000) == 0);   /* default envelope: 75 C is hot */
    assert(fan_duty == 100);

    /* 5. max_s = 0 means "give up immediately" - not a state to boot from. */
    nv_reset_good();
    nv[ NV_SDM845_PRECHECK_MAX_S ] = 0u;
    precheck_params_load();
    precheck_enter(&h);
    assert(precheck_poll(&h, 75000) == 0);   /* default 300 s still cooling */

    /* 6. Fail open: 2 s timeout = two polls, so it cools once and then gives
     *    up even though the sensor still says hot. A dead AHT20 must not brick
     *    boot. (1 s would give up on the very first poll, before any cooling
     *    happened - the counter is bumped before the timeout test.) */
    nv_reset_good();
    nv[ NV_SDM845_PRECHECK_MAX_S ] = 2u;
    precheck_params_load();
    precheck_enter(&h);
    assert(precheck_poll(&h, 75000) == 0);
    assert(fan_duty == 100);
    assert(precheck_poll(&h, 75000) == 1);
    assert(s_boot.thermalReady == 1u);
    assert(fan_duty == fan_min_duty);           /* fail-open also drops to base */
    assert(fan_ramp_calls == 0);   /* still only the immediate precheck write */
}
'''
    src = read('Core/SRC/aht20_task.c')
    prefix = COMMON + '''
typedef int qSM_Status_t;
typedef struct { int Signal; void *NextState; } Handler;
typedef Handler *qSM_Handler_t;
#define QSM_SIGNAL_ENTRY 1
#define AHT20_TIMEOUT 2
#define qSM_STATUS_SIGNAL_HANDLED 1
#define qSM_STATUS_EXIT_SUCCESS 0
#define AHT20_OK 0
#define AHT20_ERR_NOT_READY -5
static int stCheckStatus, stSampleWait, stWaitMeasure, stTrigger;
static struct {
    int32_t latestTempC, latestDewPointC;
    uint32_t sampleTick;
    uint8_t sampleValid;
    int lastStatus;
} s_aht;
static int result;
static int AHT20_Init(void) { return result; }
static int AHT20_StartMeasure(void) { return result; }
'''
    yield 'aht_recovery', prefix + ''.join(function(src, name) for name in
        ('st_SpecialInit_Cb', 'st_Trigger_Cb', 'st_SampleWait_Cb', 'aht_sample_fresh',
         'AHT20_Get_LastTempMilliCelsius', 'AHT20_Get_LastDewPointMilliCelsius', 'AHT20_Get_LastStatus')) + '''
int main(void) {
    Handler h = {QSM_SIGNAL_ENTRY, NULL};
    result = -2; st_SpecialInit_Cb(&h);
    h.Signal = AHT20_TIMEOUT; st_SpecialInit_Cb(&h);
    assert(h.NextState == &stSampleWait);
    st_SampleWait_Cb(&h); assert(h.NextState == &stCheckStatus);
    h.Signal = QSM_SIGNAL_ENTRY; st_Trigger_Cb(&h);
    h.Signal = 0; st_Trigger_Cb(&h); assert(h.NextState == &stSampleWait);
    result = 0; h.Signal = QSM_SIGNAL_ENTRY; st_Trigger_Cb(&h);
    h.Signal = 0; st_Trigger_Cb(&h); assert(h.NextState == &stWaitMeasure);
    s_aht.sampleValid = 1;
    s_aht.latestTempC = 25000; s_aht.latestDewPointC = 10000;
    s_aht.sampleTick = UINT32_MAX - 999; tick = 23999;
    assert(AHT20_Get_LastTempMilliCelsius() == 25000);
    tick = 24000;
    assert(AHT20_Get_LastTempMilliCelsius() == INT32_MIN);
    assert(AHT20_Get_LastDewPointMilliCelsius() == INT32_MIN);
    assert(AHT20_Get_LastStatus() == AHT20_ERR_NOT_READY);
    assert(s_aht.lastStatus == AHT20_OK); /* getters cannot alter FSM outcome */
}
'''
    src = read('Core/SRC/tres_i2c_slave.c')
    yield 'temperature_expiry', COMMON + '''
static uint8_t s_temp_valid;
static uint32_t s_temp_tick;
''' + function(src, 'TRES_I2C_Slave_GetSdm845TempValid') + '''
int main(void) {
    assert(!TRES_I2C_Slave_GetSdm845TempValid());
    s_temp_valid = 1; s_temp_tick = UINT32_MAX - 999; tick = 3999;
    assert(TRES_I2C_Slave_GetSdm845TempValid());
    tick = 4000; assert(!TRES_I2C_Slave_GetSdm845TempValid());
    tick = s_temp_tick; assert(!TRES_I2C_Slave_GetSdm845TempValid());
    s_temp_valid = 1; s_temp_tick = tick;
    assert(TRES_I2C_Slave_GetSdm845TempValid());
}
'''
    # Sensor block snapshot: the four live values are latched once per read
    # transaction, so a task update between two bytes cannot splice halves of
    # two samples (65530 mC -> 65540 mC used to read back as 4 mC).
    yield 'sensor_snapshot', COMMON + '#include "tres_i2c_slave.h"\n#include "tres_cmd.h"\n' + '''
static uint16_t s_snap_rpm;
static int32_t s_snap_cold_mc, s_snap_hot_mc, s_snap_dew_mc;
static volatile uint32_t s_temp_raw;
static uint32_t s_uid[3];
static int32_t rpm, cold_mc, hot_mc, dew_mc;
static uint32_t Fan_Get_LastRPM(void) { return (uint32_t)rpm; }
static int32_t TecControl_GetColdMilliCelsius(void) { return cold_mc; }
static int32_t TecControl_GetHotMilliCelsius(void) { return hot_mc; }
static int32_t AHT20_Get_LastDewPointMilliCelsius(void) { return dew_mc; }
static uint8_t Sdm845_Boot_GetState(void) { return 0; }
static uint8_t Sdm845_Boot_GetRetries(void) { return 0; }
static uint8_t TecControl_GetAlarm(void) { return 0; }
static int AHT20_Get_LastStatus(void) { return 0; }
static uint8_t Fan_GetDutyPercent(void) { return 0; }
static uint8_t TecControl_GetDacPercent(void) { return 0; }
/* Not static: tres_cmd.h (now included for the real TRES_IF_VERSION)
 * declares the TRES_Cmd_* hooks with external linkage, and nv_params.h
 * (pulled in by tres_i2c_slave.h) does the same for NvParams_Get; GCC/Clang
 * reject a static definition after those prototypes. */
uint8_t TRES_Cmd_StatusByte(void) { return 0; }
uint8_t TRES_Cmd_Retries(void) { return 0; }
static uint8_t TRES_Seq_GetPinsSnapshot(void) { return 0; }
uint8_t TRES_Cmd_LastErr(void) { return 0; }
uint8_t TRES_Cmd_Completed(void) { return 0; }
static uint8_t USART2_DMA_GetOverruns(void) { return 0; }
uint32_t NvParams_Get(uint8_t id) { (void)id; return 0; }
''' + function(src, 'Reg_LatchSensorBlock') + function(src, 'Reg_Read') + '''
static int32_t rd32(uint8_t base)
{
    return (int32_t)(((uint32_t)Reg_Read(base) << 24) |
                     ((uint32_t)Reg_Read(base + 1) << 16) |
                     ((uint32_t)Reg_Read(base + 2) << 8) |
                     (uint32_t)Reg_Read(base + 3));
}
int main(void) {
    rpm = 3000; cold_mc = 65530; hot_mc = 35000; dew_mc = INT32_MIN;
    Reg_LatchSensorBlock();
    /* The control task and the AHT20 task update between the bytes of one read */
    rpm = 4000; cold_mc = 65540; hot_mc = 50000; dew_mc = 20000;
    assert(Reg_Read(TRES_REG_FANRPM) == 0x0B);
    assert(Reg_Read(TRES_REG_FANRPM + 1) == 0xB8);
    assert(rd32(TRES_REG_COLDTEMP) == 65530);   /* not the 4 mC splice */
    assert(rd32(TRES_REG_HOTTEMP) == 35000);
    assert(rd32(TRES_REG_DEWPOINT) == INT32_MIN);

    /* UID window: three words, big-endian, served straight from the cache.
     * The window must end before the machine-state block (the header's static
     * asserts enforce it; this pins the byte order the host decodes). */
    s_uid[0] = 0x00112233u; s_uid[1] = 0x44556677u; s_uid[2] = 0x8899AABBu;
    assert(Reg_Read(TRES_REG_UID) == 0x00);
    assert(Reg_Read(TRES_REG_UID + 3) == 0x33);
    assert(Reg_Read(TRES_REG_UID + 4) == 0x44);
    assert(Reg_Read(TRES_REG_UID + 7) == 0x77);
    assert(Reg_Read(TRES_REG_UID + 8) == 0x88);
    assert(Reg_Read(TRES_REG_UID + 11) == 0xBB);
    assert(TRES_REG_UID + TRES_REG_UID_LEN == TRES_REG_BOOTSTATE);
    assert(Reg_Read(TRES_REG_VERSION) == TRES_IF_VERSION);
    assert(TRES_IF_VERSION == 0x06u);
}
'''
    # UID window, end to end: the init-time cache path (LL_GetUID_Word* ->
    # s_uid), the byte order the host decodes, and the read-only guarantee on
    # the write path. The case above pins Reg_Read's byte order against a
    # hand-filled s_uid; this one starts from the HAL getters instead, so a
    # swapped Word0/Word2 or a dropped assignment fails here.
    #
    # CMD_WRITE_LEN is private to tres_i2c_slave.c, so it is lifted out of the
    # source rather than duplicated - the buffer size in the stub then follows
    # production if the command frame ever changes.
    cmd_len = re.search(r'^#define\s+CMD_WRITE_LEN\s+(\S+)', src, re.M).group(1)
    yield 'uid_window', COMMON + '#include "tres_i2c_slave.h"\n#include "tres_cmd.h"\n' + '''
#define CMD_WRITE_LEN ''' + cmd_len + '''
/* --- fake I2C peripheral: only the three registers the ISR touches ------- */
typedef struct { volatile uint32_t SR1, SR2, DR; } I2C_Fake_t;
static I2C_Fake_t s_i2c;
#define I2C1          (&s_i2c)
#define I2C1_IRQn     0
#define I2C_SR1_RXNE  (1u << 0)
#define I2C_SR1_ADDR  (1u << 1)
#define I2C_SR1_STOPF (1u << 4)
#define I2C_SR1_TXE   (1u << 7)
#define I2C_SR1_BERR  (1u << 8)
#define I2C_SR1_ARLO  (1u << 9)
#define I2C_SR1_AF    (1u << 10)
#define I2C_SR1_OVR   (1u << 11)
#define I2C_SR2_TRA   (1u << 2)
static uint8_t s_master_byte;      /* the byte the fake master is sending    */
static uint8_t s_tx_bytes[ 16 ];   /* bytes the slave queued for the master  */
static uint8_t s_tx_count;
static uint8_t LL_I2C_ReceiveData8(void *p) { (void)p; return s_master_byte; }
static void LL_I2C_TransmitData8(void *p, uint8_t b)
{
    (void)p;
    if ( s_tx_count < (uint8_t)sizeof( s_tx_bytes ) ) s_tx_bytes[ s_tx_count++ ] = b;
}
static void LL_I2C_ClearFlag_BERR(void *p) { (void)p; }
static void LL_I2C_ClearFlag_ARLO(void *p) { (void)p; }
static void LL_I2C_ClearFlag_OVR(void *p)  { (void)p; }
static void LL_I2C_ClearFlag_STOP(void *p) { (void)p; }
static void LL_I2C_ClearFlag_AF(void *p)   { (void)p; }
static void LL_I2C_EnableIT_EVT(void *p) { (void)p; }
static void LL_I2C_EnableIT_BUF(void *p) { (void)p; }
static void LL_I2C_EnableIT_ERR(void *p) { (void)p; }
static void LL_I2C_Enable(void *p) { (void)p; }
static void NVIC_SetPriority(int irq, uint32_t pri) { (void)irq; (void)pri; }
static void NVIC_EnableIRQ(int irq) { (void)irq; }

/* --- the file's own statics, same names and types ------------------------ */
static volatile uint16_t s_regPtr;      /* 16-bit word address              */
static uint8_t  s_expectPtr;            /* 1 = MSB next, 2 = LSB next, 0 = data */
static uint8_t  s_tx;
static uint8_t  s_cmdIdx;
static uint8_t  s_cmdBuf[ CMD_WRITE_LEN ];
static uint8_t  s_wr_cnt;
static uint8_t  s_wr_first;
static uint8_t  s_wr_ovr;
static uint8_t  s_tempBuf[ TRES_REG_SDM845_TEMP_LEN ];
static uint8_t  s_nvBuf[ TRES_REG_NV_LEN ];
static volatile uint32_t s_temp_raw;
static volatile uint8_t  s_temp_valid;
static volatile uint32_t s_temp_tick;
static uint32_t s_uid[ 3 ];

/* --- live-state getters Reg_Read composes from --------------------------- */
static uint16_t s_snap_rpm;
static int32_t s_snap_cold_mc, s_snap_hot_mc, s_snap_dew_mc;
static int32_t rpm, cold_mc, hot_mc, dew_mc;
static uint32_t Fan_Get_LastRPM(void) { return (uint32_t)rpm; }
static int32_t TecControl_GetColdMilliCelsius(void) { return cold_mc; }
static int32_t TecControl_GetHotMilliCelsius(void) { return hot_mc; }
static int32_t AHT20_Get_LastDewPointMilliCelsius(void) { return dew_mc; }
static uint8_t Sdm845_Boot_GetState(void) { return 0; }
static uint8_t Sdm845_Boot_GetRetries(void) { return 0; }
static uint8_t TecControl_GetAlarm(void) { return 0; }
static int AHT20_Get_LastStatus(void) { return 0; }
static uint8_t Fan_GetDutyPercent(void) { return 0; }
static uint8_t TecControl_GetDacPercent(void) { return 0; }
/* Not static: tres_cmd.h and nv_params.h declare these hooks with external
 * linkage, and GCC/Clang reject a static definition after the prototypes. */
uint8_t TRES_Cmd_StatusByte(void) { return 0; }
uint8_t TRES_Cmd_Retries(void) { return 0; }
static uint8_t TRES_Seq_GetPinsSnapshot(void) { return 0; }
uint8_t TRES_Cmd_LastErr(void) { return 0; }
uint8_t TRES_Cmd_Completed(void) { return 0; }
static uint8_t USART2_DMA_GetOverruns(void) { return 0; }
uint32_t NvParams_Get(uint8_t id) { (void)id; return 0; }

/* --- ISR call-outs ------------------------------------------------------- */
static uint8_t  s_posted_cmd, s_posted_param, s_posted_bad_magic, s_nv_set;
void TRES_Cmd_PostFromISR(uint8_t cmd, uint8_t param)
{
    s_posted_cmd = cmd; s_posted_param = param;
}
void TRES_Cmd_PostBadMagicFromISR(void) { s_posted_bad_magic = 1u; }
void NvParams_Set(uint8_t slot, uint32_t v) { (void)slot; (void)v; s_nv_set = 1u; }

/* --- UID source: the three HAL getters ---------------------------------- */
static uint32_t s_uid_words[ 3 ];
static uint32_t LL_GetUID_Word0(void) { return s_uid_words[ 0 ]; }
static uint32_t LL_GetUID_Word1(void) { return s_uid_words[ 1 ]; }
static uint32_t LL_GetUID_Word2(void) { return s_uid_words[ 2 ]; }
''' + function(src, 'Reg_LatchSensorBlock') + function(src, 'Reg_Read') \
    + function(src, 'TRES_I2C_Slave_Init') + function(src, 'I2C1_IRQHandler') + '''
/* One master write transaction that aims `nbytes` at `reg`, the way the ISR
 * sees it: ADDR match (write direction) -> 16-bit word address (MSB then LSB)
 * -> data bytes. */
static void master_write(uint16_t reg, const uint8_t *data, unsigned nbytes)
{
    unsigned i;

    s_i2c.SR2 = 0u;                        /* TRA = 0: master is writing    */
    s_i2c.SR1 = I2C_SR1_ADDR;
    I2C1_IRQHandler();

    s_master_byte = (uint8_t)( reg >> 8 );
    s_i2c.SR1 = I2C_SR1_RXNE;
    I2C1_IRQHandler();

    s_master_byte = (uint8_t)( reg & 0xFFu );
    s_i2c.SR1 = I2C_SR1_RXNE;
    I2C1_IRQHandler();

    for ( i = 0u; i < nbytes; ++i ) {
        s_master_byte = data[ i ];
        s_i2c.SR1 = I2C_SR1_RXNE;
        I2C1_IRQHandler();
    }
}

int main(void) {
    uint8_t junk[ 2 ] = { 0xAAu, 0x55u };

    /* 1. Init copies the three words in order - Word0 is the low address. */
    s_uid_words[ 0 ] = 0xA1B2C3D4u;
    s_uid_words[ 1 ] = 0xE5F60718u;
    s_uid_words[ 2 ] = 0x293A4B5Cu;
    TRES_I2C_Slave_Init();
    assert(s_uid[ 0 ] == 0xA1B2C3D4u);
    assert(s_uid[ 1 ] == 0xE5F60718u);
    assert(s_uid[ 2 ] == 0x293A4B5Cu);
    /* A second Init re-reads the same factory constant (nothing to latch). */
    s_uid_words[ 0 ] = 0x00000000u;
    TRES_I2C_Slave_Init();
    assert(s_uid[ 0 ] == 0x00000000u);

    /* 2. The 12-byte window is big-endian, word0 first, and ends exactly on
     *    the machine-state block. */
    s_uid_words[ 0 ] = 0xA1B2C3D4u;
    s_uid_words[ 1 ] = 0xE5F60718u;
    s_uid_words[ 2 ] = 0x293A4B5Cu;
    TRES_I2C_Slave_Init();
    assert(Reg_Read(TRES_REG_UID +  0) == 0xA1u);
    assert(Reg_Read(TRES_REG_UID +  3) == 0xD4u);
    assert(Reg_Read(TRES_REG_UID +  4) == 0xE5u);
    assert(Reg_Read(TRES_REG_UID +  7) == 0x18u);
    assert(Reg_Read(TRES_REG_UID +  8) == 0x29u);
    assert(Reg_Read(TRES_REG_UID + 11) == 0x5Cu);
    assert(Reg_Read(TRES_REG_UID + 12) == Reg_Read(TRES_REG_BOOTSTATE));
    assert(TRES_REG_UID + TRES_REG_UID_LEN == TRES_REG_BOOTSTATE);

    /* 3. A write aimed at the UID window is ignored: the ID does not change,
     *    nothing is staged in a window buffer, and no commit gate fires. */
    master_write(TRES_REG_UID, junk, 2u);
    assert(Reg_Read(TRES_REG_UID +  0) == 0xA1u);
    assert(Reg_Read(TRES_REG_UID +  3) == 0xD4u);
    assert(s_uid[ 0 ] == 0xA1B2C3D4u);
    assert(s_temp_valid == 0u);
    assert(s_tempBuf[ 0 ] == 0u && s_tempBuf[ 1 ] == 0u);
    assert(s_nvBuf[ 0 ] == 0u && s_nvBuf[ 1 ] == 0u);
    assert(s_nv_set == 0u);
    /* The pointer does NOT advance past an unhandled address: every byte of
     * a burst into the UID window is treated the same way (ignored), which
     * is what "read-only" has to mean for a region with no staging buffer. */
    assert(s_regPtr == TRES_REG_UID);

    /* 4. Read path: the TXE prefetch queues one byte past the last byte the
     *    master clocks. The AF handler takes that extra pointer advance back,
     *    so after N bytes the pointer rests on the next UNREAD byte
     *    (AT24C1024 semantics) and a second read without rewriting the
     *    pointer continues exactly where the first one stopped. */
    {
        uint8_t i;
        s_tx_count = 0u;
        s_i2c.SR2 = I2C_SR2_TRA;            /* master read                    */
        s_i2c.SR1 = I2C_SR1_ADDR;
        I2C1_IRQHandler();                  /* ADDR: byte 0 queued            */
        for ( i = 0u; i < 4u; ++i ) {       /* 4 bytes clocked -> 4 TXE       */
            s_i2c.SR1 = I2C_SR1_TXE;
            I2C1_IRQHandler();
        }
        s_i2c.SR1 = I2C_SR1_AF;             /* master NACKs the 4th byte      */
        I2C1_IRQHandler();
        s_i2c.SR1 = I2C_SR1_STOPF;
        I2C1_IRQHandler();
        assert(s_tx_count == 5u);           /* 4 read + 1 prefetched          */
        assert(s_tx_bytes[ 0 ] == 0xA1u && s_tx_bytes[ 3 ] == 0xD4u);
        assert(s_regPtr == (uint16_t)( TRES_REG_UID + 4u ));   /* next unread */

        /* Second read, no pointer rewrite: starts at UID+4 (0xE5), not +5. */
        s_tx_count = 0u;
        s_i2c.SR2 = I2C_SR2_TRA;
        s_i2c.SR1 = I2C_SR1_ADDR;
        I2C1_IRQHandler();
        s_i2c.SR1 = I2C_SR1_TXE;            /* the one byte the master clocks */
        I2C1_IRQHandler();
        s_i2c.SR1 = I2C_SR1_AF;
        I2C1_IRQHandler();
        s_i2c.SR1 = I2C_SR1_STOPF;
        I2C1_IRQHandler();
        assert(s_tx_bytes[ 0 ] == 0xE5u);
        assert(s_regPtr == (uint16_t)( TRES_REG_UID + 5u ));
    }
}
'''
    src = read('Core/SRC/tres_cmd.c')
    src = re.sub(r'^#include.*$', '', src, flags=re.M)
    seq = re.search(r'typedef enum\s*\{.*?\}\s*\w+;', read('Core/INC/tres_seq.h'), re.S)[0]
    yield 'command_ack', COMMON + '#include "tres_cmd.h"\n' + seq + '''
typedef int qTask_t;
typedef void *qEvent_t;
#define qHigh_Priority 0
#define qPeriodic 0
#define qDisabled 0
static int save_result, reload_result, save_calls;
static int reset_calls;
static void NVIC_SystemReset(void) { ++reset_calls; }
static int NvParams_Save(void) { ++save_calls; return save_result; }
static int NvParams_Reload(void) { return reload_result; }
static void NvParams_RestoreDefaults(void) {}
static uint8_t TRES_Seq_GetState(void) { return TRES_RUNNING; }
static int TRES_Seq_HostReady(void) { return 1; }
static void TRES_Seq_RequestReset(void) {}
static void TRES_Seq_RequestEnterDfu(void) {}
static int qTask_Notification_Send(qTask_t *t, void *p) { return 1; }
static int qOS_Add_Task(qTask_t *t, void (*cb)(qEvent_t), int p,
    float period, int mode, int en, void *d) { return 1; }
''' + src + '''
int main(void) {
    TRES_Cmd_Init();
    TRES_Cmd_PostFromISR(TRES_CMD_SAVE_PARAMS, 0);
    assert(TRES_Cmd_StatusByte() & 0x20);
    assert(TRES_Cmd_Completed() == 0);
    TRES_Cmd_PostFromISR(TRES_CMD_RESET, 0);
    assert(TRES_Cmd_LastErr() == TRES_ERR_BUSY);
    Parser_TaskCb(NULL);
    assert(save_calls == 1 && TRES_Cmd_Completed() == 1);
    assert(!(TRES_Cmd_StatusByte() & 0x20));
    save_result = -3;
    TRES_Cmd_PostFromISR(TRES_CMD_SAVE_PARAMS, 0); Parser_TaskCb(NULL);
    assert(TRES_Cmd_LastErr() == TRES_ERR_FLASH);
    save_result = 0;
    TRES_Cmd_PostFromISR(TRES_CMD_SAVE_PARAMS, 0); Parser_TaskCb(NULL);
    assert(TRES_Cmd_LastErr() == 0 && TRES_Cmd_Completed() == 3);
    reload_result = -2;
    TRES_Cmd_PostFromISR(TRES_CMD_RELOAD_PARAMS, 0); Parser_TaskCb(NULL);
    assert(TRES_Cmd_LastErr() == TRES_ERR_FLASH);
    s_completed = 255;
    TRES_Cmd_PostFromISR(TRES_CMD_REPORT_FAIL, 0); Parser_TaskCb(NULL);
    assert(TRES_Cmd_Completed() == 0 && TRES_Cmd_Retries() == 1);
    /* RESET_MCU: legal in every state, resets immediately and deliberately
     * without an acknowledgement (the MCU is gone before one could be sent).
     * The harness stubs the CMSIS reset so the path is at least exercised -
     * without this stub the whole case fails to link. */
    TRES_Cmd_PostFromISR(TRES_CMD_RESET_MCU, 0); Parser_TaskCb(NULL);
    assert(reset_calls == 1 && TRES_Cmd_LastErr() == TRES_ERR_NONE);
}
'''
    src = read('Core/SRC/usart2_dma.c')
    state = src[src.index('static volatile uint8_t s_rx_buf'):src.index('/*---------------------------------------------------------------------------*/', src.index('static volatile uint8_t s_rx_buf'))]
    yield 'dma_overrun', COMMON + '''
#define USART2_DMA_RX_BUF_LEN 512u
#define DMA1 0
#define LL_DMA_CHANNEL_1 1
static uint32_t ht, tc, te, remaining = USART2_DMA_RX_BUF_LEN;
static uint32_t LL_DMA_IsActiveFlag_HT1(int d) { return ht; }
static uint32_t LL_DMA_IsActiveFlag_TC1(int d) { return tc; }
static uint32_t LL_DMA_IsActiveFlag_TE1(int d) { return te; }
static void LL_DMA_ClearFlag_HT1(int d) { ht = 0; }
static void LL_DMA_ClearFlag_TC1(int d) { tc = 0; }
static void LL_DMA_ClearFlag_TE1(int d) { te = 0; }
static uint32_t LL_DMA_GetDataLength(int d, int c) { return remaining; }
''' + state + function(src, 'usart2_dma_write_pos') + function(src, 'USART2_DMA_Read') + '''
int main(void) {
    uint8_t out[512];
    s_rx_buf[0] = 42; remaining = 511;
    assert(USART2_DMA_Read(out, 512) == 1 && out[0] == 42);
    ht = 1; DMA1_Channel1_IRQHandler();
    tc = 1; remaining = 511; DMA1_Channel1_IRQHandler();
    assert(USART2_DMA_Read(out, 512) == 0); /* exactly one full ring */
    assert(USART2_DMA_TakeRxLoss() && !USART2_DMA_TakeRxLoss());
    assert(USART2_DMA_GetOverruns() == 1);
    ht = tc = 1; remaining = 510;
    assert(USART2_DMA_Read(out, 512) == 0); /* delayed IRQ / multiple wraps */
    assert(USART2_DMA_TakeRxLoss());
    s_rx_buf[2] = 77; remaining = 509;
    assert(USART2_DMA_Read(out, 512) == 1 && out[0] == 77);
    te = 1;
    assert(USART2_DMA_Read(out, 512) == 0 && USART2_DMA_TakeRxLoss());
}
'''
    src = read('Core/SRC/nv_params.c')
    layout = src[src.index('typedef struct {'):src.index('/* Production defaults')]
    yield 'nv_record_selection', COMMON + '#include "nv_params.h"\n' + '''
#define NVM_PAGE_BYTES 128u
#define NVM_MAGIC 0x4E564433u
#define NVM_VERSION 5u
#define NVM_SLOTS 2u
#define NVM_OK 0
#define NVM_ERR_CRC -2
''' + layout + '''
static Nvm_Block_t storage[2];
#define NVM_SLOT_ADDR(i) ((uintptr_t)&storage[i])
/* Stand-in for the production defaults table: the v4 migration fills the
 * slots added after v4 from it. */
static const uint32_t s_defaults[ NVM_PARAM_COUNT ];
''' + function(src, 'nv_crc32') + function(src, 'nv_block_crc') + function(src, 'NvParams_Reload') + '''
static void record(unsigned i, uint32_t seq, uint32_t value, uint32_t version) {
    unsigned j;
    memset(&storage[i], 0, sizeof(storage[i]));
    storage[i].data.magic = NVM_MAGIC;
    storage[i].data.version = version;
    storage[i].data.seq = seq;
    for (j = 0; j < NVM_PARAM_COUNT; ++j) storage[i].data.params[j] = value;
    if (version == 5) {
        storage[i].data.crc = nv_block_crc(&storage[i].data);
    } else {
        /* Genuine v4 image: only the first 36 slots existed, the CRC covered
         * those 144 bytes, and the rest of the slot is zero padding. */
        for (j = NVM_V4_PARAM_COUNT; j < NVM_PARAM_COUNT; ++j) storage[i].data.params[j] = 0;
        storage[i].data.crc = nv_crc32((uint8_t *)storage[i].data.params,
                                       NVM_V4_PARAM_BYTES);
    }
}
int main(void) {
    s_cache[0] = 123;
    assert(NvParams_Reload() != 0 && s_cache[0] == 123);
    record(0, UINT32_MAX, 100, 5); record(1, 0, 200, 5);
    assert(NvParams_Reload() == 0 && s_cache[0] == 200);
    storage[1].data.seq ^= 1;
    assert(NvParams_Reload() == 0 && s_cache[0] == 100);
    record(0, 999999, 300, 4); record(1, 1, 400, 5);
    assert(NvParams_Reload() == 0 && s_cache[0] == 400);
    memset(&storage[1], 0xff, sizeof(storage[1]));
    /* A real v4 record (36-slot CRC, zero padding) must still be accepted and
     * migrated: slots 0..35 from the record, slots added later from the
     * defaults - the padding bytes must NOT leak into them. */
    assert(NvParams_Reload() == 0 && s_cache[0] == 300);
    assert(s_cache[NVM_V4_PARAM_COUNT - 1u] == 300);
    assert(s_cache[NVM_V4_PARAM_COUNT] == s_defaults[NVM_V4_PARAM_COUNT]);
    assert(s_cache[NVM_PARAM_COUNT - 1u] == s_defaults[NVM_PARAM_COUNT - 1u]);
}
'''
    src = read('Core/SRC/mcp4725.c')
    yield 'dac_eeprom_packet', COMMON + '''
typedef int MCP4725_Status_t;
#define MCP4725_MAX_CODE 4095u
#define MCP4725_CMD_EEPROM 0x60u
#define MCP4725_I2C_ADDR 0x60u
static uint8_t sent[3];
static int SoftI2C_Master_Write(int a, uint8_t *data, unsigned n) {
    assert(n == 3); memcpy(sent, data, n); return 0;
}
static int mcp_status(int status) { return status; }
''' + function(src, 'MCP4725_WriteEEPROM') + '''
int main(void) {
    assert(MCP4725_WriteEEPROM(0xabc) == 0);
    assert(sent[0] == 0x60 && sent[1] == 0xab && sent[2] == 0xc0);
    MCP4725_WriteEEPROM(0xffff);
    assert(sent[1] == 0xff && sent[2] == 0xf0);
}
'''
    # ADC end-of-conversion wait. Two properties the control loop depends on:
    # a dead conversion must give up in milliseconds (the loop calls this three
    # times per 1 s cycle, so a ~quarter-second bound per channel would overrun
    # the period), and a stale EOC left latched by a conversion the previous
    # call abandoned must not be read as THIS conversion's result.
    src = read('Core/SRC/adc.c')
    spin = re.search(r'#define\s+ADC_EOC_SPIN_LIMIT\s+\(\s*(\d+)U\s*\)', src).group(1)
    code = COMMON + '''
typedef struct { volatile uint32_t CHSELR; volatile uint32_t ISR; } Adc_t;
static Adc_t adc0;
#define ADC1 (&adc0)
#define WRITE_REG(r, v) ((r) = (v))
#define ADC_EOC_SPIN_LIMIT (SPIN)

/* Faithful EOC model: StartConversion does NOT clear the flag (the hardware
 * keeps it latched); a conversion completes after conv_polls polls. */
static int eoc_flag, conv_polls, pending, polls;
static void LL_ADC_REG_SetSequencerChannels(Adc_t *a, uint32_t ch) { (void)a; (void)ch; }
static void LL_ADC_Enable(Adc_t *a) { (void)a; }
static void LL_mDelay(uint32_t ms) { (void)ms; }
static void LL_ADC_REG_StartConversion(Adc_t *a) { (void)a; pending = conv_polls; }
static uint32_t LL_ADC_IsActiveFlag_EOC(Adc_t *a) {
    (void)a; ++polls;
    if (pending > 0 && --pending == 0) eoc_flag = 1;
    return (uint32_t)eoc_flag;
}
static void LL_ADC_ClearFlag_EOC(Adc_t *a) { (void)a; eoc_flag = 0; }
static uint16_t LL_ADC_REG_ReadConversionData12(Adc_t *a) { (void)a; return 1234u; }
''' + function(src, 'adc1_convert') + '''
static void reset(int stale, int conv)
{
    eoc_flag = stale; conv_polls = conv; pending = 0; polls = 0;
}
int main(void) {
    uint8_t ok;

    /* Bounded: 100000 passes is already ~30-100 ms, far more than a 32 us
     * conversion needs and far less than the 1 s control period. */
    assert(ADC_EOC_SPIN_LIMIT <= 100000u);

    reset(0, 3);                     /* normal conversion */
    assert(adc1_convert(4u, &ok) == 1234u && ok == 1u && polls == 3);

    /* Stale flag from an abandoned conversion: the pre-clear must force a
     * fresh wait. Without it the loop exits on the first pass and reads the
     * other channel's result. */
    reset(1, 3);
    assert(adc1_convert(4u, &ok) == 1234u && ok == 1u && polls == 3);

    reset(0, 0);                     /* never completes */
    assert(adc1_convert(4u, &ok) == 0u && ok == 0u);
    assert(polls > 0u && polls <= ADC_EOC_SPIN_LIMIT + 1u);
}
'''
    yield 'adc_eoc_wait', code.replace('SPIN', spin + 'U')
    # Current-sense calibration cache: the five NVRAM slots are re-read when
    # the table moves (host write over the I2C window, or CMD_DEFAULT_PARAMS)
    # and are NOT re-read on every call. The old "refetch only while the cached
    # value is out of envelope" rule could never observe a new valid value, so
    # the overcurrent guard kept scaling milliamps with the boot-time chain.
    src = read('Core/SRC/adc.c')
    yield 'adc_current_cal', COMMON + '#include "nv_params.h"\n' + '''
static uint32_t nv[ NV_PARAM_COUNT_MARKER ];
static uint32_t nv_def[ NV_PARAM_COUNT_MARKER ];
static uint32_t nv_gen;
static uint8_t s_calib_failed;
static uint16_t adc1_convert(uint32_t ch, uint8_t *ok) { (void)ch; *ok = 1u; return 2048u; }
#define LL_ADC_CHANNEL_6 6u
/* Not static: nv_params.h declares all three with external linkage. */
uint32_t NvParams_Get(uint8_t id) { return nv[id]; }
uint32_t NvParams_GetDefault(uint8_t id) { return nv_def[id]; }
uint32_t NvParams_GetCacheGeneration(void) { return nv_gen; }
''' + function(src, 'Studio_ADC1_ReadCurrentMilliamp') + '''
/* code 2048, Vref 3300 mV -> 1650402 uV; 10 mOhm * gain 50 -> 3300 mA. */
static void cal(uint32_t shunt, uint32_t den)
{
    nv[ NV_TEC_CURRENT_SHUNT_UOHM ]      = shunt;
    nv[ NV_TEC_CURRENT_AMP_GAIN ]        = 50u;
    nv[ NV_TEC_CURRENT_DIVIDER_NUM ]     = 1u;
    nv[ NV_TEC_CURRENT_DIVIDER_DEN ]     = den;
    nv[ NV_TEC_CURRENT_ADC_VREF_MV ]     = 3300u;
}
int main(void) {
    uint32_t ma;

    nv_def[ NV_TEC_CURRENT_SHUNT_UOHM ]  = 10000u;
    nv_def[ NV_TEC_CURRENT_AMP_GAIN ]    = 50u;
    nv_def[ NV_TEC_CURRENT_DIVIDER_NUM ] = 1u;
    nv_def[ NV_TEC_CURRENT_DIVIDER_DEN ] = 1u;
    nv_def[ NV_TEC_CURRENT_ADC_VREF_MV ] = 3300u;

    cal(10000u, 1u);
    assert(Studio_ADC1_ReadCurrentMilliamp(&ma) == 1u && ma == 3300u);

    /* Same generation: the snapshot holds, nothing is re-read per call. */
    cal(20000u, 1u);
    assert(Studio_ADC1_ReadCurrentMilliamp(&ma) == 1u && ma == 3300u);

    /* NvParams_Set() bumps the generation: the new calibration applies. */
    ++nv_gen;
    assert(Studio_ADC1_ReadCurrentMilliamp(&ma) == 1u && ma == 1650u);

    /* CMD_DEFAULT_PARAMS path: table reset + bump, the guard follows. */
    cal(10000u, 1u); ++nv_gen;
    assert(Studio_ADC1_ReadCurrentMilliamp(&ma) == 1u && ma == 3300u);

    /* Corrupt slot on reload: fall back to the defaults, never divide by 0. */
    cal(10000u, 0u); ++nv_gen;
    assert(Studio_ADC1_ReadCurrentMilliamp(&ma) == 1u && ma == 3300u);
}
'''


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cc', nargs='+', default=['cc'])
    parser.add_argument("--only")
    args = parser.parse_args(argv)
    # Build in the system temp dir, not in the repo: the compiler drops its
    # .obj next to the source, and a killed run used to leave both behind in
    # the tree root. Nothing here needs a path relative to ROOT - every -I is
    # absolute.
    with tempfile.TemporaryDirectory() as tmp:
        for name, code in cases():
            if args.only and name != args.only:
                continue
            source = Path(tmp) / (name + '.c')
            exe = source.with_suffix('.exe')
            source.write_text(code, encoding='utf-8')
            subprocess.run(args.cc + ['-std=c11', '-I', str(ROOT / 'Core/INC'),
                                     '-I', str(ROOT / 'Drivers/Embedded-PID/src'),
                                     str(source), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True)
            print(name + ': passed', flush=True)


if __name__ == '__main__':
    main()
