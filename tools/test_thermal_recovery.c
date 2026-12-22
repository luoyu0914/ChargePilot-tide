/* Synthetic samples only; no config, daemon or device access. */
#include "thermal_inertia.h"
#include <assert.h>

typedef struct {
    cp_shadow_t tide;
    recovery_t r;
    engine_input_t in;
    engine_decision_t d;
    enum recovery_mode mode;
    int floor;
    unsigned generation;
    bool cut;
} sim_t;

static int sample(sim_t *f, double t, int temp) {
    f->in.now_s = t;
    f->in.temp_deci_c = temp;
    return recovery_sample(&f->r, f->mode, &f->tide, &f->in, &f->d, f->floor,
                           f->generation, &f->cut);
}

static void fail(sim_t *f, double t) {
    recovery_gap(&f->r, f->mode, t);
    f->tide = (cp_shadow_t){0};
}

static sim_t fixture(enum recovery_mode mode, int count) {
    sim_t f = {.mode=mode, .floor=1000, .generation=1,
        .in={.src=CHG_SRC_WIRED, .screen=SCREEN_IDLE, .soc=50, .current_ma=6000},
        .d={.state=ARB_THERMAL, .thermal_ceiling_ma=12000, .target_ma=6000, .active_wall_deci_c=430}};
    for (int t=0; t<count; ++t) assert(sample(&f, t, 380) == 6000);
    f.d.target_ma = 12000;
    return f;
}

static void test_handoff(void) {
    sim_t f = fixture(QUICK10, 41);
    assert(f.tide.observer.ready);
    fail(&f, 41);
    for (int t=45; t<55; ++t) assert(sample(&f, t, 380+(t-45)/4) == 6000 && !f.cut);
    assert(sample(&f, 55, 382) == 5000 && f.cut);
    fail(&f, 56);
    assert(sample(&f, 59, 390) == 5000 && !f.cut && f.r.window.count == 1);
    f.d.target_ma = 3500;
    assert(sample(&f, 60, 390) == 3500);
    f.d.target_ma = 12000;
    for (int t=61; t<99; ++t) assert(sample(&f, t, 390) == 3500 && !f.tide.observer.ready);
    assert(sample(&f, 99, 390) == 3500 && f.tide.observer.ready && !f.r.recovering);
    for (int t=100; t<179; ++t) assert(sample(&f, t, 390) == 3500);
    assert(sample(&f, 179, 390) == 3900);
    puts("PASS: successive gaps, stricter target, 41 fresh samples and reversal wait");
}

static void test_window(void) {
    rise_window_t w = {0};
    for (int i=0; i<=10; ++i) assert(!rising(&w, i*0.9, 380+i/5, 10));
    assert(rising(&w, 10, 382, 10));
    for (int i=1; i<=5; ++i) assert(!rising(&w, 10+i, 382+(i==5 ? 2 : 0), 5));
    int chatter[] = {385,384,385,386,386};
    for (int i=0; i<5; ++i) assert(!rising(&w, 16+i, chatter[i], 5));
    for (int i=0; i<9; ++i) assert(!rising(&w, 21.2+i*1.2, 386+i/4, 10));
    assert(rising(&w, 32, 388, 10));
    sim_t f = fixture(QUICK5, 41);
    f.d.target_ma = 1100;
    fail(&f, 41);
    for (int t=42; t<47; ++t) assert(sample(&f, t, 380+(t-42)/2) == 1100);
    assert(sample(&f, 47, 382) == 1000 && f.cut);
    puts("PASS: elapsed time and sample count, single jump, chatter and lower bound");

    f = fixture(QUICK10, 41);
    fail(&f, 41);
    for (int t=42; t<52; ++t) assert(sample(&f, t, 380+(t-42)/4) == 6000);
    assert(sample(&f, 52, 395) == 6000 && !f.tide.tick && !f.cut && f.r.window.count == 1);
    assert(sample(&f, 53, 395) == 6000 && f.tide.tick == 1);
    puts("PASS: abrupt temperature jump resets both histories without a rebound");
}

static void test_timeout(void) {
    sim_t f = fixture(TIMEOUT35, 41);
    for (int t=41; t<75; ++t) {
        fail(&f, t);
        assert(f.r.cap == 6000 && !f.r.stale);
    }
    fail(&f, 75);
    assert(f.r.stale && f.r.cap == 1000);
    assert(sample(&f, 100, 400) == 1000 && f.tide.tick == 1);
    f = fixture(TIMEOUT10, 41);
    assert(sample(&f, 50, 400) == 1000 && !f.tide.tick && f.r.stale);
    assert(sample(&f, 51, 400) == 1000 && f.tide.tick == 1);
    f = fixture(TIMEOUT10, 10);
    fail(&f, 10);
    assert(!f.r.cap && sample(&f, 12, 385) == 12000);
    fail(&f, 22);
    assert(f.r.stale && sample(&f, 25, 390) == 1000);
    puts("PASS: timeouts, stalled first poll, cold start without invented advice");
}

