#include "../src/shadow.h"
#include <assert.h>
#include <string.h>

static void test_game_handover(void) {
    cp_shadow_t s = {0};
    char row[112];
    engine_input_t in = {.src=CHG_SRC_WIRED, .screen=SCREEN_INTERACTIVE, .temp_deci_c=405,
        .current_ma=2000, .soc=30, .app_is_game=true};
    engine_decision_t d = {.state=ARB_GAME_CAP, .target_ma=2000, .thermal_ceiling_ma=6000,
        .active_wall_deci_c=400};
    for (int i=0; i<=120; i++) {
        in.now_s = i;
        shadow_sample(&s, true, &in, &d, 1000, true, row);
    }
    assert(s.cap == 1000 && strstr(row, ",game,ready,1000,"));
    d.state = ARB_THERMAL;
    d.target_ma = 1600;
    in.now_s++;
    shadow_sample(&s, true, &in, &d, 1000, true, row);
    assert(s.tick == 122 && strstr(row, ",game,ready,1000,"));
    in.app_is_game = false;
    in.now_s++;
    shadow_sample(&s, true, &in, &d, 1000, true, row);
    assert(s.tick == 1 && strstr(row, ",screen,warming,"));
    in.now_s = NAN;
    shadow_sample(&s, true, &in, &d, 1000, true, row);
    assert(!s.tick && strstr(row, ",paused,"));
    puts("PASS: continuous game arbitration, real scene change and invalid clock");
}

static void test_step_limits(void) {
    cp_shadow_t s = {0};
    char row[112];
    engine_input_t in = {.src=CHG_SRC_WIRED, .screen=SCREEN_INTERACTIVE, .temp_deci_c=402,
        .current_ma=3000, .soc=40};
    engine_decision_t d = {.state=ARB_THERMAL, .target_ma=3000, .thermal_ceiling_ma=5000,
        .active_wall_deci_c=400};
    for (int i=0; i<=40; i++) {
        in.now_s = i;
        shadow_sample(&s, true, &in, &d, 1000, true, row);
    }
    assert(s.cap == 2750); /* Ordinary screen, not game slew. */
    for (int i=41; i<=130; i++) {
        in.now_s = i;
        if (i <= 43) in.temp_deci_c -= 5;
        d.target_ma = i == 41 ? 1500 : 3000;
        in.current_ma = 1500;
        shadow_sample(&s, true, &in, &d, 1000, true, row);
        assert(s.observer.ready && s.cap <= d.target_ma);
        if (i < 121) assert(s.cap == 1500);
    }
    assert(s.cap == 1900);
    in.current_ma = 1100;
    for (int i=131; i<=240; i++) {
        in.now_s = i;
        shadow_sample(&s, true, &in, &d, 1000, true, row);
        assert(s.cap <= 1900);
    }
    in.now_s++;
    shadow_sample(&s, true, &in, &d, 2200, true, row);
    assert(s.tick == 1 && strstr(row, ",warming,"));
    puts("PASS: screen slew, immediate engine clamp, reversal wait, acceptance taper and floor reset");
}

static void test_sensor_step(void) {
    cp_observer_t o = {0};
    engine_input_t in = {.screen=SCREEN_IDLE, .current_ma=2500};
    int cap = 2500, drops = 0;
    for (int i=0; i<90; i++) {
        in.temp_deci_c = i<50 ? 427 : 428;
        int next = tide_adapt(&o, &in, i, 430, cap, 5000, 1000, false);
        if (next < cap) ++drops;
        cap = next;
    }
    assert(drops == 1 && cap == 2000);
    puts("PASS: one quantized rise does not trigger repeated cuts across overlapping windows");
}

