#include "../src/oplus.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

/* Real traces are not saved. Replay only the reported window totals/means. */
static op_sample_t sample = {.raw_valid=true, .usb_online=1};
static op_meter_t meter;

static void take(double ts, int raw, int q) {
    sample.counter_uah = q;
    oplus_update_meter(&meter, &sample, ts, true, 60, raw);
}

static void start(int raw) {
    meter = (op_meter_t){0};
    take(0, 25, 3000000);
    assert(sample.estimate_ma == -1);
    for (int i=1; i<=4; i++) {
        take(2*i, raw, 3000000);
        assert(sample.stable == i);
        assert(sample.estimate_ma == (i == 4 ? -raw*2 : -1));
    }
}

static void window(int raw, int total, double seconds) {
    start(raw);
    for (int i=1; i<=44; i++) take(8+seconds*i/44, raw, 3000000+total*i/44);
}

static void compare(void) {
    op_comparison_t t = {0};
    long on = 1234567900;
    assert(!oplus_schedule(&t, on-30, on-60, 0));
    assert(oplus_schedule(&t, on, on-60, 0));
    assert(!oplus_schedule(&t, on, on-60, 0));
    long q = 3000000;
    for (int i=-60; i<=87; i+=3) {
        int b = i >= 0 && i < 45;
        sample.cool_down = b ? 3 : i < 0 ? 7 : 13;
        sample.fast_type = 106;
        strcpy(sample.plc_protocol, b ? "VOOC[vooc]" : "PD[buck]");
        sample.bypass_common = b;
        sample.plc_status = b ? 2 : 1;
        sample.counter_uah = (int)(q += b ? 800 : 2400);
        oplus_observe(&t,on+i,60+i,&sample,"Charging",i<0 ? -2798 : b ? -640 : -3279,b ? 322 : 325,64);
    }
    assert(!strcmp(t.state,"complete"));
    assert(t.phase[0].raw == -2798 && t.phase[1].raw == -640 && t.phase[2].raw == -3279);
    assert(t.phase[0].delta_uah == 24000 && t.phase[1].delta_uah == 8000 && t.phase[2].delta_uah == 24000);
    assert(t.phase[1].states == 1 && t.phase[1].cool == 3 && t.phase[1].count == 11);
    assert(t.phase[0].plc_status == 1 && t.phase[1].plc_status == 2 && t.phase[2].plc_status == 1);
    assert(!strcmp(t.phase[1].plc_protocol,"VOOC[vooc]") && t.phase[1].bypass_common == 1);
    oplus_observe(&t,on+690,750,NULL,NULL,0,0,0); assert(!t.state);
    assert(oplus_schedule(&t,on,on-60,1));
    oplus_observe(&t,on-50,11,&sample,"Full",0,325,100);assert(!strcmp(t.state,"timing"));
    assert(oplus_schedule(&t,on,on-60,1));
    oplus_observe(&t,on-57,4,NULL,NULL,0,0,0);assert(!strcmp(t.state,"disconnected"));
    assert(oplus_schedule(&t,on,on-60,1));
    for (int i=-60;i<=87;i+=3) {
        sample.counter_uah = -1;
        oplus_observe(&t,on+i,61+i,&sample,i<0?"Charging":"Full",i<0?-650:0,322,100);
    }
    assert(!strcmp(t.state,"complete") && t.phase[1].states == 2 && !t.phase[1].counter_valid);
    assert(oplus_schedule(&t,0,on+90,151) && !t.state);
    puts("PASS: OEM schedule, 3-phase PJX110 medians, nonzero top-up, Full, cancellation, unplug, gap and expiry");
}

static void passive(void) {
    op_watch_t w = {0};
    op_sample_t s = {.usb_online=1, .plc_status=2};
    for (int i=0; i<27; i++) oplus_watch(&w, &s, i*2, 66+i/9, 299);
    assert(w.samples==27 && w.changes==0 && w.last_code==2);
    s.plc_status=0;
    oplus_watch(&w, &s, 54, 68, 295);
    assert(w.changes==1 && w.previous_code==2 && !w.last_code && w.change_temp==295 && w.change_soc==68);
    s.plc_status=2;
    oplus_watch(&w, &s, 57, 68, 296);
    assert(w.changes==2 && !w.previous_code && w.last_code==2);
    oplus_watch(&w, &s, 67, 68, 296);
    assert(w.samples==1 && !w.changes);
    s.plc_status=-1; oplus_watch(&w, &s, 68, 68, 296); assert(!w.samples);
    s.plc_status=1; oplus_watch(&w, &s, 69, 68, 296); assert(w.samples==1 && !w.changes);
    s.usb_online=0; oplus_watch(&w, &s, 70, 68, 296); assert(!w.samples);
    s.usb_online=1; oplus_watch(&w, &s, 71, 68, 296);
    oplus_watch(&w, NULL, 72, 68, 296); assert(!w.samples);
    puts("PASS: PJX110 automatic PLC observations, transitions, gaps, disconnect and missing data");
}

int main(void) {
    passive();
    compare();
    window(-2480, 124000, 88.0);
    assert(sample.average_ma == 5073 && sample.window_sec == 88 && sample.estimate_ma == 4960);
    window(-2304, 122000, 88.5);
    assert(sample.average_ma == 4963 && sample.estimate_ma == 4608);
    take(99, -2304, 3119900); /* counter fell */
    assert(!sample.stable && sample.estimate_ma == -1 && sample.average_ma == -1);
    start(-640);take(17, -640, 3005000);assert(!sample.stable);
    start(-640);take(8, -640, 3005000);assert(!sample.stable);
    start(-640);take(10, 25, 3005000);assert(!sample.stable);
    start(-640);take(10, -640, -1);assert(!sample.stable);
    start(-640);take(10, -640, 3000);assert(!sample.stable);
    start(-640);take(10, -640, 10800000);assert(!sample.stable);
    start(-640);take(10, -640000, 3005000);assert(!sample.stable);
    start(-640);sample.usb_online=0;take(10, -640, 3005000);assert(!sample.stable);
    sample.usb_online=1;start(-640);oplus_update_meter(&meter,&sample,10,false,60,-640);
    assert(!sample.stable && sample.estimate_ma == -1 && sample.average_ma == -1);
    window(-2400, 60000, 88.0); /* 1x conflicts with prior PJX110 2x */
    assert(sample.average_ma == -1 && sample.estimate_ma == -1 && meter.conflict);
    start(-2400);
    for (int i=1; i<=44; i++) take(8+2*i, -2400, 3000000+(i<=22 ? i*2300 : 50600+(i-22)*3100));
    assert(meter.conflict && sample.average_ma == -1); /* individually plausible, mutually inconsistent */
    start(-2400);
    for (int i=1; i<=22; i++) take(8+2*i, -2400, 3000000+(i<22 ? 0 : 59000));
    assert(meter.conflict && sample.estimate_ma == -1);
    /* Recovery takes two entirely new good segments. */
    for (int i=1; i<=44; i++) take(52+2*i, -2400, 3059000+i*2700);
    assert(!meter.conflict && sample.average_ma == 4860);
    for (int i=1; i<=22; i++) take(140+2*i, -2400, 3177800);
    assert(meter.conflict && sample.average_ma == -1 && sample.estimate_ma == -1);
    puts("PASS: PJX110 88/88.5s replay, transition, direction, counter, timing, conflict and recovery");
    return 0;
}