static sim_t adaptive_fixture(int ma, int temp, double interval) {
    sim_t f = fixture(ADAPTIVE, 0);
    f.d.target_ma = f.in.current_ma = ma;
    for (int i=0; i<=40; ++i) sample(&f, i*interval, temp);
    assert(f.tide.observer.ready);
    f.d.target_ma = 12000;
    return f;
}

static void test_adaptive(void) {
    sim_t f = adaptive_fixture(3000, 415, 1);
    int cap = f.r.cap;
    assert(f.r.timeout_s == 20 && cap > f.floor);
    sim_t early = fixture(EARLY_ONLY, 0);
    early.d.target_ma = early.in.current_ma = 3000;
    for (int t=0; t<=40; ++t) sample(&early, t, 415);
    assert(early.r.timeout_s == 10);
    fail(&early, 50);
    assert(early.r.stale && early.r.cap == early.floor);
    fail(&f, 59.9);
    assert(!f.r.stale && f.r.cap == cap);
    fail(&f, 60);
    assert(f.r.stale && f.r.cap == f.floor);
    f = adaptive_fixture(3000, 415, 1);
    assert(sample(&f, 52, 428) == cap && !f.r.stale && f.r.timeout_s == 5);
    fail(&f, 57);
    assert(f.r.stepped && f.r.cap == (cap+f.floor+1)/2);
    f = adaptive_fixture(3000, 415, 1);
    f.in.current_ma = 4000;
    sample(&f, 41, 415);
    f.in.current_ma = 3000;
    for (int i=42; i<=51; ++i) {
        sample(&f, i, 415);
        assert(f.r.timeout_s == 10);
    }
    sample(&f, 52, 415);
    assert(f.r.timeout_s == 20);
    sample(&f, 53, 416);
    assert(f.r.timeout_s == 10);
    puts("PASS: extension needs a full stable low-current window; no future temperature leak");

    for (int slow=0; slow<=1; ++slow) {
        f = adaptive_fixture(6000, 380, 1);
        assert(f.r.timeout_s == 10);
        for (int i=1; i<=10; ++i) sample(&f, 40+i*(slow ? 1.2 : 1.), 380+i/5);
        assert(f.r.timeout_s == (slow ? 10 : 5));
    }
    f = adaptive_fixture(6000, 380, 1);
    for (int i=41; i<=50; ++i) sample(&f, i, 380+(i-40)/5);
    cap = f.r.cap;
    fail(&f, 54.9);
    assert(f.r.cap == cap);
    fail(&f, 55);
    fail(&f, 56);
    fail(&f, 59.9);
    assert(f.r.stepped && f.r.cap == (cap+f.floor+1)/2 && !f.r.stale);
    sim_t resume = f;
    assert(sample(&resume, 59.95, 382) == f.r.cap && !resume.r.stepped);
    assert(resume.r.timeout_s == 10);
    fail(&f, 60);
    assert(f.r.stale && sample(&f, 65, 382) == f.floor);
    f = fixture(EARLY_ONLY, 0);
    f.d.target_ma = f.in.current_ma = 6000;
    for (int t=0; t<=40; ++t) sample(&f, t, 380);
    for (int t=41; t<=50; ++t) sample(&f, t, 380+(t-40)/5);
    assert(f.r.timeout_s == 5);
    cap = f.r.cap;
    assert(sample(&f, 56, 383) == (cap+f.floor+1)/2 && !f.tide.tick);
    assert(f.r.timeout_s == 10 && !f.r.stepped);
    f = adaptive_fixture(6000, 380, 1);
    sample(&f, 41, 383);
    assert(f.r.timeout_s == 10);
    f = adaptive_fixture(3000, 415, 1);
    f.in.app_is_game = true;
    sample(&f, 41, 415);
    assert(!f.r.cap && f.r.timeout_s == 10);
    for (int i=42; i<=81; ++i) sample(&f, i, 415);
    assert(f.r.timeout_s == 10);
    puts("PASS: measured slope, single jump, one trim per gap, hard deadline and scene reset");
}

static int guarded_sample(sim_t *f, inertia_t *h, int t, bool veto) {
    prior_step_t before = prior_step(&f->tide);
    int target = sample(f, t, 380);
    assert(inertia_sample(h, COMBINED, before, &f->tide, &f->r, &f->in, &target) == veto);
    return target;
}