static void test_sensor_noise(void) {
    cp_observer_t o = {0};
    engine_input_t in = {.screen=SCREEN_IDLE, .current_ma=2500};
    int cap = 2500;
    for (int t=0; t<=120; ++t) {
        in.temp_deci_c = 425 + (t%3)-1;
        cap = tide_adapt(&o, &in, t, 430, cap, 5000, 1000, false);
        assert(cap == 2500 && !o.external);
    }
    assert(o.ready && fabs(o.net_w - 0.1875) < 1e-6);
    for (int t=121; t<=130; ++t) {
        in.temp_deci_c = t==130 ? 430 : 425;
        cap = tide_adapt(&o, &in, t, 430, cap, 5000, 1000, false);
    }
    assert(cap < 2500); /* Filtering cannot hide a reading at the wall. */
    puts("PASS: jitter rejection preserves the hot reading and does not invent external heating");
}

static void test_fast_approach(void) {
    cp_observer_t o = {0};
    engine_input_t in = {.screen=SCREEN_IDLE, .current_ma=12000};
    int cap = 12000;
    for (int t=0; t<=50; ++t) {
        in.temp_deci_c = 396 + (t*3)/10;
        int next = tide_adapt(&o, &in, t, 430, cap, 12000, 1000, false);
        if (t == 40 || t == 50) assert(next < cap);
        cap = next;
    }
    puts("PASS: rapid rise near the wall permits two consecutive tightening decisions");
}

static void test_guard_band(void) {
    engine_input_t in = {.screen=SCREEN_IDLE, .current_ma=2500};
    for (int edge=50; edge<=150; edge+=100) {
        for (int gap=3; gap<=6; ++gap) {
            cp_observer_t o = {0};
            int cap = 2500;
            for (int t=0; t<=edge+30; ++t) {
                in.temp_deci_c = 430-gap-(t < edge);
                cap = tide_adapt(&o, &in, t, 430, cap, 2500, 1000, false);
                if (t < edge) assert(cap == 2500);
            }
            assert(cap == (edge == 150 || gap == 5 ? 2250 : gap == 6 ? 2500 : 2000));
        }
    }
    for (int rise=5; rise<=8; rise++) {
        cp_observer_t o = {0};
        int cap = 8000;
        for (int t=0; t<=50; t++) {
            in.temp_deci_c = 405-rise+(t > 10 ? (t-10)*rise/40 : 0);
            cap = tide_adapt(&o, &in, t, 430, cap, 8000, 1000, false);
            if (t == 40) assert(cap == (rise == 5 ? 7600 : 7000));
        }
        assert(cap == (rise >= 6 ? 6000 : 7600));
    }
    puts("PASS: non-game sensor reserve, isolated single-count rise and rapid approach threshold");
}

static void test_noisy_rise(void) {
    const int currents[] = {2499, 2500, 2999, 3000};
    for (int i=0; i<4; ++i) {
        int ma = currents[i];
        for (int rising=0; rising<=1; ++rising) {
            cp_observer_t o = {0};
            engine_input_t in = {.screen=SCREEN_IDLE, .current_ma=ma};
            int cap = ma;
            for (int t=0; t<=100; ++t) {
                in.temp_deci_c = 424 - (rising && t <= 20) + t%3 - 1;
                cap = tide_adapt(&o, &in, t, 430, cap, ma, 1000, false);
                int cut = ma == 3000 ? 500 : ma >= 2500 ? 250 : 0;
                assert(cap == ma - (rising && t >= 40 ? cut : 0));
            }
        }
    }
    puts("PASS: noisy approach adds both reserves only with a rising fit and sufficient measured current");
}

static void test_high_current_reserve(void) {
    for (int ma=9999; ma<=10000; ++ma) {
        for (int screen=0; screen<=1; ++screen) {
            cp_observer_t o = {0};
            engine_input_t in = {.screen=screen ? SCREEN_INTERACTIVE : SCREEN_IDLE, .current_ma=ma};
            int cap = 10000;
            for (int t=0; t<=40; ++t) {
                in.temp_deci_c = 377 + t/5;
                cap = tide_adapt(&o, &in, t, 430, cap, 10000, 1000, false);
            }
            assert(o.lead_c == .8);
            assert(cap == (!screen && ma == 10000 ? 9300 : 10000));
        }
    }
    puts("PASS: sustained idle rise reserves a second forecast at 10 A without doubling logged lead");
}

