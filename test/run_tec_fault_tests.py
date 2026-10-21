"""Compile/run actual control callback with peripheral and PID stubs.

Usage: python test/run_tec_fault_tests.py --cc gcc
Cross-compiler syntax check only: add --syntax-only.
No firmware algorithms are translated into Python.
"""
import argparse
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser()
parser.add_argument('--cc', nargs='+', default=['gcc'])
parser.add_argument('--syntax-only', action='store_true')
args = parser.parse_args()
control = (root/'Core/SRC/tec_control.c').read_text(encoding='utf-8')
control = re.sub(r'^#include.*$', '', control, flags=re.M)
adc = (root/'Core/SRC/adc.c').read_text(encoding='utf-8')
adc = adc[adc.index('uint8_t Studio_ADC1_ReadCurrentMilliamp(uint32_t *out_ma)'):adc.index('int32_t Studio_ADC1_ReadHotMilliCelsius(void)')]
# Use the production defaults, enum, and exact current-conversion function.
nv = (root/'Core/SRC/nv_params.c').read_text(encoding='utf-8')
defaults = re.search(r'static const uint32_t s_defaults\[.*?\n};', nv, re.S).group()
prefix = r'''
#include <stdint.h>
#include <stddef.h>
#include <assert.h>
#include <stdio.h>
#include "nv_params.h"
#include "tec_control.h"
#define NVM_Q16(x) ((uint32_t)((x) * NVM_Q16_SCALE))
typedef int qTask_t;
typedef int qEvent_t;
typedef float qTime_t;
typedef int TecPid_t;
typedef int MCP4725_Status_t;
#define MCP4725_OK 0
#define MCP4725_VDD_MV 3300
#define LL_ADC_CHANNEL_6 0   /* stubbed adc1_convert ignores the channel */
/* adc.c's calibration-failure latch. It is defined outside the slice of adc.c
 * that this harness compiles (Studio_ADC1_ReadCurrentMilliamp ..
 * ReadHotMilliCelsius), so the harness owns it. 0 = calibrated. */
static uint8_t s_calib_failed;
#define GPIOA 0
#define TEC_VEN_Pin 0
#define qLowest_Priority 0
#define qPeriodic 0
#define qEnabled 0
static int32_t cold = 45000;
static uint32_t rpm = 1000;
static int fail_dac, demand = 50;
static int32_t hot = 35000, dew = 10000;
static float tracked_output;
static float pid_measure;    /* cold sample fed to TecPid_Update (EMA-smoothed) */
static uint8_t adc_ok = 1, fan_duty_seen, fan_enabled, fan_min_duty;
static uint16_t adc_code = 0;
static uint16_t dac_mv;      /* last mV handed to the DAC (forced writes too) */
static unsigned dac_writes;  /* DAC bus transactions (attempts)              */
static uint32_t params[NVM_PARAM_COUNT];
static uint32_t nv_cache_gen;   /* stands in for NvParams_GetCacheGeneration() */
static float reset_measure;
static unsigned enable_edges, tach_reads, pid_inits;
static void LL_GPIO_SetOutputPin(int a, int b) { (void)a; (void)b; ++enable_edges; }
static void LL_GPIO_ResetOutputPin(int a, int b) { (void)a; (void)b; }
static int MCP4725_SetVoltage_mV(uint16_t mv) { dac_mv = mv; ++dac_writes; return fail_dac; }
static void Fan_SetEnabled(uint8_t on) { fan_enabled = on; }
static void Fan_SetDutyPercent(uint8_t duty) { fan_duty_seen = duty; }
static void Fan_SetDutyPercentImmediate(uint8_t duty) { fan_duty_seen = duty; }
static void Fan_SetMinDutyPercent(uint8_t pct) { fan_min_duty = pct; }
static uint8_t Fan_GetMinDutyPercent(void) { return fan_min_duty; }
static uint32_t Fan_Get_LastRPM(void) { ++tach_reads; return rpm; }
static int32_t Studio_ADC1_ReadHotMilliCelsius(void) { return hot; }
static int32_t Studio_ADC1_ReadColdMilliCelsius(void) { return cold; }
static int32_t AHT20_Get_LastTempMilliCelsius(void) { return 25000; }
static int32_t AHT20_Get_LastDewPointMilliCelsius(void) { return dew; }
static uint16_t adc1_convert(uint32_t channel, uint8_t *ok)
{ (void)channel; *ok = adc_ok; return adc_code; }
static int Sdm845_Boot_IsThermalReady(void) { return 1; }
static int TecPid_Init(TecPid_t *p, float a, float b, float c, float d,
 float e, float f, float g, float h, float i, float j) { ++pid_inits; return 0; }
static void TecPid_Reset(TecPid_t *p, float m) { reset_measure = m; }
static void TecPid_TrackOutput(TecPid_t *p, float m, float out) { reset_measure = m; tracked_output = out; }
static void TecPid_SetSetpoint(TecPid_t *p, float s) {}
static void TecPid_Update(TecPid_t *p, float m) { pid_measure = m; }
static float TecPid_GetOutput(TecPid_t *p) { return (float)demand; }
static int qOS_Add_Task(qTask_t *t, void (*cb)(qEvent_t), int pr,
 qTime_t period, int mode, int enabled, void *data) { return 0; }
'''
# Callback uses qEvent_t as supplied by QuarkTS; fixtures pass a null event.
prefix = prefix.replace('typedef int qEvent_t;', 'typedef void *qEvent_t;')
nv_stubs = '''
uint32_t NvParams_Get(uint8_t id) { return params[id]; }
uint32_t NvParams_GetDefault(uint8_t id) { return s_defaults[id]; }
uint32_t NvParams_GetCacheGeneration(void) { return nv_cache_gen; }
'''
source = prefix + defaults + nv_stubs + adc + control
source += (root/'test/tec_fault_harness.c').read_text(encoding='utf-8')
# System temp, not the repo: the compiler writes its .obj beside the source,
# and a killed run used to leave both in the tree root.
with tempfile.TemporaryDirectory() as directory:
    source_path = Path(directory)/'tec_fault_test.c'
    source_path.write_text(source, encoding='utf-8')
    for mode in (None, 0, 1):
        label = 'default' if mode is None else str(mode)
        command = args.cc + ['-std=c99', '-I', str(root/'Core/INC')]
        if mode is not None:
            command += ['-DTEC_FAN_FAULT_ENABLE=' + str(mode)]
        if args.syntax_only:
            command += ['-fsyntax-only', str(source_path)]
        else:
            executable = Path(directory)/('tec_fault_' + label + '.exe')
            command += [str(source_path), '-o', str(executable)]
        subprocess.run(command, check=True)
        if not args.syntax_only:
            subprocess.run([str(executable)], check=True)
            subprocess.run([str(executable), 'overflow'], check=True)
        print('TEC_FAN_FAULT_ENABLE=' + label + ': passed', flush=True)
    for invalid in ('2', '-1'):
        command = args.cc + ['-std=c99', '-I', str(root/'Core/INC'),
            '-DTEC_FAN_FAULT_ENABLE=' + invalid, '-c', str(source_path),
            '-o', str(Path(directory)/'invalid.o')]
        result = subprocess.run(command, capture_output=True, text=True)
        assert result.returncode != 0 and 'must be 0 or 1' in result.stderr, result.stderr
    print('Invalid numeric switch values rejected')
    if args.syntax_only:
        print('Syntax checks only; runtime assertions were NOT executed')