static void test_inertia(void) {
    sim_t f = fixture(EARLY_ONLY, 41);
    inertia_t h = {0};
    assert(guarded_sample(&f, &h, 41, false) == 6000);
    f.d.target_ma = 3500;
    assert(guarded_sample(&f, &h, 42, false) == 3500);
    double excess = h.reserve_c;
    assert(excess > 0.7 && h.until_s == 172);
    f.d.target_ma = 12000;
    f.in.current_ma = 3500;
    for (int t=43; t<=170; ++t) {
        assert(guarded_sample(&f, &h, t, t >= 130 && t%10 == 0) == 3500);
        assert(f.tide.observer.direction == -1 && f.tide.observer.last_change == 42);
        assert(f.r.cap == 3500 && f.tide.cap == 3500 && f.r.timeout_s == 10);
    }
    assert(h.reserve_c > 0 && h.reserve_c < excess/2);
    for (int i=0; i<5; ++i) {
        sim_t g = f;
        inertia_t copy = h;
        if (i == 0) fail(&g, 171);
        if (i == 1) ++g.generation;
        if (i == 2) g.d.want_charge_stop = true;
        if (i == 3) g.in.app_is_game = true;
        int ma = guarded_sample(&g, &copy, i == 0 || i == 4 ? 172 : 171, false);
        assert(!copy.reserve_c && !copy.until_s);
        if (i == 0 || i == 4) assert(ma == 3500);
        if (i == 2) assert(!ma);
    }
    for (int t=171; t<180; ++t) assert(guarded_sample(&f, &h, t, false) == 3500);
    assert(guarded_sample(&f, &h, 180, false) == 3900);
    puts("PASS: inertia decay, rejected reversal, reset boundaries and next eligible relaxation");
}

static void test_steps(void) {
    sim_t f = fixture(EARLY_ONLY, 0);
    f.in.current_ma = f.d.target_ma = 1150;
    inertia_t heat = {0};
    for (int t=0; t<=50; ++t) {
        prior_step_t before = prior_step(&f.tide);
        int target = sample(&f, t, t < 43 ? 424 : 425);
        assert(target == 1150);
        assert(!inertia_sample(&heat, PACED, before, &f.tide, &f.r, &f.in, &target));
        assert(target == (t < 50 ? 1150 : f.floor));
    }
    assert(f.tide.observer.direction == -1 && f.tide.observer.last_change == 50);
    assert(f.tide.cap == f.floor && f.r.cap == f.floor && heat.previous_ma == f.floor);
    assert(f.r.timeout_s == 10 && heat.until_s > 50);
    cp_shadow_t s = f.tide;
    assert(!trim_to_floor(&s, 1200, 1200) && !trim_to_floor(&s, 1150, 1000));
    s.observer.temperature[3] = 424;
    assert(!trim_to_floor(&s, 1150, 1150));
    s.observer.temperature[10] = 427;
    assert(trim_to_floor(&s, 1050, 1050));
    fail(&f, 51);
    prior_step_t before = prior_step(&f.tide);
    int target = sample(&f, 52, 420);
    assert(!inertia_sample(&heat, PACED, before, &f.tide, &f.r, &f.in, &target));
    assert(target == f.floor && !heat.until_s);

    for (int i=0; i<40; ++i) s.observer.temperature[i] = 422;
    assert(!hold_near_floor(&s, 1000));
    s.observer.temperature[31] = 423; /* oldest of twenty points across wrap */
    assert(hold_near_floor(&s, 1150) && !hold_near_floor(&s, 1200));
    assert(rise_limit_ma(8) == 50 && rise_limit_ma(9) == 100);
    assert(rise_limit_ma(11) == 200 && rise_limit_ma(13) == 400);
    for (int ma=1150; ma<=2500; ma+=50) {
        f = fixture(EARLY_ONLY, 41);
        f.in.temp_deci_c = 419;
        f.in.current_ma = ma;
        f.in.now_s = 41;
        heat = (inertia_t){.previous_ma=ma, .last_s=40, .mean_temp=419};
        target = f.r.cap = f.tide.cap = ma+400;
        assert(!inertia_sample(&heat, PACED, prior_step(&f.tide), &f.tide, &f.r, &f.in, &target));
        assert(target == ma+(ma >= 1200 && ma < 2500 ? 200 : 400));
        assert(target == f.r.cap && target == f.tide.cap && target == heat.previous_ma);
    }
    puts("PASS: floor trim, hysteresis across ring wrap, gap reset and bounded recovery steps");
}

