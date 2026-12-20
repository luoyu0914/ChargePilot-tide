/* Test-only OEM store model. No access to live charge interfaces. */
#include "../src/hal.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
static cp_hal_t h;
static int writes,fail=-1,ignore=-1;
static char path[1024];
static void put(const char *name,const char *value) {
    assert(*h.sysfs_root && !strncmp(name,h.sysfs_root,strlen(h.sysfs_root)));
    FILE *f=fopen(name,"w"); assert(f); fprintf(f,"%s\n",value); assert(!fclose(f));
}
bool op_test_store(int i,const char *file,const char *cmd) {
    writes++;
    if (i==fail) return false;
    if (i==ignore) return true;
    char buf[80];
    if (i==OP_PLC_SLOT) {
        assert(!strcmp(cmd,"switch=1|callname=ChargePilot") || !strcmp(cmd,"switch=0|callname=ChargePilot"));
        put(file,cmd[7]=='1'?"status=41":"status=37");
    } else if (i==OP_SLOW_SLOT) {
        assert(strcmp(cmd,"0,0,0")); snprintf(buf,sizeof(buf),"%s,1999",cmd); put(file,buf);
    } else put(file,cmd);
    return true;
}
static void request(unsigned mask) {
    char buf[80];snprintf(path,sizeof(path),"%s/runtime/pjx110.control0",h.moddir);
    snprintf(buf,sizeof(buf),"v1 %ld %ld %u 50 12",(long)getpid(),(long)time(NULL),mask);put(path,buf);
}
static void policy(int on) {
    char buf[80];snprintf(path,sizeof(path),"%s/runtime/pjx110.control0",h.moddir);
    snprintf(buf,sizeof(buf),"v2 %ld %ld %d 0 0",(long)getpid(),(long)time(NULL),on);put(path,buf);
}
static void check(const char *suffix,const char *want) {
    char buf[80]; snprintf(path,sizeof(path),"%s/sys/class/oplus_chg/%s",h.sysfs_root,suffix);
    FILE *f=fopen(path,"r");assert(f && fgets(buf,sizeof(buf),f));fclose(f);buf[strcspn(buf,"\n")]=0;assert(!strcmp(buf,want));
}
int main(int argc,char **argv) {
    assert(argc==2 && *argv[1] && strlen(argv[1])<400);
    strcpy(h.sysfs_root,argv[1]);strcpy(h.moddir,argv[1]);h.op_scope=OP_PJX_15_6118;
    strcpy(h.op_firmware,"PJX110_15.0.0.860(CN01)");
    cp_config_t cfg; config_init_defaults(&cfg);cfg.night_enable=1;cfg.soc_limit_enable=1;
    sensor_snapshot_t s={.src=CHG_SRC_WIRED,.soc=55,.temp_deci_c=310,.valid=true,
        .op={.usb_online=1,.raw_valid=true,.fast=1,.mmi=1,.protocol_type=2}};
    engine_decision_t d={.night_local_min=1,.active_wall_deci_c=410};
    op_control_t *c=&h.op_control;
    op_control_start(&h);assert(c->ready && c->plc_on==41 && c->plc_off==37);
    op_control_poll(&h,&cfg,&s);assert(c->available==15 && !c->armed && !writes);
    request(15);op_control_poll(&h,&cfg,&s);assert(c->armed==15 && !writes && !(h.caps&HAL_CAP_TRUE_BYPASS));
    op_control_apply(&h,&cfg,&s,&d);assert(c->held==(OP_SOC|OP_SLOW) && writes==2);
    check("common/chg_up_limit","1,80,0,70,0"); check("battery/slow_chg_en","50,12,1,1999");
    op_control_apply(&h,&cfg,&s,&d);assert(writes==2);
    cfg.night_enable=0;op_control_apply(&h,&cfg,&s,&d);check("battery/slow_chg_en","50,12,0,1999");
    cfg.soc_limit_enable=0;op_control_apply(&h,&cfg,&s,&d);check("common/chg_up_limit","0,80,0,75,0");
    assert(c->slow_disabled_only && !strcmp(c->result,"disabled_only"));
    puts("PASS: original SOC settings, night exception, sentinel slow disable, idempotent readback");
    cp_engine_t engine;engine_init(&engine);
    engine_input_t in={.src=CHG_SRC_WIRED,.now_s=100,.soc=60,.temp_deci_c=300,.screen=SCREEN_INTERACTIVE,
        .fg_pkg="game.test",.app_resolved=true,.app_game_trigger=true,.oplus_plc=true,.hal_caps=h.caps};
    d=engine_step(&engine,&cfg,&in);assert(d.want_bypass);
    op_control_apply(&h,&cfg,&s,&d);assert(h.applied_bypass);check("common/plc","status=41");
    in.app_game_trigger=false;in.now_s+=3;d=engine_step(&engine,&cfg,&in);assert(!d.want_bypass);
    op_control_apply(&h,&cfg,&s,&d);check("common/plc","status=37");
    in.app_game_trigger=true;in.now_s+=3;in.temp_deci_c=500;d=engine_step(&engine,&cfg,&in);
    assert(d.want_charge_stop && !d.want_bypass);op_control_apply(&h,&cfg,&s,&d);assert(h.applied_stop);
    op_control_release(&h);assert(!h.caps && !c->held);check("battery/mmi_charging_enable","1");
    puts("PASS: synthetic kernel enum, game/app PLC enter and leave, thermal priority and MMI restore");
    request(2);op_control_poll(&h,&cfg,&s);cfg.night_enable=1;d=(engine_decision_t){.night_local_min=1};
    op_control_apply(&h,&cfg,&s,&d);assert(c->held==2);check("battery/slow_chg_en","50,12,1,1999");
    put(path,"30,10,1,900");int old=writes;op_control_apply(&h,&cfg,&s,&d);
    assert(c->blocked==2 && !c->held && writes==old);check("battery/slow_chg_en","30,10,1,900");
    op_control_start(&h);request(1);op_control_poll(&h,&cfg,&s);fail=0;d.want_charge_stop=true;
    op_control_apply(&h,&cfg,&s,&d);assert(!c->held && !h.applied_stop && c->blocked==1);fail=-1;
    op_control_start(&h);request(1);op_control_poll(&h,&cfg,&s);ignore=0;
    for (int k=0;k<5;k++) op_control_apply(&h,&cfg,&s,&d);
    assert(!c->held && !h.applied_stop && c->blocked==1);ignore=-1;
    puts("PASS: external takeover, rejected store and ignored store disarm without fighting the system");
    op_control_start(&h);request(1);op_control_poll(&h,&cfg,&s);op_control_apply(&h,&cfg,&s,&d);assert(c->held==1);
    fail=0;op_control_release(&h);assert(c->held==1 && !c->armed && !strcmp(c->result,"restore_pending"));
    fail=-1;op_control_start(&h);assert(!c->held);check("battery/mmi_charging_enable","1");
    puts("PASS: failed release remains journaled; same-boot recovery releases only owned vote");
    request(OP_STOP);op_control_poll(&h,&cfg,&s);op_control_apply(&h,&cfg,&s,&d);assert(h.applied_stop);
    fail=0;cfg.dry_run=1;op_control_poll(&h,&cfg,&s);old=writes;
    fail=-1;op_control_poll(&h,&cfg,&s);assert(writes==old && c->held==OP_STOP);
    request(0);op_control_poll(&h,&cfg,&s);assert(!c->held && !c->armed && !strcmp(c->result,"restored"));
    check("battery/mmi_charging_enable","1");
    cfg.dry_run=0;cfg.night_enable=0;d=(engine_decision_t){.want_bypass=true,.active_wall_deci_c=410};
    request(OP_PLC);op_control_poll(&h,&cfg,&s);op_control_apply(&h,&cfg,&s,&d);
    check("common/plc","status=41");put(path,"status=0");old=writes;
    op_control_release(&h);assert(c->held==OP_PLC && !strcmp(c->result,"restore_pending") && writes==old);
    put(path,"status=37");op_control_release(&h);assert(!c->held && writes==old);
    puts("PASS: explicit restore retry in dry-run and no PLC stores while status is NOT_ALLOW");
    strcpy(h.op_firmware,"PJX110_15.0.0.861(CN01)");
    check("battery/slow_chg_en","30,10,1,900"); put(path,"0,0,0,0");
    op_control_start(&h);old=writes;op_control_poll(&h,&cfg,&s);
    assert(c->checking==15 && !c->available && !c->armed && writes==old);
    put(path,"50,12,0,900");op_control_poll(&h,&cfg,&s);
    assert(c->checking==OP_SLOW && c->available==13 && writes==old);
    request(OP_SLOW);op_control_poll(&h,&cfg,&s);assert(c->armed==OP_SLOW && writes==old);
    check("battery/slow_chg_en","50,12,0,900");put(path,"40,10,0,900");
    cfg.night_enable=1;d=(engine_decision_t){.night_local_min=1};
    op_control_apply(&h,&cfg,&s,&d);assert(c->blocked==OP_SLOW && !c->held && writes==old);
    put(path,"0,0,0,0");op_control_start(&h);op_control_poll(&h,&cfg,&s);
    request(OP_SLOW|OP_SOC|OP_PLC);op_control_poll(&h,&cfg,&s);cfg.soc_limit_enable=1;
    op_control_apply(&h,&cfg,&s,&d);assert(c->held==(OP_SLOW|OP_SOC));
    cfg.night_enable=0;d.want_bypass=true;d.active_wall_deci_c=410;
    op_control_apply(&h,&cfg,&s,&d);op_control_apply(&h,&cfg,&s,&d);assert(c->held==(OP_PLC|OP_SOC));
    cfg.night_enable=1;op_control_apply(&h,&cfg,&s,&d);assert(c->held==(OP_SLOW|OP_SOC));
    op_control_release(&h);assert(!c->held && c->slow_disabled_only);check("common/plc","status=37");
    check("battery/slow_chg_en","50,12,0,1999");check("common/chg_up_limit","0,80,0,75,0");
    puts("PASS: .861 changing baselines, pre-store conflict, slow/PLC switching and SOC restoration");
    cfg.soc_limit_enable=cfg.night_enable=0;s.op.vooc_charging=1;
    op_control_poll(&h,&cfg,&s);policy(1);op_control_poll(&h,&cfg,&s);
    assert(c->automatic && c->armed==15 && !(h.caps&HAL_CAP_WIRED_CURR));
    d=(engine_decision_t){.active_wall_deci_c=400};
    const int targets[]={500,1500,2000,4600,6000,9100,12000};
    const int watts[]={16,16,22,49,66,100,100};
    for (int k=0;k<7;k++) {
        old=writes; d.target_ma=targets[k]; op_control_apply(&h,&cfg,&s,&d);
        assert(c->held==OP_SLOW && c->watt==watts[k] && c->policy_ma==targets[k]);
        assert(c->vote_ma>=1500 && c->vote_ma<=(targets[k]<1500?1500:targets[k]));
        assert(writes==old+(k==0 || watts[k]!=watts[k-1]));
    }
    check("battery/slow_chg_en","100,100,1,1999");
    d.target_ma=5999;op_control_apply(&h,&cfg,&s,&d);assert(c->watt==64);
    s.op.protocol_type=1;op_control_apply(&h,&cfg,&s,&d);assert(!c->held && !c->vote_ma);
    check("battery/slow_chg_en","50,12,0,1999");s.op.protocol_type=2;
    puts("PASS: shared mA target, 1500 floor, 50/65 discontinuities, one-write steps and protocol fallback");
    d.target_ma=2000;op_control_apply(&h,&cfg,&s,&d);
    ignore=OP_SLOW_SLOT;d.target_ma=4000;op_control_apply(&h,&cfg,&s,&d);
    assert(c->lease[OP_SLOW_SLOT].pending>0);ignore=-1;
    op_control_start(&h);assert(c->automatic && !c->held && !c->armed);
    check("battery/slow_chg_en","50,12,0,1999");
    op_control_poll(&h,&cfg,&s);assert(c->checking==15);op_control_poll(&h,&cfg,&s);
    op_control_apply(&h,&cfg,&s,&d);check("battery/slow_chg_en","100,44,1,1999");
    d.target_ma=2000;op_control_apply(&h,&cfg,&s,&d);
    put(path,"100,44,1,1999");old=writes;op_control_release(&h);
    assert(c->blocked==OP_SLOW && writes==old);put(path,"50,12,0,1999");
    puts("PASS: crash between steps restores owned value; confirmed previous step is no longer owned");
    op_control_start(&h);op_control_poll(&h,&cfg,&s);op_control_poll(&h,&cfg,&s);
    engine_init(&engine);cfg.bypass_temp_enable=1;cfg.bypass_temp_on_deci=420;cfg.bypass_temp_off_deci=390;
    in.app_game_trigger=false;in.oplus_current=true;in.temp_deci_c=s.temp_deci_c=420;in.now_s+=5;
    d=engine_step(&engine,&cfg,&in);assert(d.state==ARB_TEMP_BYPASS && d.want_bypass);
    op_control_apply(&h,&cfg,&s,&d);assert(h.applied_bypass);
    in.temp_deci_c=s.temp_deci_c=500;in.now_s+=5;d=engine_step(&engine,&cfg,&in);
    op_control_apply(&h,&cfg,&s,&d);assert(h.applied_stop && !h.applied_bypass);
    op_control_release(&h);assert(c->automatic && !c->held);
    in.temp_deci_c=s.temp_deci_c=310;in.now_s+=5;in.app_game_trigger=true;cfg.game_policy=GAME_POLICY_CURRENT;
    engine_init(&engine);d=engine_step(&engine,&cfg,&in);assert(d.target_ma==cfg.game_max_ma);
    cfg.night_enable=1;cfg.night_max_ma=1000;in.local_min_of_day=1;in.now_s+=3;
    d=engine_step(&engine,&cfg,&in);assert(d.target_ma==1000);
    op_control_poll(&h,&cfg,&s);op_control_poll(&h,&cfg,&s);
    d=(engine_decision_t){.target_ma=3000,.active_wall_deci_c=410,.night_local_min=720};
    op_control_apply(&h,&cfg,&s,&d);assert(c->held==OP_SLOW);
    d.want_bypass=true;op_control_apply(&h,&cfg,&s,&d);assert(c->held==OP_PLC);
    d.want_bypass=false;op_control_apply(&h,&cfg,&s,&d);assert(c->held==OP_SLOW);
    d.state=ARB_HARD_CUTOFF;d.want_charge_stop=true;fail=OP_MMI_SLOT;
    op_control_apply(&h,&cfg,&s,&d);assert(!h.applied_stop && c->vote_ma==1500 && c->held==OP_SLOW);
    fail=-1;
    puts("PASS: automatic PLC and slow are mutually exclusive; failed hard stop retains lowest SVOOC request");
    policy(0);op_control_poll(&h,&cfg,NULL);assert(!c->automatic && !c->armed);
    puts("PASS: native temperature PLC, hard stop priority, game current and tighter night cap");
    return 0;
}