static void test_recent_heating(void) {
    for (int ma=7999; ma<=8000; ++ma) {
        for (int edges=3; edges<=4; ++edges) {
            cp_observer_t o = {0};
            engine_input_t in = {.screen=SCREEN_IDLE, .current_ma=ma};
            int cap = ma;
            for (int t=0; t<=40; ++t) {
                in.temp_deci_c = 387 + (t*edges/40)*8/edges;
                cap = tide_adapt(&o, &in, t, 430, cap, ma, 1000, false);
            }
            assert(cap == (ma == 8000 && edges == 4 ? 7400 : ma));
        }
    }
    /* Identical last ten seconds, but different preceding current. */
    for (int loaded=0; loaded<=1; ++loaded) {
        cp_observer_t o = {0};
        engine_input_t in = {.screen=SCREEN_IDLE};
        int cap = 8500;
        for (int t=0; t<=40; ++t) {
            in.current_ma = t <= 30 ? (loaded ? 8600 : 8500) : 6000;
            in.temp_deci_c = 387 + t/5;
            cap = tide_adapt(&o, &in, t, 430, cap, 8500, 1000, false);
        }
        assert(cap == (loaded ? 7500 : 8500));
    }
    puts("PASS: recent heating uses the 40 s RMS threshold and multiple rising edges after a current cut");
}

static void test_long_drift(void) {
    for (int ma=2299; ma<=2300; ++ma) {
        for (int jitter=0; jitter<=1; ++jitter) {
            for (int rise=1; rise<=2; ++rise) {
                cp_observer_t o = {0};
                engine_input_t in = {.screen=SCREEN_IDLE, .current_ma=ma};
                int cap = 2300;
                for (int t=0; t<=160; ++t) {
                    in.temp_deci_c = 424 - (t <= 40 ? rise : t <= 150);
                    if (jitter && t > 120 && t <= 150) in.temp_deci_c += t%3-1;
                    cap = tide_adapt(&o, &in, t, 430, cap, 2300, 1000, false);
                    bool confirmed = t == 160 && ma == 2300 && (!jitter || rise == 2);
                    assert(cap == (confirmed ? 2050 : 2300));
                }
            }
        }
    }
    puts("PASS: two-minute drift needs complete history, measured 2.3 A and stronger evidence under jitter");
}

static void test_idle_recovery(void) {
    for (int ma=2499; ma<=2500; ++ma) {
        for (int end=419; end<=420; ++end) {
            cp_observer_t o = {0};
            engine_input_t in = {.screen=SCREEN_IDLE, .current_ma=ma, .temp_deci_c=end};
            int cap = ma;
            for (int t=0; t<=100; ++t) cap = tide_adapt(&o, &in, t, 430, cap, 5000, 1000, false);
            assert(cap-ma == (end == 419 ? 400 : ma == 2500 ? 100 : 200));
        }
    }
    puts("PASS: idle recovery slows at a 2.5 A cap without restricting recovery a full degree away");
}

static void test_quiet_hold(void) {
    for (int ma=1999; ma<=2000; ++ma) {
        cp_observer_t o = {0};
        engine_input_t in = {.screen=SCREEN_IDLE, .current_ma=ma, .temp_deci_c=426};
        int cap = 2000;
        for (int t=0; t<=340; ++t) {
            cap = tide_adapt(&o, &in, t, 430, cap, 2000, 1000, false);
            assert(cap == (ma == 2000 && t >= 300 ? 1900 : 2000));
        }
    }
    for (int edge=290; edge<=300; edge+=10) {
        cp_observer_t o = {0};
        engine_input_t in = {.screen=SCREEN_IDLE, .current_ma=2500};
        int cap = 2500;
        for (int t=0; t<edge+40; ++t) {
            in.temp_deci_c = 425 + (t >= edge);
            cap = tide_adapt(&o, &in, t, 430, cap, 2500, 1000, false);
            assert(cap == (t < edge ? 2500 : edge == 290 ? 2250 : 2400));
        }
    }
    puts("PASS: five-minute plateau respects measured 2 A threshold and trims an isolated edge once");
}

