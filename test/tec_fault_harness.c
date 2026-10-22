/* Included after the actual firmware control source by run_tec_fault_tests.py.
 * Hardware and PID math are stubbed; assertions exercise the real callback. */
static void reset_fixture(void)
{
    dew = 10000;
    cold = 45000; hot = 35000; rpm = 1000; fail_dac = 0; demand = 50;
    adc_ok = 1; adc_code = 0; fan_duty_seen = 0; fan_enabled = 0;
    for (unsigned i = 0; i < NVM_PARAM_COUNT; ++i) params[i] = s_defaults[i];
    TecControl_Init();
    s_p.temp_valid_min_millic = -20000;
    s_p.temp_valid_max_millic = 120000;
    s_p.hot_overtemp_millic = 80000;
    s_p.hot_danger_millic = 90000;
    s_p.control_period_ms = 500;
    s_p.fan_duty_base = s_p.fan_fault_min_duty = 30;
    s_p.fan_min_rpm = 500;
    s_p.en_off_pct = 8;
    s_p.dac_startup_pct = 10;
    s_p.ramp_step_percent = 5;
    s_p.dac_min_ctrl_mv = 760;
    s_p.dac_max_ctrl_mv = 1600;
    s_p.ff_enable = 0;
    s_p.cur_danger_ma = 3000;
}
/* --- parameter validation -------------------------------------------------
 * tec_params_load() runs 18 invariants over the NVRAM image; each violated one
 * falls back to the factory default, so a host write or a FLASH bit flip
 * cannot push the control math into a divide-by-zero, an inverted ramp or an
 * unsigned wrap.
 *
 * reset_fixture() is deliberately NOT used here: it overwrites s_p AFTER the
 * load (fan_duty_base = 30, dac window 760..1600, ...), which would hide the
 * very values under test. params_reset() only seeds params[] and reloads. */
static void params_reset(void)
{
    unsigned i;

    for (i = 0u; i < NVM_PARAM_COUNT; ++i) {
        params[ i ] = s_defaults[ i ];
    }
    TecControl_Init();
}

