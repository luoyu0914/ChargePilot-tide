#include "../src/tide_guard.h"
#include <assert.h>
#include <string.h>

typedef struct {
    tide_guard_t g;
    tide_channel_t c;
    engine_input_t in;
    engine_decision_t d;
} fixture_t;

static tide_result_t poll_guard(fixture_t *f, double now, bool slow) {
    f->in.now_s = now;
    engine_decision_t before;
    memcpy(&before, &f->d, sizeof(before));
    tide_result_t result = tide_propose(&f->g, &f->c, &f->in, &f->d, slow);
    assert(!memcmp(&before, &f->d, sizeof(before)));
    if (result.cap_ma) {
        assert(result.cap_ma >= f->c.floor_ma && result.cap_ma <= f->d.target_ma);
        assert(result.cap_ma <= f->d.thermal_ceiling_ma);
    }
    return result;
}

static fixture_t start(bool wireless, bool hot) {
    charge_src_t src = wireless ? CHG_SRC_WIRELESS : CHG_SRC_WIRED;
    fixture_t f = {.c={.enabled=true, .verified=true, .owned=true, .generation=1, .source=src,
                        .confirmed_ma=4000, .floor_ma=wireless ? 800 : 1000, .max_ma=wireless ? 5000 : 12000},
        .in={.src=src, .current_ma=4000, .soc=30, .temp_deci_c=hot ? 427 : 390, .screen=SCREEN_IDLE},
        .d={.state=ARB_THERMAL, .target_ma=5000, .thermal_ceiling_ma=5000, .active_wall_deci_c=430}};
    assert(poll_guard(&f, 100, false).cap_ma == 4000);
    return f;
}

static void deadlines(void) {
    for (int i=0; i<4; ++i) {
        bool hot = i&1;
        fixture_t f = start(i&2, hot);
        int low = f.c.floor_ma, half = hot ? (4000+low)/2 : 4000;
        assert(tide_missing(&f.g, &f.c, 104.999).cap_ma == 4000);
        assert(tide_missing(&f.g, &f.c, 105).cap_ma == half);
        f.c.confirmed_ma = half;
        assert(tide_missing(&f.g, &f.c, 109.999).cap_ma == half);
        assert(tide_missing(&f.g, &f.c, 110).cap_ma == low);
        assert(tide_missing(&f.g, &f.c, 112).phase == TIDE_FLOOR);
        assert(f.g.sampler.tick == 0 && f.g.last_good == 100);
        f.c.confirmed_ma = f.in.current_ma = low;
        for (int t=0; t<=40; ++t) {
            tide_result_t result = poll_guard(&f, 113+t, true);
            assert(result.cap_ma == low && result.phase == (t == 40 ? TIDE_READY : TIDE_REBUILD));
        }
        assert(f.g.sampler.tick == 41 && !f.g.recovering);
        assert(tide_missing(&f.g, &f.c, 154).cap_ma == low);
        assert(poll_guard(&f, 155, true).phase == TIDE_REBUILD && f.g.sampler.tick == 1);
    }
    puts("PASS: both channels, 5/10 s boundaries, no compounded cut, 41 fresh samples");
}

static void interruptions(void) {
    fixture_t f = start(false, true);
    assert(poll_guard(&f, 105, false).cap_ma == 2500);
    assert(f.g.sampler.tick == 1);
    f.d.target_ma = 1700;
    assert(poll_guard(&f, 106, false).cap_ma == 1700);
    f.d.target_ma = 5000;
    f.in.screen = SCREEN_INTERACTIVE;
    f.in.app_is_game = true;
    f.d.state = ARB_GAME_CAP;
    f.d.active_wall_deci_c = 400;
    assert(poll_guard(&f, 107, false).cap_ma == 1700 && f.g.sampler.tick == 1);
    assert(poll_guard(&f, 117, false).cap_ma == 1000);
    f = start(true, false);
    f.in.current_ma = 0;
    f.d.target_ma = 1800;
    assert(poll_guard(&f, 101, true).cap_ma == 1800);
    f.in.current_ma = 1700;
    f.d.target_ma = 5000;
    assert(poll_guard(&f, 102, true).cap_ma == 1800);
    f.in.temp_deci_c += 11;
    assert(poll_guard(&f, 103, true).phase == TIDE_REBUILD && f.g.sampler.tick == 1);
    assert(poll_guard(&f, 102, true).phase == TIDE_INACTIVE);
    puts("PASS: stalled loop, tighter upstream, scene switch, invalid current and time reversal");
}