static void test_low_current_slew(void) {
    for (int ma=3000; ma<=3001; ++ma) {
        for (int rise=2; rise<=3; ++rise) {
            for (int end=427; end<=428; ++end) {
                cp_observer_t o = {0};
                engine_input_t in = {.screen=SCREEN_IDLE, .current_ma=ma};
                int cap = ma;
                for (int t=0; t<=40; ++t) {
                    in.temp_deci_c = end-rise + t*rise/40;
                    cap = tide_adapt(&o, &in, t, 430, cap, ma, 1000, false);
                }
                assert(ma-cap == (ma == 3000 && rise == 2 && end == 427 ? 350 : 1000));
            }
        }
    }
    puts("PASS: small low-current steps exclude fast rises and readings within two counts of the wall");
}

static void test_noisy_plateau(void) {
    for (int ma=2499; ma<=2500; ++ma) {
        cp_observer_t o = {0};
        engine_input_t in = {.screen=SCREEN_IDLE, .current_ma=ma};
        int cap = ma;
        for (int t=0; t<=120; ++t) {
            in.temp_deci_c = 426 + t%3 - 1;
            cap = tide_adapt(&o, &in, t, 430, cap, ma, 1000, false);
            assert(cap == (ma == 2500 && t >= 100 ? 2400 : ma));
            assert(!o.external && !o.lead_c);
        }
    }
    puts("PASS: near-wall quantized plateau retains the hold and respects the measured current threshold");
}

static void test_noisy_lag(void) {
    for (int ma=4999; ma<=5000; ++ma) {
        for (int rise=6; rise<=10; ++rise) {
            cp_observer_t o = {0};
            engine_input_t in = {.screen=SCREEN_IDLE, .current_ma=ma};
            for (int t=0; t<=40; ++t) {
                in.temp_deci_c = 425-rise + t*rise/40 + t%3 - 1;
                tide_adapt(&o, &in, t, 430, ma, ma, 1000, false);
            }
            if (rise==6) assert(fabs(o.lead_c - .225) < 1e-6);
            if (rise==7) assert(fabs(o.lead_c - (ma==5000 ? .60 : .27)) < 1e-6);
            if (rise==10 && ma==5000) assert(o.lead_c == .8);
        }
    }
    puts("PASS: longer noisy ramp forecast only at sustained rise and 5 A; compensation bounded");
}

static void test_quiet_ramp(void) {
    for (int edges=3; edges<=4; ++edges) {
        cp_observer_t o = {0};
        engine_input_t in = {.screen=SCREEN_IDLE, .current_ma=5000};
        for (int t=0; t<=40; ++t) {
            in.temp_deci_c = 400 + (t*edges/40)*6/edges;
            tide_adapt(&o, &in, t, 430, 5000, 5000, 1000, false);
        }
        assert(fabs(o.lead_c - (edges == 4 ? .60 : .27)) < 1e-6);
    }
    for (int ma=7999; ma<=8000; ++ma) {
        for (int rise=9; rise<=10; ++rise) {
            cp_observer_t o = {0};
            engine_input_t in = {.screen=SCREEN_IDLE, .current_ma=ma};
            int cap = ma;
            for (int t=0; t<=40; ++t) {
                in.temp_deci_c = 420-rise + t*rise/40;
                cap = tide_adapt(&o, &in, t, 430, cap, ma, 1000, false);
            }
            assert(ma-cap == (ma == 8000 && rise == 10 ? 1200 : 1000));
        }
    }
    puts("PASS: quiet rise needs four edges and extra slew requires both 8 A cap and 1 C rise");
}

static void test_quiet_reserve(void) {
    for (int ma=2499; ma<=2500; ++ma) {
        for (int gap=4; gap<=5; ++gap) {
            cp_observer_t o = {0};
            engine_input_t in = {.screen=SCREEN_IDLE, .current_ma=ma};
            int cap = ma;
            for (int t=0; t<90; ++t) {
                in.temp_deci_c = 430-gap-(t < 50);
                cap = tide_adapt(&o, &in, t, 430, cap, ma, 1000, false);
            }
            assert(ma-cap == (gap == 4 ? 500 : ma == 2500 ? 250 : 0));
        }
    }
    puts("PASS: quiet near-wall reserve uses the advice cap and preserves the one-edge hold");
}