static void test_balance(void) {
    sim_t f = fixture(EARLY_ONLY, 41);
    f.in.temp_deci_c = 425;
    plateau_t p = {0};
    assert(!plateau_cut(&p, &f.tide, &f.in, 2100, 2100));
    f.in.now_s += 299.9;
    assert(!plateau_cut(&p, &f.tide, &f.in, 2100, 2100));
    f.in.now_s = 340;
    assert(plateau_cut(&p, &f.tide, &f.in, 2100, 2100));
    f.in.now_s += 310;
    assert(!plateau_cut(&p, &f.tide, &f.in, 2000, 2000));
    ++f.in.temp_deci_c;
    assert(!plateau_cut(&p, &f.tide, &f.in, 2000, 2000) && !p.trimmed);
    f.in.now_s += 301;
    assert(!plateau_cut(&p, &f.tide, &f.in, 2000, 1800));

    f = fixture(EARLY_ONLY, 41);
    inertia_t h = {.last_s=39, .previous_ma=1400, .mean_temp=421};
    f.in.current_ma = 1400;
    f.in.temp_deci_c = 420;
    for (int i=0; i<40; ++i) f.tide.observer.temperature[i] = 420;
    assert(cooling(&f.tide, 421, 420));
    f.tide.observer.temperature[39] = 421;
    assert(!cooling(&f.tide, 421, 420));
    f.tide.observer.temperature[39] = 420;
    int target = f.tide.cap = f.r.cap = 1600;
    assert(!inertia_sample(&h, BALANCED, prior_step(&f.tide), &f.tide, &f.r, &f.in, &target));
    assert(h.accelerated && target == 1600 && h.until_s == 130);
    sim_t g = f;
    inertia_t copy = h;
    fail(&g, 41);
    prior_step_t before = prior_step(&g.tide);
    int after = sample(&g, 42, 421);
    assert(!inertia_sample(&copy, BALANCED, before, &g.tide, &g.r, &g.in, &after));
    assert(!copy.accelerated && !copy.until_s && after == target);
    f.in.temp_deci_c = 421;
    f.in.now_s = 41;
    f.tide.tick = 51;
    assert(!inertia_sample(&h, BALANCED, prior_step(&f.tide), &f.tide, &f.r, &f.in, &target));
    assert(target == 1250 && f.r.cap == target && f.tide.cap == target && !h.accelerated);
    puts("PASS: single elapsed-time plateau trim, cooling evidence, rebound and gap reset");
}

static void test_margin(void) {
    sim_t f = fixture(EARLY_ONLY, 51);
    margin_state_t h = {0};
    f.in.temp_deci_c = 418;
    f.in.current_ma = 2000;
    f.tide.observer.sum = 40*4;
    for (int t=11; t<=50; ++t) {
        h.times[t%40] = t;
        f.tide.observer.temperature[t%40] = t < 41 ? 417 : 418;
    }
    margin_view_t v = margin_view(&h, &f.tide, &f.in, 2000, 2000, 418, false);
    assert(!v.noisy && v.single_step && fabs(v.projected-0.95) < 1e-6);
    assert(margin_limit(&h, &v, &f.tide, &f.in, 2000, 2000, false) == 2000);
    v = margin_view(&h, &f.tide, &f.in, 2000, 2000, 418, true);
    assert(fabs(v.projected-0.75) < 1e-6);
    assert(margin_limit(&h, &v, &f.tide, &f.in, 2000, 2000, false) == 1650);
    assert(margin_limit(&h, &v, &f.tide, &f.in, 1650, 1650, false) == 1650);
    h.times[20] = 14;
    v = margin_view(&h, &f.tide, &f.in, 2000, 2000, 418, true);
    assert(fabs(v.projected-(0.95-6./36)) < 1e-6);
    for (int t=11; t<=50; ++t) f.tide.observer.temperature[t%40] = 417 + t%2;
    v = margin_view(&h, &f.tide, &f.in, 1400, 1600, 419, true);
    assert(v.noisy && !v.single_step && !margin_bonus(&v, &f.tide, &f.in, 1400, 1600));
    f.in.now_s = 90;
    v = (margin_view_t){.rise=0.1, .projected=0.7};
    assert(margin_limit(&h, &v, &f.tide, &f.in, 1200, 1300, false) == 1300);
    assert(margin_limit(&h, &v, &f.tide, &f.in, 1200, 1100, false) == f.floor);
    puts("PASS: measured margin, lag clock, chatter, one cut per window and floor");

    f = fixture(EARLY_ONLY, 51);
    f.in.current_ma = f.r.cap = f.tide.cap = 5150;
    f.in.temp_deci_c = f.tide.last_temp = 413;
    for (int t=40; t<=50; ++t) f.tide.observer.temperature[t%40] = 411+(t-40)/5;
    assert(adaptive_timeout(&f.r, &f.tide, &f.in, 5150) == 10);
    inertia_t heat = {.guard={.pre_cut_ma=6150, .last_cut=10}, .last_s=50, .previous_ma=5150};
    margin_recheck(&heat.guard, &f.tide, &f.r, &f.in);
    assert(f.r.timeout_s == 10);
    heat.guard.last_cut = 11;
    margin_recheck(&heat.guard, &f.tide, &f.r, &f.in);
    assert(f.r.timeout_s == 5 && f.r.cap == 5150);
    fail(&f, 55);
    assert(f.r.stepped && f.r.cap == 3075);
    int target = sample(&f, 58, 414);
    assert(!inertia_sample(&heat, RECHECK, (prior_step_t){0}, &f.tide, &f.r, &f.in, &target));
    assert(!heat.guard.pre_cut_ma && target == 3075);
    puts("PASS: pre-trim risk can shorten but never raise a cap; expiry and gap reset");
}