static void invalidation(void) {
    for (int i=0; i<17; ++i) {
        fixture_t f = start(false, true);
        switch (i) {
            case 0: f.c.enabled = false; break;
            case 1: f.c.verified = false; break;
            case 2: f.c.owned = false; break;
            case 3: f.c.dry_run = true; break;
            case 4: f.c.confirmed_ma = -1; break;
            case 5: f.c.floor_ma = 0; break;
            case 6: f.c.max_ma = 3999; break;
            case 7: f.c.source = CHG_SRC_NONE; break;
            case 8: f.c.source = CHG_SRC_WIRELESS; break;
            case 9: f.d.want_bypass = true; break;
            case 10: f.d.want_charge_stop = true; break;
            case 11: f.d.state = ARB_HARD_CUTOFF; break;
            case 12: f.in.oplus_current = true; break;
            case 13: f.in.bypass_applied = true; break;
            case 14: f.d.state = ARB_NIGHT_CAP; break;
            case 15: f.d.state = ARB_CC; break;
            case 16: f.in.oplus_plc = true; break;
        }
        if (i <= 8) {
            tide_guard_t snapshot = f.g;
            assert(!tide_missing(&snapshot, &f.c, 111).cap_ma && !snapshot.cap_ma);
        }
        assert(!poll_guard(&f, 111, true).cap_ma && !f.g.cap_ma);
    }
    fixture_t f = start(true, true);
    ++f.c.generation;
    assert(tide_missing(&f.g, &f.c, 112).phase == TIDE_INACTIVE);
    assert(poll_guard(&f, 113, false).phase == TIDE_WARMING);
    assert(!tide_missing(&f.g, &f.c, NAN).cap_ma);
    puts("PASS: authorization, ownership, generation, stop, bypass and non-linear channel exclusions");
}

static void trend(void) {
    for (int slow=0; slow<2; ++slow) {
        fixture_t f = start(false, false);
        f.in.temp_deci_c = 420;
        for (int i=0; i<80; ++i) {
            f.in.temp_deci_c = 420 + (i >= 40) + i%2;
            poll_guard(&f, 102+i*(slow ? 1.2 : 1.), false);
            if (i < 79) assert(!f.g.elapsed);
        }
        assert(f.g.trend == 40 && fabs(f.g.elapsed-(slow ? 48 : 40)) < 1e-6);
        assert(f.g.deadline == (slow ? 10 : 5));
    }
    puts("PASS: non-overlapping means, real elapsed time and alternating noise");
}

static void reserve(void) {
    tide_reserve_t r = {0};
    int initial = tide_reserve_limit(&r, 100, 0, 40, 1000, 12000);
    assert(initial > 1000 && initial < 12000 && initial%200 == 0);
    int before = tide_reserve_limit(&r, 101, 6000, 40, 1000, initial);
    double stored = r.square;
    assert(stored > 0 && before <= initial);
    r.gap = true;
    assert(tide_reserve_limit(&r, 102, 500, 60, 1000, 12000) == before);
    assert(r.square == stored);
    /* A stalled loop can only increase the reserve when it wakes. */
    assert(tide_reserve_limit(&r, 108, 6000, 32, 1000, 12000) < before);
    assert(r.square == 36);
    r.gap = true;
    assert(tide_reserve_limit(&r, 111, 1000, 25, 1000, 12000) == 1000);
    assert(r.square == 36);
    assert(tide_reserve_limit(&r, 112, 1000, 40, 1000, 1100) == 1100);
    assert(r.square > 1 && r.square < 36);
    assert(!tide_reserve_limit(&r, 113, 1000, 40, 1000, 0));
    assert(!r.square && !r.cap_ma && !r.gap);
    assert(tide_reserve_limit(&r, 114, 0, -10, 800, 5000) == 800);
    puts("PASS: heat survives gaps, tightens during rebuild and resets on upstream stop");
}

int main(void) {
    reserve();
    deadlines();
    interruptions();
    invalidation();
    trend();
    return 0;
}