static void test_game_surge(void) {
    cp_observer_t o = {0};
    engine_input_t in = {.screen=SCREEN_INTERACTIVE, .current_ma=2000};
    int cap = 2000;
    for (int t=0; t<=120; ++t) {
        in.temp_deci_c = 376 + t/10;
        cap = tide_adapt(&o, &in, t, 400, cap, 2000, 1000, true);
        if (t == 50) assert(!o.external && fabs(o.lead_c - .18) < 1e-6);
        if (t == 60) assert(o.external && fabs(o.lead_c - .60) < 1e-6);
        assert(cap == (t < 80 ? 2000 : t < 90 ? 1750 : t < 100 ? 1500 : t < 110 ? 1250 : 1000));
    }
    puts("PASS: sustained game heat and a fast approach shorten the hold without crossing the floor");
}

static void test_game_residual(void) {
    cp_observer_t o = {0};
    engine_input_t in = {.screen=SCREEN_INTERACTIVE, .current_ma=2000};
    int cap = 2000;
    for (int t=0; t<=70; ++t) {
        in.temp_deci_c = t < 40 ? 390+t/10 : t < 60 ? 394 : t < 70 ? 395 : 398;
        cap = tide_adapt(&o, &in, t, 400, cap, 2000, 1000, true);
        if (t == 50) assert(!o.external && cap == 1850);
        if (t == 60) assert(o.external && cap == 1700);
    }
    assert(o.external && cap == 1450);
    puts("PASS: game hold requires persistent heat to release early, larger step only near wall");
}

int main(void) {
    test_game_handover();
    test_step_limits();
    test_sensor_step();
    test_sensor_noise();
    test_fast_approach();
    test_guard_band();
    test_noisy_rise();
    test_high_current_reserve();
    test_recent_heating();
    test_long_drift();
    test_idle_recovery();
    test_quiet_hold();
    test_low_current_slew();
    test_noisy_plateau();
    test_noisy_lag();
    test_quiet_ramp();
    test_quiet_reserve();
    test_game_surge();
    test_game_residual();
    cp_shadow_t shadow = {0};
    char row[112];
    engine_input_t in = {.src=CHG_SRC_WIRED, .screen=SCREEN_IDLE, .temp_deci_c=425,
        .current_ma=6000, .soc=50};
    engine_decision_t d = {.state=ARB_THERMAL, .target_ma=6000, .active_wall_deci_c=430,
        .thermal_ceiling_ma=6000};
    shadow_sample(&shadow, false, &in, &d, 1000, true, row);
    assert(!strcmp(row, ",,off,,,,"));
    for (int t=0; t<90; t++) {
        in.now_s = 100+t;
        in.temp_deci_c = 425+t/10;
        shadow_sample(&shadow, true, &in, &d, 1000, true, row);
        if (t < 40) assert(strstr(row, "warming"));
        else assert(strstr(row, "ready"));
    }
    assert(shadow.cap < 6000 && d.target_ma == 6000 && in.current_ma == 6000);
    in.now_s += 4;
    shadow_sample(&shadow, true, &in, &d, 1000, true, row);
    assert(strstr(row, "paused") && !shadow.tick);
    in.now_s++;
    shadow_sample(&shadow, true, &in, &d, 1000, true, row);
    assert(strstr(row, "warming"));
    for (int i=0; i<5; ++i) {
        in.now_s++;
        d.want_bypass = i==1;
        d.want_charge_stop = i==2;
        in.current_ma = i==3 ? -1 : 6000;
        in.screen = i==4 ? SCREEN_UNKNOWN : SCREEN_IDLE;
        shadow_sample(&shadow, true, &in, &d, 1000, i!=0, row);
        assert(strstr(row, "paused,,,,") && !shadow.tick);
    }
    puts("PASS: isolated thermal shadow, warm-up, interrupted samples and safety exclusions");
}