static void test_repeated_edge(void) {
    sim_t f = fixture(EARLY_ONLY, 241);
    f.in.current_ma = 1800;
    f.in.temp_deci_c = 422;
    settle_t h = {0};
    margin_view_t v = {.single_step=true, .projected=0.35, .drift=0.10};
    assert(!repeated_edge(&h, &f.tide, &f.in, &v, 1800, 1800));
    settle_t copy = h;
    f.in.now_s += 239.9;
    assert(!repeated_edge(&copy, &f.tide, &f.in, &v, 1800, 1800));
    f.in.now_s = 480;
    settle_observe(&h, &f.tide, 421, 1450);
    for (int i=0; i<8; ++i) {
        sim_t g = f;
        margin_view_t view = v;
        copy = h;
        int target = 1800;
        switch (i) {
            case 0: target = 1700; break;
            case 1: g.tide.observer.external = true; break;
            case 2: view.drift = 0.13; break;
            case 3: view.single_step = false; break;
            case 4: view.projected = 0.19; break;
            case 5: settle_observe(&copy, &g.tide, 420, 1450); break;
            case 6: settle_observe(&copy, &g.tide, 423, 1450); break;
            case 7: g.in.current_ma = 1699; break;
        }
        assert(!repeated_edge(&copy, &g.tide, &g.in, &view, 1800, target));
    }
    assert(repeated_edge(&h, &f.tide, &f.in, &v, 1800, 1800));
    assert(settle_anchor(&h, 422, 1800, 1450, 4) == 1700);
    assert(settle_anchor(&h, 422, 1800, 1450, 1) == 1450);
    assert(settle_anchor(&h, 422, 1800, 1450, 1.64*1.64) == 1600);
    for (int i=0; i<40; ++i) f.tide.observer.temperature[i] = 420;
    f.tide.observer.temperature[1] = 421;
    settle_observe(&h, &f.tide, 420, 1600);
    assert(!h.edge_ma && h.anchor_ma == 1600);
    f.tide.observer.temperature[1] = 420;
    settle_observe(&h, &f.tide, 420, 1600);
    assert(!h.anchor_ma);
    puts("PASS: repeat requires same narrow band, eligible upstream, elapsed time and 40 cool readings to release");
}