static void params_validation_tests(void)
{
    /* 1. Temperature envelope: outside -40..150 C -> factory default. */
    params_reset();
    params[ NV_TEC_HOT_OVERTEMP_MILLIC ] = 0x7FFFFFFFu;
    TecControl_Init();
    assert(s_p.hot_overtemp_millic == (int32_t)s_defaults[ NV_TEC_HOT_OVERTEMP_MILLIC ]);

    /* 2. target_offset has its own +/-20 C window, not the temperature one. */
    params_reset();
    params[ NV_TEC_TARGET_OFFSET_MILLIC ] = 25000u;
    TecControl_Init();
    assert(s_p.target_offset_millic == 0);

    /* 3. DAC window inverted -> both ends reset (span would wrap to ~2^32). */
    params_reset();
    params[ NV_TEC_DAC_MIN_CTRL_MV ] = 2000u;
    params[ NV_TEC_DAC_MAX_CTRL_MV ] = 1000u;
    TecControl_Init();
    assert(s_p.dac_min_ctrl_mv == (int32_t)s_defaults[ NV_TEC_DAC_MIN_CTRL_MV ]);
    assert(s_p.dac_max_ctrl_mv == (int32_t)s_defaults[ NV_TEC_DAC_MAX_CTRL_MV ]);

    /* 4. Fan ramp span inverted -> both reset (full <= base divides by 0). */
    params_reset();
    params[ NV_TEC_FAN_TEMP_BASE_MILLIC ] = 80000u;
    params[ NV_TEC_FAN_TEMP_FULL_MILLIC ] = 70000u;
    TecControl_Init();
    assert(s_p.fan_temp_base_millic == (int32_t)s_defaults[ NV_TEC_FAN_TEMP_BASE_MILLIC ]);
    assert(s_p.fan_temp_full_millic == (int32_t)s_defaults[ NV_TEC_FAN_TEMP_FULL_MILLIC ]);

    /* 5. Hot thresholds inverted -> the warning would never fire first. */
    params_reset();
    params[ NV_TEC_HOT_OVERTEMP_MILLIC ] = 90000u;
    params[ NV_TEC_HOT_DANGER_MILLIC ]   = 80000u;
    TecControl_Init();
    assert(s_p.hot_overtemp_millic == (int32_t)s_defaults[ NV_TEC_HOT_OVERTEMP_MILLIC ]);
    assert(s_p.hot_danger_millic == (int32_t)s_defaults[ NV_TEC_HOT_DANGER_MILLIC ]);

    /* 6. Non-positive current danger limit. */
    params_reset();
    params[ NV_TEC_CURRENT_DANGER_MA ] = 0u;
    TecControl_Init();
    assert(s_p.cur_danger_ma == (int32_t)s_defaults[ NV_TEC_CURRENT_DANGER_MA ]);

    /* 7. Non-positive environment compensation knee. */
    params_reset();
    params[ NV_TEC_ENV_COMP_TEMP_MILLIC ] = 0u;
    TecControl_Init();
    assert(s_p.env_comp_temp_millic == (int32_t)s_defaults[ NV_TEC_ENV_COMP_TEMP_MILLIC ]);

    /* 8. PID gains must be positive or TecPid_Init() rejects them. */
    params_reset();
    params[ NV_TEC_PID_KP_Q16 ] = 0u;
    TecControl_Init();
    assert(s_p.pid_kp > 0.0f);

    /* 9. Soft-start step outside 1..100 %. */
    params_reset();
    params[ NV_TEC_RAMP_STEP_PERCENT ] = 101u;
    TecControl_Init();
    assert(s_p.ramp_step_percent == (int32_t)s_defaults[ NV_TEC_RAMP_STEP_PERCENT ]);

    /* 10. Deadband percentage outside 0..100. */
    params_reset();
    params[ NV_TEC_EN_OFF_PCT ] = 101u;
    TecControl_Init();
    assert(s_p.en_off_pct == (int32_t)s_defaults[ NV_TEC_EN_OFF_PCT ]);

    /* 11. Base airflow percentage outside 0..100. */
    params_reset();
    params[ NV_TEC_FAN_DUTY_BASE ] = 101u;
    TecControl_Init();
    assert(s_p.fan_duty_base == (int32_t)s_defaults[ NV_TEC_FAN_DUTY_BASE ]);

    /* 12. Control period outside its supported range. */
    params_reset();
    params[ NV_TEC_CONTROL_PERIOD_MS ] = 1u;
    TecControl_Init();
    assert(s_p.control_period_ms == (int32_t)s_defaults[ NV_TEC_CONTROL_PERIOD_MS ]);

    /* 13. Plausibility window inverted -> is_temp_valid() would reject every
     *     reading and each cycle would fall back to the target. */
    params_reset();
    params[ NV_TEC_TEMP_VALID_MIN_MILLIC ] = 100000u;
    params[ NV_TEC_TEMP_VALID_MAX_MILLIC ] = 50000u;
    TecControl_Init();
    assert(s_p.temp_valid_min_millic == (int32_t)s_defaults[ NV_TEC_TEMP_VALID_MIN_MILLIC ]);
    assert(s_p.temp_valid_max_millic == (int32_t)s_defaults[ NV_TEC_TEMP_VALID_MAX_MILLIC ]);

    /* 14. Current plausibility below the danger limit. */
    params_reset();
    params[ NV_TEC_CURRENT_VALID_MAX_MA ] = 1000u;   /* default danger is 3000 */
    TecControl_Init();
    assert(s_p.current_valid_max_ma == (int32_t)s_defaults[ NV_TEC_CURRENT_VALID_MAX_MA ]);

    /* 15. Foldback gain of zero would turn the lift into a no-op. */
    params_reset();
    params[ NV_TEC_HOT_FB_GAIN_Q16 ] = 0u;
    TecControl_Init();
    assert(s_p.hot_fb_gain_q16 != 0u);

    puts("Parameter validation tests passed");
}