static void test_settle(void) {
    sim_t f = fixture(EARLY_ONLY, 51);
    f.in.current_ma = 1300;
    f.in.temp_deci_c = 417;
    for (int i=0; i<40; ++i) f.tide.observer.temperature[i] = 417;
    settle_t h = {0};
    settle_observe(&h, &f.tide, 426, f.floor);
    assert(!h.hot);
    settle_observe(&h, &f.tide, 427, f.floor);
    assert(h.hot);
    inertia_t heat = {.last_s=49, .previous_ma=1300, .mean_temp=418, .mean_square=1.69, .settle=h};
    sim_t g = f;
    inertia_t copy = heat;
    int target = g.tide.cap = g.r.cap = 1700;
    assert(!inertia_sample(&copy, EQUILIBRIUM, prior_step(&g.tide), &g.tide, &g.r, &g.in, &target));
    assert(target == 1700 && !copy.until_s);
    target = f.tide.cap = f.r.cap = 1700;
    assert(!inertia_sample(&heat, SETTLED, prior_step(&f.tide), &f.tide, &f.r, &f.in, &target));
    assert(heat.until_s == 170 && target == 1500 && f.r.cap == target && f.tide.cap == target);
    for (int i=0; i<40; ++i) f.tide.observer.temperature[i] = 414;
    f.tide.observer.temperature[39] = 415;
    settle_observe(&h, &f.tide, 414, 1500);
    assert(h.hot);
    f.tide.observer.temperature[39] = 414;
    settle_observe(&h, &f.tide, 414, 1500);
    assert(!h.hot);

    /* Isolate the anchor veto from the normal post-rise wait. */
    for (int i=0; i<40; ++i) f.tide.observer.temperature[i] = 417;
    f.in.current_ma = 1500;
    f.in.now_s = 51;
    f.tide.tick = 52;
    heat.until_s = 0;
    heat.settle = (settle_t){.anchor_ma=1500, .anchor_temp=417};
    prior_step_t before = {.direction=-1, .last_change=2, .ready=true};
    target = f.r.cap = f.tide.cap = 1900;
    assert(inertia_sample(&heat, SETTLED, before, &f.tide, &f.r, &f.in, &target));
    assert(target == 1500 && f.r.cap == target && f.tide.cap == target);
    assert(f.tide.observer.direction == -1 && f.tide.observer.last_change == 2);
    heat.settle.hot = true;
    heat.settle.edge_ma = 1700;
    fail(&f, 52);
    target = sample(&f, 53, 417);
    assert(!inertia_sample(&heat, SETTLED, (prior_step_t){0}, &f.tide, &f.r, &f.in, &target));
    assert(!heat.settle.hot && !heat.settle.anchor_ma && !heat.settle.edge_ma && target == 1500);
    puts("PASS: hot floor hysteresis, paced recovery, synchronized anchor veto and outage reset");
}

/* Supply the same completed sampler window to each offline policy. */
static inertia_t return_window(sim_t *f, int previous, int temp, int high_count) {
    *f = fixture(EARLY_ONLY, 481);
    f->in.temp_deci_c = f->tide.last_temp = temp;
    f->in.current_ma = previous;
    double square = previous*previous/1e6;
    f->tide.observer.sum = 40*square;
    inertia_t h = {.last_s=479, .previous_ma=previous, .mean_square=square, .mean_temp=temp-1};
    for (int i=441; i<=480; ++i) {
        f->tide.observer.temperature[i%40] = temp - (i <= 480-high_count);
        h.guard.times[i%40] = i;
    }
    return h;
}

static int try_return(sim_t *f, inertia_t *h, enum inertia_mode mode, int proposed, bool held) {
    int target = f->tide.cap = f->r.cap = proposed;
    assert(inertia_sample(h, mode, prior_step(&f->tide), &f->tide, &f->r, &f->in, &target) == held);
    assert(target == f->r.cap && target == f->tide.cap && target <= proposed && target >= f->floor);
    return target;
}

static void test_return_cut(void) {
    for (int mode=SETTLED; mode<MODE_COUNT; ++mode) {
        sim_t f;
        inertia_t h = return_window(&f, 1800, 422, 10);
        h.settle = (settle_t){.edge_ma=1800, .edge_temp=422, .edge_s=240};
        int target = try_return(&f, &h, mode, 1800, false);
        assert(h.settle.anchor_ma == 1700 && h.guard.pre_cut_ma == 1800);
        assert(target == (mode == SETTLED ? 1700 : 1450));
        assert(f.tide.observer.direction == -1 && f.tide.observer.last_change == 480);
    }
    puts("PASS: repeat still takes the full cut, with an independent ceiling for later rises");
}

static void test_return_rise(void) {
    for (int i=0; i<9; ++i) {
        sim_t f;
        inertia_t h = return_window(&f, 2100, 419, i == 1 ? 4 : 5);
        h.from_floor = true;
        f.tide.observer.direction = 1;
        int proposal = 2100, expected = 2100;
        switch (i) {
            case 0: h.guard.last_cut = 440; expected = 1750; break;
            case 1: break; /* Only four points on the new count. */
            case 2: h.guard.last_cut = 440.1; break;
            case 3: f.tide.observer.direction = -1; break;
            case 4: h.from_floor = false; break;
            case 5: h.mean_temp = 419; break;
            case 6: f.tide.observer.temperature[449%40] = 419; break;
            case 7: proposal = 1100; expected = f.floor; break;
            case 8: proposal = expected = f.floor; break;
        }
        assert(try_return(&f, &h, BRAKE, proposal, false) == expected);
        assert(h.guard.pre_cut_ma == (expected < proposal ? proposal : 0));
        if (expected < proposal) assert(f.tide.observer.direction == -1 && h.guard.last_cut == 480);
    }
    puts("PASS: second rise needs five samples, positive prior direction, drift and a fresh cut window");
}

static void test_return_reset(void) {
    sim_t f;
    inertia_t h = return_window(&f, 1000, 415, 40);
    h.mean_temp = 415;
    assert(try_return(&f, &h, BRAKE, 1400, false) == 1400 && h.from_floor && !h.settle.hot);
    assert(h.until_s == 540);
    fail(&f, 481);
    int target = sample(&f, 482, 415);
    assert(!inertia_sample(&h, BRAKE, (prior_step_t){0}, &f.tide, &f.r, &f.in, &target));
    assert(!h.from_floor && !h.until_s && target == 1400 && f.r.recovering);
    for (int i=0; i<2; ++i) {
        h = return_window(&f, 1500, 414, 40);
        h.from_floor = true;
        f.tide.observer.temperature[1] += i;
        assert(try_return(&f, &h, BRAKE, 1500, false) == 1500 && h.from_floor == (i != 0));
    }
    h = return_window(&f, 1500, 417, 40);
    h.from_floor = true;
    h.mean_temp = 418;
    assert(try_return(&f, &h, BRAKE, 1900, false) == 1900 && !h.until_s);
    puts("PASS: floor watch, conditional pacing, 40-point release and no heat history after a gap");
}

static void test_refill(void) {
    for (int i=0; i<9; ++i) {
        sim_t f;
        inertia_t h = return_window(&f, 1500, 421, 40);
        h.mean_temp = 422;
        int expected = 1600;
        switch (i) {
            case 0: expected = 1700; break;
            case 1: h.from_floor = true; break;
            case 2: f.tide.observer.external = true; break;
            case 3: f.tide.observer.temperature[20] = 422; break;
            case 4: h.mean_temp = 420.7; break; /* Drift blocks bonus, not the ordinary step. */
            case 5: h.settle.anchor_ma = 1550; h.settle.anchor_temp = 422; expected = 1550; break;
            case 6: h.until_s = 480.1; expected = 1500; break;
            case 7: h.mean_square = 16; expected = 1500; break;
            case 8: h.mean_temp = 420; expected = 1500; break;
        }
        assert(try_return(&f, &h, REFILL, 1700, expected == 1500) == expected);
    }
    puts("PASS: optional refill respects cooling history, floor watch, anchors, wait and stored heat");
}

static void test_filtered_pause(void) {
    for (int mode=PAUSE_ONLY; mode<=PROBE; ++mode) {
        sim_t f;
        inertia_t h = return_window(&f, 2100, 419, 5);
        h.from_floor = true;
        f.tide.observer.direction = 1;
        int target = try_return(&f, &h, mode, 2100, false);
        assert(target == (mode == PAUSE_ONLY ? 2100 : 1750));
        for (int jumps=2; jumps<=3; ++jumps) {
            h = return_window(&f, 1000, 415, 40);
            h.mean_temp = 415;
            /* Equal first/last blocks. Only the middle alternates. */
            for (int j=0; j<jumps; ++j) f.tide.observer.temperature[14+2*j]++;
            assert(try_return(&f, &h, mode, 1400, false) == 1400 && h.from_floor);
            bool pause = mode != RISE_ONLY && (mode == PAUSE_ONLY || jumps < 3);
            assert(h.until_s == (pause ? 540 : 0));
        }
    }
    sim_t f;
    inertia_t h = return_window(&f, 2000, 418, 40);
    h.from_floor = true;
    for (int i=0; i<3; ++i) f.tide.observer.temperature[14+2*i]++;
    assert(try_return(&f, &h, FILTERED, 2400, false) == 2200 && h.until_s == 600);
    puts("PASS: separate triggers, 3/3 chatter threshold and no shorter underlying hold");
}

static void test_glide(void) {
    cp_observer_t o = {.sum=40*2.5*2.5};
    assert(glide_limit(&o, 6.25, 2500, 2900) == 2900);
    assert(glide_limit(&o, 4.5, 2500, 2900) == 2700);
    assert(glide_limit(&o, 1, 2500, 2900) == 2600);
    assert(glide_limit(&o, 1, 2500, 2525) == 2525);
    for (int i=0; i<7; ++i) {
        sim_t f;
        inertia_t h = return_window(&f, 2500, 417, 40);
        h.mean_square = 4.4;
        h.mean_temp = 417;
        h.from_floor = true;
        int proposal = 2900, expected = 2700;
        switch (i) {
            case 1: h.until_s = 480.1; expected = 2500; break;
            case 2: h.mean_temp = 418; expected = proposal; break;
            case 3: h.from_floor = false; expected = proposal; break;
            case 4: h.settle.anchor_ma = 2650; h.settle.anchor_temp = 417; expected = 2650; break;
            case 5: proposal = expected = 1300; break;
            case 6: h.mean_square = 30; expected = 2500; break;
        }
        assert(try_return(&f, &h, GLIDE, proposal, expected == 2500) == expected);
        if (i == 0) {
            assert(h.previous_ma == 2700 && h.until_s == 540 && f.r.timeout_s == 10);
            fail(&f, 481);
            int target = sample(&f, 482, 417);
            assert(!inertia_sample(&h, GLIDE, (prior_step_t){0}, &f.tide, &f.r, &f.in, &target));
            assert(!h.until_s && !h.from_floor && target == 2700 && f.r.recovering);
        }
    }
    puts("PASS: excess heat sizes a positive step, respects tighter caps, waits and gap handoff");
}