int main(int argc, char **argv)
{
    uint32_t ma = 0;
    unsigned edges;
    (void)argv;
    if (argc > 1) {
    /* All values pass the calibration envelope, but conversion exceeds u32. */
    reset_fixture(); adc_code = 4095;
    params[NV_TEC_CURRENT_ADC_VREF_MV] = 4096;
    params[NV_TEC_CURRENT_SHUNT_UOHM] = 125;
    params[NV_TEC_CURRENT_AMP_GAIN] = 1;
    params[NV_TEC_CURRENT_DIVIDER_NUM] = 1;
    params[NV_TEC_CURRENT_DIVIDER_DEN] = 131072;
    assert(!Studio_ADC1_ReadCurrentMilliamp(&ma) && ma == UINT32_MAX);
    TecControl_Cb(NULL);
    assert(!s_tec_enabled && fan_duty_seen == 100 && (s_alarm & TEC_ALARM_SENSOR));
        puts("Current conversion overflow tests passed");
        return 0;
    }
    params_validation_tests();

    reset_fixture();
    /* A freshly initialised PID must reseed its history from the REAL
     * measurement before its first update. The incremental P/D terms read a
     * seed that is not a measurement as a temperature step; with the target
     * used as the seed this was a one-cycle full-output pulse. The stub
     * records the measure passed to TecPid_Reset(), so the first control
     * cycle has to reset from the EMA-smoothed cold sample. */
    cold = 30000;
    reset_measure = 0.0f;
    TecControl_Cb(NULL);
    assert(reset_measure == -30000.0f);
    /* The NVRAM base airflow must be published as the fan's duty floor on
     * every parameter load (boot and live reload alike). Follow the default
     * rather than pinning it: retuning NV_TEC_FAN_DUTY_BASE must not turn this
     * red, only a load path that stops publishing it should. */
    assert(fan_min_duty == (uint8_t)s_defaults[NV_TEC_FAN_DUTY_BASE]);
    adc_code = 4000;
    assert(Studio_ADC1_ReadCurrentMilliamp(&ma) == 1);
    assert(ma == 3516);   /* ADC=4000, NVRAM divider 1:2 (div-calibration fix) */
#if TEC_FAN_FAULT_ENABLE
    reset_fixture();
    rpm = 0;
    for (int i = 0; i < 24; ++i) TecControl_Cb(NULL);
    assert(s_fan_stalled && !s_tec_enabled);
    edges = enable_edges;
    for (int i = 0; i < 100; ++i) {
        TecControl_ClearAlarm();
        TecControl_Cb(NULL);
        assert(!s_tec_enabled && (s_alarm & TEC_ALARM_FAN_FAULT));
    }
    assert(enable_edges == edges);
    rpm = 1000;
    TecControl_Cb(NULL);
    assert(s_tec_enabled && !s_fan_stalled);
    /* Deadband cycling must not repeatedly award a startup grace. */
    reset_fixture(); rpm = 0;
    for (int i = 0; i < 80; ++i) {
        demand = (i % 2) ? 0 : 50;
        TecControl_Cb(NULL);
    }
    assert(s_fan_stalled && !s_tec_enabled);
#else
    reset_fixture(); rpm = 0; tach_reads = 0;
    for (int i = 0; i < 200; ++i) {
        TecControl_Cb(NULL);
        assert(s_tec_enabled && !(s_alarm & TEC_ALARM_FAN_FAULT));
    }
    assert(tach_reads == 0); /* bench mode must not consult tach feedback */
    assert(fan_duty_seen == tec_fan_duty_from_hot(hot));
#endif
    /* Overtemperature alone must still shut down in both build modes. */
    reset_fixture(); hot = 95000; TecControl_Cb(NULL);
    assert(!s_tec_enabled && fan_duty_seen == 100 && (s_alarm & TEC_ALARM_OVERTEMP));
    reset_fixture(); TecControl_Cb(NULL);
    cold = -40000; TecControl_Cb(NULL);
    assert(!s_tec_enabled && (s_alarm & TEC_ALARM_SENSOR));
    cold = 200000; TecControl_Cb(NULL);
    assert(!s_tec_enabled);
    cold = 30000; TecControl_Cb(NULL);
    assert(s_tec_enabled && reset_measure == -30000);
    reset_fixture(); TecControl_Cb(NULL);
    fail_dac = 1; TecControl_Cb(NULL);
    assert(!s_tec_enabled && (s_alarm & TEC_ALARM_DAC_FAULT));
    edges = enable_edges;
    for (int i = 0; i < 10; ++i) TecControl_Cb(NULL);
    assert(enable_edges == edges && !s_tec_enabled);
    fail_dac = 0; TecControl_Cb(NULL);
    assert(s_tec_enabled);
    /* Before the first successful DAC write there is no duty to report, and
     * the host register is a PERCENTAGE: the old 0xFF "unknown" sentinel
     * surfaced on the bus as 255 %. The getter must stay in 0..100 even when
     * the boot park write fails and nothing was ever acknowledged. */
    fail_dac = 1;
    TecControl_Init();                 /* the park write fails: no duty known */
    assert(TecControl_GetDacPercent() == 0u);
    fail_dac = 0;
    /* ADC timeout must cool an already hot heatsink, not return at old PWM. */
    reset_fixture(); TecControl_Cb(NULL);
    hot = 95000; adc_ok = 0; TecControl_Cb(NULL);
    assert(!s_tec_enabled && fan_enabled && fan_duty_seen == 100);
    assert((s_alarm & (TEC_ALARM_SENSOR | TEC_ALARM_OVERTEMP)) ==
           (TEC_ALARM_SENSOR | TEC_ALARM_OVERTEMP));
    adc_ok = 1; hot = 35000; TecControl_Cb(NULL);
    assert(s_tec_enabled);
    /* A valid but implausible sample takes the same safe path. */
    adc_code = 4000; s_p.current_valid_max_ma = 3200;
    TecControl_Cb(NULL);
    assert(!s_tec_enabled && fan_duty_seen == 100 && (s_alarm & TEC_ALARM_SENSOR));
    /* Genuine in-window overcurrent still uses its own latch/alarm. */
    reset_fixture(); adc_code = 4000;
    TecControl_Cb(NULL);
    assert(!s_tec_enabled && (s_alarm & TEC_ALARM_OVERCURRENT));
    /* An uncalibrated ADC is a fail-safe condition, and this harness compiles
     * the REAL current path (the temperature getters are stubbed above, so
     * their calibration gate is not reachable from here). An invalid sample
     * must be reported - never a silent 0 mA - because 0 mA is a legitimate
     * TEC-off reading and would let the overcurrent guard run blind. */
    reset_fixture();
    s_calib_failed = 1u;
    assert(Studio_ADC1_ReadCurrentMilliamp(&ma) == 0u && ma == 0u);
    TecControl_Cb(NULL);
    assert(!s_tec_enabled && (s_alarm & TEC_ALARM_SENSOR));
    s_calib_failed = 0u;
    /* Clamp the 64-bit foldback before narrowing. */
    reset_fixture(); hot = 100000;
    s_p.hot_overtemp_millic = 0; s_p.hot_danger_millic = 110000;
    s_p.hot_fb_gain_q16 = UINT32_MAX; s_p.hot_fb_max_millic = 200000;
    TecControl_Cb(NULL);
    /* The foldback adds the clamped lift to the DYNAMIC base target, so the
     * expected value follows s_p.target_base_millic, not a fixed constant:
     * base + hot_fb_max. This comment always said so; the assert below used a
     * literal (245000 = 45000 + 200000) and only passed while the default
     * happened to be 45 C. */
    assert(target_mc == s_p.target_base_millic + s_p.hot_fb_max_millic);
    /* Entering the hold from high power keeps driving (no min-duty clamp). */
    reset_fixture(); demand = 80;
    for (int i = 0; i < 30; ++i) TecControl_Cb(NULL);
    assert(s_dac_percent == 80);
    edges = enable_edges; cold = 12000;
    TecControl_Cb(NULL);
    assert(s_dew_hold && s_tec_enabled && s_dac_percent == 80);
    for (int i = 0; i < 30; ++i) TecControl_Cb(NULL);
    assert(s_dac_percent == 80 && s_tec_enabled && enable_edges == edges);
    /* Dew hold with zero demand: EN deadband cuts TEC_VEN (no duty floor). */
    reset_fixture(); cold = 12000; demand = 0;
    for (int i = 0; i < 20; ++i) TecControl_Cb(NULL);
    assert(s_dew_hold && !s_tec_enabled && s_dac_percent == 0);
    assert(s_alarm & TEC_ALARM_DEWPOINT);
    edges = enable_edges;
    for (int i = 0; i < 100; ++i) {
        cold = (i % 2) ? 11900 : 12500;
        TecControl_Cb(NULL);
        assert(s_dew_hold && !s_tec_enabled && s_dac_percent == 0);
    }
    assert(enable_edges == edges); /* no enable chatter at the floor */
    cold = 13000; demand = 80; TecControl_Cb(NULL);
    assert(!s_dew_hold && s_tec_enabled);
    assert(s_dac_percent == 15); /* first-enable anchor 10 + ramp 5 */
    assert(target_mc >= 12000);
    /* Missing dew sample latches the hold; FF stays disabled during it. */
    dew = INT32_MIN; s_p.ff_enable = 1; s_p.ff_gain = 100;
    for (int i = 0; i < 30; ++i) TecControl_Cb(NULL);
    assert(s_dew_hold && s_tec_enabled && s_dac_percent == 80);
    assert(s_alarm & TEC_ALARM_SENSOR);
    /* Other faults still win over the dew hold. */
    hot = 95000; TecControl_Cb(NULL);
    assert(!s_tec_enabled && (s_alarm & TEC_ALARM_OVERTEMP));
    hot = 35000; adc_code = 4000; TecControl_Cb(NULL);
    assert(!s_tec_enabled && (s_alarm & TEC_ALARM_OVERCURRENT));
    adc_code = 0; fail_dac = 1; TecControl_Cb(NULL);
    assert(!s_tec_enabled && (s_alarm & TEC_ALARM_DAC_FAULT));

    /* A parameter written over the I2C window must take effect at runtime:
     * no reboot, and within one control cycle of the generation moving. */
    reset_fixture(); demand = 50;
    assert((int32_t)params[NV_TEC_EN_OFF_PCT] == 8);
    for (int i = 0; i < 10; ++i) TecControl_Cb(NULL);
    assert(s_tec_enabled && s_dac_percent == 50);
    params[NV_TEC_EN_OFF_PCT] = 60;     /* duty 50 is now inside the deadband */
    nv_cache_gen++;                     /* the host write bumps the cache gen */
    TecControl_Cb(NULL);
    assert(!s_tec_enabled);             /* live-reloaded: EN dropped this cycle */

    /* An unrelated slot must NOT re-initialise the PID: TecPid_Init() clears
     * the integrator and history, so resetting a running controller on every
     * parameter write is exactly what the guard has to prevent. */
    {
        unsigned before = pid_inits;
        for (int i = 0; i < 8; ++i) {
            params[NV_TEC_DEWPOINT_MARGIN_MILLIC]++;   /* unrelated to the PID */
            nv_cache_gen++;
            TecControl_Cb(NULL);
        }
        assert(pid_inits == before);
    }
    /* A real gain change must go the other way: the new gains have to reach the
     * controller (re-initialising, which is the documented cost). */
    {
        unsigned before = pid_inits;
        /* This block asserts that duty 50 drives the TEC, so the EN deadband
         * has to sit below it again: the deadband case above left the live
         * en_off_pct at 60, which the reload carries across fixtures. */
        params[NV_TEC_EN_OFF_PCT] = 8;
        params[NV_TEC_PID_KP_Q16] = NVM_Q16(2.0f);
        nv_cache_gen++;
        TecControl_Cb(NULL);
        assert(pid_inits == before + 1);
        assert(s_tec_enabled);          /* duty 50 is outside the deadband again */
    }
    /* A gain reload rebuilds the PID, so it must reseed the history from the
     * measurement exactly like the boot path - not from the target. */
    {
        reset_fixture();
        cold = 28000;
        TecControl_Cb(NULL);            /* boot seed consumed here */
        params[NV_TEC_PID_KP_Q16] = NVM_Q16(0.5f);
        nv_cache_gen++;
        reset_measure = 0.0f;
        TecControl_Cb(NULL);            /* gain reload must reseed */
        assert(reset_measure == -28000.0f);
    }

    /* DAC_MIN/MAX are live-reloadable calibration points: the same duty maps
     * to a different voltage, so the percentage cache must not suppress the
     * rewrite. The endpoint change drops EN, parks on the NEW zero-current
     * end, and re-anchors through the normal soft start instead of stepping
     * the TEC voltage straight to the re-mapped value. */
    {
        reset_fixture();
        demand = 50;
        cold = 60000;
        for (int i = 0; i < 12; ++i) TecControl_Cb(NULL);
        assert(s_tec_enabled && s_dac_percent == 50);
        assert(dac_mv == 1180);         /* old window [760,1600] at 50 % */
        params[NV_TEC_DAC_MAX_CTRL_MV] = 2500;
        nv_cache_gen++;
        dac_writes = 0;
        TecControl_Cb(NULL);            /* reload: park(0) + anchor(10) + 15 */
        assert(s_tec_enabled && s_dac_percent == 15);
        assert(dac_mv == 2239);         /* 2500 - 15 % of 1740 = 2239 */
        assert(dac_writes == 3);        /* park, anchor and ramp write */
        for (int i = 0; i < 10; ++i) TecControl_Cb(NULL);
        assert(s_dac_percent == 50);
        assert(dac_mv == 1630);         /* 2500 - 50 % of 1740 = 1630 */
        assert(s_tec_enabled);
    }

    /* The loop period is owned by the scheduler, so a mid-run write to it must
     * NOT reach the fan-stall timers and rescale their millisecond maths. */
    assert(s_p.control_period_ms == 500);
    params[NV_TEC_CONTROL_PERIOD_MS] = 5000;
    nv_cache_gen++;
    TecControl_Cb(NULL);
    assert(s_p.control_period_ms == 500);
    params[NV_TEC_CONTROL_PERIOD_MS] = 500;
    nv_cache_gen++;

    /* Every value derived from a parameter must be computed AFTER the reload:
     * a host write to EN_OFF_PCT must move the EN-deadband cut within one
     * cycle. demand=50 sits below the new threshold 60, so the live write
     * drops TEC_VEN immediately (covered above); here the same write moves
     * the dew-hold release band: cold below dew+margin keeps the hold, and
     * the raised target still applies after the reload. */
    reset_fixture(); demand = 0; cold = 12000;   /* at the floor: dew hold */
    for (int i = 0; i < 20; ++i) TecControl_Cb(NULL);
    assert(s_dew_hold && !s_tec_enabled && s_dac_percent == 0); /* demand 0 < 8 */
    params[NV_TEC_EN_OFF_PCT] = 20;
    nv_cache_gen++;
    TecControl_Cb(NULL);                          /* first cycle after the write */
    assert(s_dew_hold && !s_tec_enabled && s_dac_percent == 0); /* still cut */
    demand = 15;                                   /* now below EN_OFF 20 */
    TecControl_Cb(NULL);
    assert(!s_tec_enabled);
    demand = 25;                                   /* above EN_OFF 20 -> re-enable */
    TecControl_Cb(NULL);
    assert(s_tec_enabled);

    /* Hysteresis: the turn-on point sits TEC_EN_ON_HYST_PCT above EN_OFF, so a
     * demand that only just clears the cut must NOT restart the converter -
     * with a single threshold it did, once per control cycle. */
    demand = 10; TecControl_Cb(NULL);
    assert(!s_tec_enabled);                        /* below the cut: off        */
    demand = 20 + TEC_EN_ON_HYST_PCT - 1; TecControl_Cb(NULL);
    assert(!s_tec_enabled);                        /* inside the band: still off */
    demand = 20 + TEC_EN_ON_HYST_PCT; TecControl_Cb(NULL);
    assert(s_tec_enabled);                         /* past off + hyst: on        */

    /* Cold-side EMA: the PID feedback follows the smoothed cold temperature,
     * not a single noisy ADC sample. The expected step is derived from
     * TEC_COLD_EMA_DIV rather than hardcoded, so retuning the filter (DIV 8,
     * 16, 32 ...) cannot turn this regression red: a one-cycle 1 C spike must
     * move the PID input by only 1/DIV of it. */
    reset_fixture(); cold = 45000;
    for (int i = 0; i < 8; ++i) TecControl_Cb(NULL);
    assert(pid_measure == -45000.0f);              /* EMA settled at seed */
    cold = 46000;                                   /* one-cycle spike */
    TecControl_Cb(NULL);
    assert(pid_measure == -(45000.0f + (float)(1000 / (int32_t)TEC_COLD_EMA_DIV)));
    cold = 45000;
    for (int i = 0; i < 40; ++i) TecControl_Cb(NULL);
    assert(pid_measure > -45020.0f && pid_measure <= -45000.0f);

    /* TARGET_BASE == 0 is a MODE SELECTOR ("track the dew point"): the target
     * IS the dew-point floor (dew + margin), with no environment/SoC
     * compensation on top, and TARGET_OFFSET still applies afterwards (a
     * NEGATIVE offset is what crosses below the floor). */
    reset_fixture(); cold = 60000; dew = 50000;      /* floor = 52000 */
    s_p.target_base_millic = 0;
    s_p.target_offset_millic = 0;
    s_p.env_comp_temp_millic = 20000;                /* would add 20 C if used */
    TecControl_Cb(NULL);
    assert(target_mc == 52000);                      /* exactly the floor */
    s_p.target_offset_millic = -5000;
    TecControl_Cb(NULL);
    assert(target_mc == 47000);                      /* offset crosses the floor */

    /* Tracking mode with an unusable humidity sample must NOT collapse the
     * setpoint: it holds the last valid floor (rare: a dead AHT20 must not
     * become a full-cooling command). */
    dew = INT32_MIN;                                 /* "no sample" sentinel */
    for (int i = 0; i < 3; ++i) TecControl_Cb(NULL);
    assert(target_mc == 52000 - 5000);               /* holds floor, offset kept */
    assert(s_alarm & TEC_ALARM_SENSOR);

    /* And before the very first valid sample the seed is "no cooling", so a
     * board that boots with no humidity reading stays off. */
    reset_fixture();
    params[NV_TEC_TARGET_BASE_MILLIC] = 0;
    TecControl_Init();                               /* reloads params, seeds */
    dew = INT32_MIN;                                 /* still no valid sample */
    TecControl_Cb(NULL);
    assert(target_mc == TEC_TEMP_ENVELOPE_MAX_MILLIC);

    /* The NORMAL target mode must hold the last valid floor too. The P1 case:
     * dew 33 C + 2 C margin holds the target at 35 C while the uncompensated
     * base asks for 10 C; when the AHT20 sample expires, falling back to the
     * base would resume cooling the floor had just held off. */
    reset_fixture();
    cold = 30000; dew = 33000; demand = 0;
    s_p.target_base_millic = 10000;
    s_p.target_offset_millic = 0;
    TecControl_Cb(NULL);
    assert(s_dew_hold && target_mc == 35000);        /* floor = 33000 + 2000 */
    dew = INT32_MIN;                                 /* sample expires */
    for (int i = 0; i < 4; ++i) TecControl_Cb(NULL);
    assert(target_mc == 35000);                      /* NOT the 10 C base */
    assert(s_alarm & TEC_ALARM_SENSOR);
    assert(s_alarm & TEC_ALARM_DEWPOINT);
    /* Before the first valid sample in normal mode the target is the
     * "no cooling" seed, not the unprotected base either. */
    reset_fixture();
    s_p.target_base_millic = 10000;
    s_p.target_offset_millic = 0;
    dew = INT32_MIN;
    TecControl_Cb(NULL);
    assert(target_mc == TEC_TEMP_ENVELOPE_MAX_MILLIC);

    /* Non-zero base keeps the legacy path (compensations included). */
    reset_fixture(); cold = 60000; dew = 50000;
    s_p.target_base_millic = 60000;
    s_p.target_offset_millic = 0;
    s_p.env_comp_temp_millic = 20000;                /* env 25000 -> +2.5 C */
    TecControl_Cb(NULL);
    assert(target_mc == 62500);                      /* base + (env-knee)/2 */

    /* Plain arithmetic, the way the operator reads it: target + offset.
     * Base 25000 (above the 12000 dew floor), offset +5000 -> 30000. */
    reset_fixture(); cold = 30000; dew = 10000;      /* floor = 12000 */
    s_p.target_base_millic = 25000;
    s_p.target_offset_millic = 5000;
    TecControl_Cb(NULL);
    assert(target_mc == 30000);
    s_p.target_offset_millic = -5000;
    TecControl_Cb(NULL);
    assert(target_mc == 20000);

    /* Fixed target offset (TARGET_OFFSET): a SIGNED +/-20 C correction added to
     * the target (real target = target + offset), so POSITIVE raises it and
     * NEGATIVE lowers it - and only a negative value can buy the bounded
     * excursion below the dew-point floor. Floor here is dew(50000) +
     * margin(2000) = 52000, above the 45000 base target, so the floor clamp
     * sets 52000 first and the offset is added on top.
     * 0 keeps the legacy behaviour. */
    reset_fixture(); cold = 12000; dew = 50000;
    s_p.target_offset_millic = 0;
    for (int i = 0; i < 3; ++i) TecControl_Cb(NULL);
    assert(s_dew_hold && target_mc == 52000);        /* legacy: target == floor */
    s_p.target_offset_millic = 5000;                 /* POSITIVE: raise */
    for (int i = 0; i < 3; ++i) TecControl_Cb(NULL);
    assert(s_dew_hold && target_mc == 57000);
    s_p.target_offset_millic = -5000;                /* NEGATIVE: lower, crosses */
    for (int i = 0; i < 3; ++i) TecControl_Cb(NULL);
    assert(s_dew_hold && target_mc == 47000);
    s_p.target_offset_millic = -TEC_TARGET_OFFSET_MAX_MILLIC;
    for (int i = 0; i < 3; ++i) TecControl_Cb(NULL);
    assert(target_mc == 52000 - TEC_TARGET_OFFSET_MAX_MILLIC);   /* cap = 20 C */
    s_p.target_offset_millic = TEC_TARGET_OFFSET_MAX_MILLIC;
    for (int i = 0; i < 3; ++i) TecControl_Cb(NULL);
    assert(target_mc == 52000 + TEC_TARGET_OFFSET_MAX_MILLIC);   /* +20 C cap */

    /* The hot-side foldback lift is applied AFTER the offset, so no target
     * offset can cancel the heatsink derating. hot 85000 is 5 C above the
     * 80000 knee; gain 2.0 -> lift 10000, which must survive in full. The
     * expectations are written against s_p.target_base_millic so a retuned
     * base default moves them along instead of failing the test. */
    reset_fixture(); cold = 30000; dew = 10000; hot = 85000;
    s_p.target_offset_millic = 0;
    for (int i = 0; i < 3; ++i) TecControl_Cb(NULL);
    assert((s_alarm & TEC_ALARM_HOT_WARNING) &&
           target_mc == s_p.target_base_millic + 10000);
    s_p.target_offset_millic = -TEC_TARGET_OFFSET_MAX_MILLIC;
    for (int i = 0; i < 3; ++i) TecControl_Cb(NULL);
    assert((s_alarm & TEC_ALARM_HOT_WARNING) &&
           target_mc == s_p.target_base_millic + 10000 - TEC_TARGET_OFFSET_MAX_MILLIC);
    /* Undo the offset again: the lift is still exactly the full 10000, i.e.
     * nothing was absorbed while the offset was active. */
    s_p.target_offset_millic = 0;
    for (int i = 0; i < 3; ++i) TecControl_Cb(NULL);
    assert(target_mc == s_p.target_base_millic + 10000);

    /* Range gate: +/-20 C is the accepted window; anything outside falls back
     * to the 0 default, so a corrupt/misscaled slot cannot move the target
     * arbitrarily. */
    params[NV_TEC_TARGET_OFFSET_MILLIC] = 0u;
    tec_params_load(&s_p);
    assert(s_p.target_offset_millic == 0);
    params[NV_TEC_TARGET_OFFSET_MILLIC] = TEC_TARGET_OFFSET_MAX_MILLIC;
    tec_params_load(&s_p);
    assert(s_p.target_offset_millic == TEC_TARGET_OFFSET_MAX_MILLIC);
    params[NV_TEC_TARGET_OFFSET_MILLIC] = (uint32_t)(int32_t)(-TEC_TARGET_OFFSET_MAX_MILLIC);
    tec_params_load(&s_p);
    assert(s_p.target_offset_millic == -TEC_TARGET_OFFSET_MAX_MILLIC);
    params[NV_TEC_TARGET_OFFSET_MILLIC] = (uint32_t)(int32_t)-1;   /* -1 is legal */
    tec_params_load(&s_p);
    assert(s_p.target_offset_millic == -1);
    params[NV_TEC_TARGET_OFFSET_MILLIC] = TEC_TARGET_OFFSET_MAX_MILLIC + 1u;
    tec_params_load(&s_p);
    assert(s_p.target_offset_millic == 0);
    params[NV_TEC_TARGET_OFFSET_MILLIC] = (uint32_t)(int32_t)(-TEC_TARGET_OFFSET_MAX_MILLIC - 1);
    tec_params_load(&s_p);
    assert(s_p.target_offset_millic == 0);

    /* Cold-sensor fault recovery must reseed the EMA, not just the PID: the
     * filter is frozen for the whole fault, so without the reseed the first
     * post-recovery cycle would reset the PID to the real temperature and
     * then immediately feed it the pre-fault value. */
    reset_fixture(); cold = 30000;
    for (int i = 0; i < 20; ++i) TecControl_Cb(NULL);
    assert(pid_measure == -30000.0f);
    cold = -40000;                                  /* open sensor, 40 cycles */
    for (int i = 0; i < 40; ++i) TecControl_Cb(NULL);
    cold = 45000;                                   /* recovered, really 45 C */
    TecControl_Cb(NULL);
    assert(reset_measure == -45000.0f);             /* PID reset from raw */
    assert(pid_measure == -45000.0f);               /* EMA reseeded to match */

    /* Same contract on the fan ramp: an invalid hot reading freezes its EMA
     * (the fault path returns before the filter update), so recovery must
     * reseed it or the fan restarts from a pre-fault temperature. */
    reset_fixture(); hot = 35000;
    for (int i = 0; i < 20; ++i) TecControl_Cb(NULL);
    assert(fan_duty_seen == 30);                    /* base airflow */
    hot = 200000;                                   /* out of the valid window */
    for (int i = 0; i < 40; ++i) TecControl_Cb(NULL);
    assert(fan_duty_seen == 100);                   /* fault: full airflow */
    hot = 50000;                                    /* recovered: ramp says 65 */
    TecControl_Cb(NULL);
    assert(fan_duty_seen == tec_fan_duty_from_hot(50000));
    assert(fan_duty_seen == 65);

    /* Fan noise shaping (EMA + hysteresis). With hot fixed at 42 C the pure
     * ramp gives 30 + (2/20)*70 = 37 %. A small hot-side nudge that moves
     * the demand by ~1 % must NOT move the fan (inside the 2 % deadband); a
     * real +2 C step must cross the band and move the duty up. */
    reset_fixture(); hot = 42000;
    for (int i = 0; i < 8; ++i) TecControl_Cb(NULL);
    assert(fan_duty_seen == 37);
    hot = 42300;                                  /* +0.3 C -> ~+1 % demand */
    for (int i = 0; i < 8; ++i) TecControl_Cb(NULL);
    assert(fan_duty_seen == 37);                  /* inside the hysteresis band */
    hot = 44000;                                  /* +2 C from the settled EMA */
    for (int i = 0; i < 30; ++i) TecControl_Cb(NULL);
    assert(fan_duty_seen > 37);                   /* crossed the band */

    puts("TEC fault callback tests passed");
    return 0;
}