static void test_anchor_probe(void) {
    for (int i=0; i<14; ++i) {
        sim_t f;
        inertia_t h = return_window(&f, 1600, 421, 40);
        h.mean_temp = 421;
        h.settle = (settle_t){.anchor_ma=1600, .anchor_temp=422, .stable_since=240};
        int proposal = 1800, expected = 1600;
        switch (i) {
            case 0: expected = 1650; break;
            case 1: h.settle.stable_since = 240.1; break;
            case 2: h.from_floor = true; break;
            case 3: h.settle.hot = true; break;
            case 4: f.tide.observer.external = true; break;
            case 5: f.in.current_ma = 1499; break;
            case 6: f.tide.observer.temperature[479%40]++; break;
            case 7: h.settle.probed = true; break;
            case 8: h.mean_square = 16; break;
            case 9: h.until_s = 481; break;
            case 10: proposal = expected = 1625; break;
            case 11: proposal = expected = 1400; break;
            case 12: h.mean_temp = 420.8; break;
            case 13: f.in.temp_deci_c = 422; break;
        }
        assert(try_return(&f, &h, PROBE, proposal, expected == 1600) == expected);
        if (i >= 2 && i <= 7) assert(!h.settle.stable_since);
        if (expected > 1600) {
            assert(h.settle.probed && !h.settle.stable_since && h.settle.anchor_ma == expected);
            assert(h.until_s == 600);
            fail(&f, 481);
            int target = sample(&f, 482, 421);
            assert(!inertia_sample(&h, PROBE, (prior_step_t){0}, &f.tide, &f.r, &f.in, &target));
            assert(!h.settle.probed && !h.settle.anchor_ma && target == expected);
        } else assert(h.settle.anchor_ma == 1600 && h.settle.probed == (i == 7));
    }
    puts("PASS: only one bounded probe after 240 stable seconds, reset on disturbance or gap");
}

static void test_invalidation(enum recovery_mode mode) {
    for (int i=0; i<14; ++i) {
        sim_t f = fixture(mode, 41);
        fail(&f, 50);
        assert(f.r.stale);
        switch (i) {
            case 0: f.in.src = CHG_SRC_NONE; f.d.target_ma = -1; break;
            case 1: f.in.src = CHG_SRC_WIRELESS; break;
            case 2: f.in.screen = SCREEN_INTERACTIVE; break;
            case 3: f.in.app_is_game = true; break;
            case 4: f.d.active_wall_deci_c = 420; break;
            case 5: f.d.thermal_ceiling_ma = 13000; break;
            case 6: f.floor = 800; break;
            case 7: ++f.generation; break;
            case 8: f.d.want_charge_stop = true; break;
            case 9: f.d.want_bypass = true; break;
            case 10: f.in.oplus_current = true; break;
            case 11: f.in.current_ma = 0; break;
            case 12: f.d.state = ARB_CC; break;
            case 13: f.in.soc = 100; break;
        }
        assert(sample(&f, 51, 400) == (f.d.want_charge_stop ? 0 : f.d.target_ma));
        assert(!f.r.recovering && !f.r.cap && !f.r.stale && f.tide.tick <= 1);
    }
    sim_t f = fixture(HOLD, 41);
    fail(&f, 41);
    assert(sample(&f, 40, 380) == 12000 && !f.r.cap);
    puts("PASS: supply, screen, game, session/config generation, limits, stop, bypass and invalid inputs");
}

int main(void) {
    test_handoff();
    test_window();
    test_timeout();
    test_adaptive();
    test_inertia();
    test_steps();
    test_balance();
    test_margin();
    test_repeated_edge();
    test_settle();
    test_return_cut();
    test_return_rise();
    test_return_reset();
    test_refill();
    test_filtered_pause();
    test_glide();
    test_anchor_probe();
    test_invalidation(TIMEOUT10);
    test_invalidation(ADAPTIVE);
    return 0;
}
