/* PJX110 V2: explicit local opt-in. Revalidate each connection, never inherit generic nodes. */
#include "hal.h"
#include "node_io.h"
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <linux/magic.h>
#include <time.h>

/* .860 has a public driver reference. .861 has matching observed read
 * formats, not a verified store ABI. No OTA range or generic fallback. */
static bool observed_ota(const cp_hal_t *h) {
    return !strcmp(h->op_firmware,"PJX110_15.0.0.861(CN01)");
}
static bool supported_ota(const cp_hal_t *h) {
    return !strcmp(h->op_firmware,"PJX110_15.0.0.860(CN01)") || observed_ota(h);
}
#define SIZE (CP_MAX_PATH+96)
static const char *nodes[OP_SLOTS]={"battery/mmi_charging_enable","battery/slow_chg_en","common/chg_up_limit","common/plc"};
static void node(const cp_hal_t *h, int slot, char *path) {
    snprintf(path,SIZE,"%s/sys/class/oplus_chg/%s",h->sysfs_root,nodes[slot]);
}
static void runtime(const cp_hal_t *h, char *path, const char *name, int slot) {
    snprintf(path,SIZE,"%s/runtime/pjx110.%s%d",h->moddir,name,slot);
}
static bool record(const char *path, char *out, size_t size) {
    int fd=open(path,O_RDONLY|O_CLOEXEC|O_NONBLOCK|O_NOFOLLOW);
    if (fd<0) return false;
    struct stat st;
    bool ok=!fstat(fd,&st) && S_ISREG(st.st_mode) && st.st_size>0 && (size_t)st.st_size<size &&
        read(fd,out,st.st_size)==st.st_size && out[st.st_size-1]=='\n' && !memchr(out,0,st.st_size);
    if (ok) out[st.st_size-1]=0;
    close(fd); return ok;
}
/* Canonical decimal fields only, including journal recovery. Never replay
 * free-form sysfs strings or paths. Slow's fourth field is read-only. */
static bool fields(const char *p, int *v, int count) {
    for (int i=0;i<count;i++) {
        size_t n=strspn(p,"0123456789");
        if (!n || n>8 || (n>1 && *p=='0') || p[n]!=(i+1<count?',':0)) return false;
        v[i]=(int)strtol(p,NULL,10); p+=n+1;
    }
    return true;
}
static bool current(const cp_hal_t *h,int i,char *out) {
    char path[SIZE],buf[96]; int v[5]; node(h,i,path);
    if (cp_read_node_line(path,buf,sizeof(buf))) return false;
    buf[strcspn(buf,"\r\n")]=0;
    if (i==OP_PLC_SLOT) {
        if (strncmp(buf,"status=",7) || !fields(buf+7,v,1)) return false;
        if (v[0]==h->op_control.plc_off) strcpy(out,"0");
        else if (v[0]==h->op_control.plc_on) strcpy(out,"1");
        else return false;
    } else if (i==OP_SLOW_SLOT) {
        if (!fields(buf,v,4) || v[0]>100 || v[1]>=65535 || v[2]>1) return false;
        snprintf(out,40,"%d,%d,%d",v[0],v[1],v[2]);
    } else {
        if (strlen(buf)>=40 || !fields(buf,v,i==OP_MMI_SLOT?1:5) || v[0]>1) return false;
        strcpy(out,buf);
    }
    return true;
}
static bool allowed(int i,const char *before,const char *target) {
    int a[5],b[5];
    if (i==OP_MMI_SLOT) return !strcmp(before,"1") && !strcmp(target,"0");
    if (i==OP_PLC_SLOT) return !strcmp(before,"0") && !strcmp(target,"1");
    if (i==OP_SLOW_SLOT)
        return fields(before,a,3) && fields(target,b,3) && !a[2] && b[2]==1 &&
               ((!a[0] && !a[1]) || (a[0]>=1 && a[0]<=100 && a[1]>=1 && a[1]<65535)) &&
               ((b[0]>=10 && b[0]<=80 && b[1]>=5 && b[1]<=30) ||
                (b[0]==100 && b[1]>=16 && b[1]<=100 && b[1]!=50 && b[1]!=65));
    /* The reference driver's display buffer does not clear trailing bytes.
     * Require identical length, no previous active policy, no force mode. */
    return strlen(before)==strlen(target) && fields(before,a,5) && fields(target,b,5) &&
        !a[0] && !a[2] && a[1]<=100 && a[3]<=100 && !a[4] && b[0]==1 && !b[2] && !b[4] &&
        b[1]>=50 && b[1]<=99 && b[3]>=30 && b[3]<b[1];
}
static void restore_value(int i,const op_lease_t *l,char *out) {
    strcpy(out,l->before);
    /* pct=watt=0 is a factory sentinel, not a valid store command. Restore
     * disabled semantics using the accepted parameters, never write zeros. */
    if (i==OP_SLOW_SLOT && !strcmp(out,"0,0,0")) {
        strcpy(out,l->requested); out[strlen(out)-1]='0';
    }
}
static bool send_value(cp_hal_t *h,int i,const char *value) {
    char path[SIZE],cmd[80]; node(h,i,path);
    if (i==OP_PLC_SLOT) snprintf(cmd,sizeof(cmd),"switch=%s|callname=ChargePilot",value);
    else snprintf(cmd,sizeof(cmd),"%s",value);
#ifdef OP_TEST_DRIVER
    /* Never compiled into the installation package. */
    if (!*h->sysfs_root) return false;
    extern bool op_test_store(int,const char *,const char *);
    return op_test_store(i,path,cmd);
#else
    int fd=open(path,O_WRONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
    if (fd<0) return false;
    /* Check the opened object before truncating any fixture. A mock root
     * must never redirect a simulated store to the device's sysfs. */
    struct statfs fs;
    struct stat st;
    bool mock=*h->sysfs_root!=0;
    if (fstatfs(fd,&fs) || fstat(fd,&st) || !S_ISREG(st.st_mode) ||
        (mock ? (fs.f_type==SYSFS_MAGIC || ftruncate(fd,0)) : fs.f_type!=SYSFS_MAGIC)) {
        close(fd); return false;
    }
    size_t len=strlen(cmd);
    bool ok=write(fd,cmd,len)==(ssize_t)len;
    close(fd); return ok;
#endif
}
static void sync_dir(const cp_hal_t *h) {
    char path[SIZE]; snprintf(path,sizeof(path),"%s/runtime",h->moddir);
    int fd=open(path,O_DIRECTORY|O_RDONLY|O_CLOEXEC);
    if (fd>=0) { (void)fsync(fd); close(fd); }
}
/* Fixed local paths, private files. Never import consent via config.conf. */
static bool save_record(cp_hal_t *h,const char *name,int i,const char *buf) {
    char path[SIZE],tmp[SIZE];
    runtime(h,path,name,i); runtime(h,tmp,"pending",i);
    unlink(tmp);
    int fd=open(tmp,O_CREAT|O_EXCL|O_NOFOLLOW|O_WRONLY|O_CLOEXEC,0600);
    if (fd<0) return false;
    size_t n=strlen(buf);
    bool ok=write(fd,buf,n)==(ssize_t)n && !fsync(fd);
    close(fd);
    if (!ok || rename(tmp,path)) { unlink(tmp); return false; }
    sync_dir(h); return true;
}
static bool automatic_mode(cp_hal_t *h,bool enable) {
    char path[SIZE],buf[80];
    runtime(h,path,"policy",0);
    if (enable) {
        snprintf(buf,sizeof(buf),"v1 %s\n",h->op_firmware);
        if (!save_record(h,"policy",0,buf)) return false;
    } else if (unlink(path) && errno!=ENOENT) return false;
    else sync_dir(h);
    h->op_control.automatic=enable;
    return true;
}
static bool remember(cp_hal_t *h,int i) {
    op_control_t *c=&h->op_control; op_lease_t *l=&c->lease[i];
    char path[SIZE],buf[192];runtime(h,path,"lease",i);
    if (!(c->held&(1u<<i)) && !access(path,F_OK)) return false;
    /* During a live step change either target may be observable on restart. */
    int n=snprintf(buf,sizeof(buf),"v1 %s %d %s %s%s%s\n",c->boot,i,l->before,l->requested,
                   *l->previous?" ":"",l->previous);
    if (n<=0 || (size_t)n>=sizeof(buf) || !save_record(h,"lease",i,buf)) return false;
    c->held|=1u<<i; return true;
}
/* Once the new setting is confirmed the old step no longer belongs to us. */
static void confirmed(cp_hal_t *h,int i) {
    op_control_t *c=&h->op_control; op_lease_t *l=&c->lease[i];
    l->pending=0;
    if (!*l->previous) return;
    l->previous[0]=0;
    if (!remember(h,i)) { c->blocked|=1u<<i; c->result="journal_error"; }
}
static void forget(cp_hal_t *h,int i) {
    char path[SIZE]; runtime(h,path,"lease",i);
    unlink(path); sync_dir(h);
    h->op_control.held&=~(1u<<i);
    h->op_control.lease[i]=(op_lease_t){0};
}
static void release_one(cp_hal_t *h,int i) {
    op_control_t *c=&h->op_control; unsigned bit=1u<<i;
    if (!(c->held&bit)) return;
    op_lease_t *l=&c->lease[i]; char cur[40],back[40];
    restore_value(i,l,back);
    if (!current(h,i,cur)) { c->blocked|=bit; c->result="restore_pending"; return; }
    if (l->pending>0 && (!strcmp(cur,l->before) || !strcmp(cur,l->previous))) {
        /* A store accepted immediately before release can still be in flight. */
        for (int n=0;n<4 && (!strcmp(cur,l->before) || !strcmp(cur,l->previous));n++) {
            usleep(50000);
            if (!current(h,i,cur)) { c->blocked|=bit; c->result="restore_pending";return; }
        }
    }
    /* While settling, leave the transition journal intact until release is confirmed. */
    const char *owned=(*l->previous && !strcmp(cur,l->previous))?l->previous:l->requested;
    if (!strcmp(cur,owned)) {
        if (l->pending<0) { c->result="restore_pending"; return; }
        if (!send_value(h,i,back)) { c->result="restore_pending"; l->pending=-1; c->blocked|=bit; return; }
        l->pending=-1;
        /* The reference PLC disable schedules work about 1 s later. */
        int tries=i==OP_PLC_SLOT?15:3;
        for (int n=0;n<=tries;n++) {
            if (current(h,i,cur) && strcmp(cur,l->requested) && strcmp(cur,l->previous)) break;
            if (n==tries) { c->blocked|=bit; c->result="restore_pending"; return; }
            usleep(100000);
        }
    }
    if (strcmp(cur,back) && strcmp(cur,l->before)) {
        c->blocked|=bit; c->result="conflict";
    } else {
        if (i==OP_SLOW_SLOT && strcmp(back,l->before) && !strcmp(cur,back))
            c->slow_disabled_only=true;
        /* The factory slow sentinel can only be restored as pct,watt,0. */
        if (observed_ota(h) && c->armed && !strcmp(cur,back)) strcpy(c->baseline[i],cur);
        if (!c->blocked || !strcmp(c->result,"restore_pending"))
            c->result=c->slow_disabled_only?"disabled_only":"restored";
    }
    forget(h,i);
}
static void publish(cp_hal_t *h) {
    op_control_t *c=&h->op_control;
    h->caps=c->armed ? HAL_CAP_OPLUS_NATIVE | ((c->armed&OP_STOP)?HAL_CAP_CHARGE_DISABLE:0) : 0;
    h->control_configured=c->armed!=0;
    h->touched_hardware=c->held!=0;
    h->applied_stop=(c->held&OP_STOP) && c->lease[OP_MMI_SLOT].pending==0;
    h->applied_bypass=(c->held&OP_PLC) && c->lease[OP_PLC_SLOT].pending==0;
    h->bypass_result=h->applied_bypass?"plc_readback":"none";
    strcpy(h->backend_name,c->armed?"oplus:pjx110:experimental":"oplus:pjx110:monitor");
}
void op_control_release(cp_hal_t *h) {
    if (h->op_scope!=OP_PJX_15_6118) return;
    op_control_t *c=&h->op_control;
    c->armed=0; c->available=0; c->policy_ma=c->vote_ma=c->watt=0;
    memset(c->baseline,0,sizeof(c->baseline));
    for (int i=OP_SLOTS-1;i>=0;i--) release_one(h,i);
    if (c->held) c->result="restore_pending";
    else if (c->result && !strcmp(c->result,"armed")) c->result="idle";
    publish(h);
}
void op_control_start(cp_hal_t *h) {
    if (h->op_scope!=OP_PJX_15_6118) return;
    op_control_t *c=&h->op_control; char path[SIZE],buf[192];
    *c=(op_control_t){.result="locked",.plc_off=-1,.plc_on=-1};
    runtime(h,path,"control",0); unlink(path);
    if (!supported_ota(h) || (*h->sysfs_root && strcmp(h->sysfs_root,h->moddir)) ||
        (!*h->sysfs_root && (geteuid()!=0 || getenv("CP_MODEL_NAME") || getenv("CP_DEVICE_NAME") ||
        strcmp(h->moddir,"/data/adb/modules/charge_pilot")))) return;
    snprintf(path,sizeof(path),"%s/proc/sys/kernel/random/boot_id",h->sysfs_root);
    if (cp_read_node_line(path,buf,sizeof(buf))) return;
    buf[strcspn(buf,"\r\n")]=0;
    if (strlen(buf)!=36 || strspn(buf,"0123456789abcdef-")!=36) return;
    strcpy(c->boot,buf);
    op_plc_enum(h);
    c->ready=true; c->result="idle";
    runtime(h,path,"policy",0);
    struct stat policy;
    if (!lstat(path,&policy) && S_ISREG(policy.st_mode) && policy.st_uid==geteuid() &&
        !(policy.st_mode&0077) && record(path,buf,sizeof(buf)) && !strncmp(buf,"v1 ",3) &&
        !strcmp(buf+3,h->op_firmware))
        c->automatic=true;
    for (int i=0;i<OP_SLOTS;i++) {
        runtime(h,path,"lease",i);
        if (access(path,F_OK)) continue;
        op_lease_t l={0}; char boot[40]; int end=0,slot=-1;
        if (!record(path,buf,sizeof(buf)) || sscanf(buf,"v1 %36[0-9a-f-] %1d %39[0-9,] %39[0-9,]%n",
                boot,&slot,l.before,l.requested,&end)!=4 || !end || slot!=i ||
            !allowed(i,l.before,l.requested) || (buf[end] && (i!=OP_SLOW_SLOT || buf[end]!=' ' ||
            strlen(buf+end+1)>=sizeof(l.previous) || !allowed(i,l.before,buf+end+1)))) {
            c->blocked|=1u<<i; c->result="stale_journal"; continue;
        }
        if (strcmp(boot,c->boot)) {
            /* Never replay yesterday's lease on a fresh boot. */
            char stale[SIZE]; runtime(h,stale,"previous",i);
            (void)rename(path,stale); c->blocked|=1u<<i; c->result="stale_journal"; continue;
        }
        if (buf[end]) strcpy(l.previous,buf+end+1);
        l.pending=1; c->lease[i]=l; c->held|=1u<<i;
    }
    op_control_release(h);
}

static unsigned available(cp_hal_t *h,const cp_config_t *cfg) {
    op_control_t *c=&h->op_control;
    unsigned mask=0;
    for (int i=0;i<OP_SLOTS;i++) {
        char path[SIZE],cur[40],target[40]; node(h,i,path);
        unsigned bit=1u<<i;
        if (((c->armed|c->blocked|c->held)&bit) || (i==OP_PLC_SLOT && c->plc_off<0)) continue;
        if (access(path,F_OK) || !current(h,i,cur)) {
            c->unreadable|=bit; c->baseline[i][0]=0; continue;
        }
        /* Root access(W_OK) alone can report success for a read-only attribute. */
        struct stat st;
        if (lstat(path,&st) || !S_ISREG(st.st_mode) || !(st.st_mode&0222) || access(path,W_OK)) {
            c->readonly|=bit; c->baseline[i][0]=0; continue;
        }
        if (i==OP_SOC_SLOT) snprintf(target,sizeof(target),"1,%d,0,%d,0",cfg->soc_max,cfg->soc_min);
        else strcpy(target,i==OP_SLOW_SLOT?"50,12,1":i==OP_MMI_SLOT?"0":"1");
        if (!allowed(i,cur,target)) { c->incompatible|=bit; c->baseline[i][0]=0; continue; }
        /* .861: require two consecutive identical, restorable control
         * settings. No test stores, and do not compare the dynamic slow limit. */
        if (observed_ota(h) && strcmp(c->baseline[i],cur)) {
            strcpy(c->baseline[i],cur); c->checking|=bit; continue;
        }
        mask|=bit;
    }
    return mask & ~c->blocked;
}
static void activate(cp_hal_t *h,unsigned mask,int pct,int watt) {
    op_control_t *c=&h->op_control;
    c->pct=pct; c->watt=watt; c->armed=mask; c->result="armed"; publish(h);
}
/* v1 is a single connection. v2 explicitly saves/revokes automatic strategy
 * mode for this exact firmware. Never replay a command or a hardware value. */
void op_control_poll(cp_hal_t *h,const cp_config_t *cfg,const sensor_snapshot_t *s) {
    op_control_t *c=&h->op_control;
    char path[SIZE],claimed[SIZE],buf[96];
    runtime(h,path,"control",0); runtime(h,claimed,"claimed",0);
    bool connected=s && s->valid && s->src==CHG_SRC_WIRED && s->op.usb_online==1;
    bool eligible=connected && !cfg->dry_run && cfg->poll_sec<=5 && s->op.raw_valid &&
        s->op.usb_status==0 && s->soc>=5 && s->temp_deci_c>=50 && (s->op.mmi==1 || (c->held&OP_STOP));
    /* A failed release needs an explicit retry even if the user has since
     * enabled dry-run or disconnected. Never accept a new opt-in here. */
    if (!eligible || (!c->armed && c->held)) op_control_release(h);
    c->checking=c->unreadable=c->readonly=c->incompatible=0;
    if (eligible && c->ready && supported_ota(h) && ((!c->armed && !c->held) ||
        (c->automatic && !(c->blocked&c->held))) && s->op.mmi==1 &&
        s->temp_deci_c<cfg->hard_cutoff_deci && !(h->op_test.state && !strcmp(h->op_test.state,"running"))) {
        c->available=available(h,cfg);
    } else {
        c->available=0;
        for (int i=0;i<OP_SLOTS;i++) if (!(c->armed&(1u<<i))) c->baseline[i][0]=0;
    }
    if (rename(path,claimed)) {
        if (errno==ENOENT && c->automatic && c->available) {
            /* A late PLC/slow interface must not interrupt an existing stop. */
            c->armed|=c->available; c->pct=100;
            if (!c->blocked && !c->held) c->result="armed";
            publish(h);
        }
        return;
    }
    bool ok=record(claimed,buf,sizeof(buf)); unlink(claimed);
    long pid=0,stamp=0; unsigned mask=0; int pct=0,watt=0,end=0;
    if (!ok) return;
    bool persistent=!strncmp(buf,"v2 ",3);
    if (sscanf(buf,persistent?"v2 %10ld %10ld %2u %2d %2d%n":"v1 %10ld %10ld %2u %2d %2d%n",
               &pid,&stamp,&mask,&pct,&watt,&end)!=5 ||
        !end || buf[end] || pid!=(long)getpid() || stamp<=0 || stamp>time(NULL)+2 || time(NULL)-stamp>15) return;
    char canonical[96];
    snprintf(canonical,sizeof(canonical),"v%d %ld %ld %u %d %d",persistent?2:1,pid,stamp,mask,pct,watt);
    if (strcmp(canonical,buf)) return;
    c->ack=stamp;
    if (!mask) {
        if (persistent && (pct || watt)) { c->result="rejected"; return; }
        bool removed=automatic_mode(h,false);
        for (int i=0;i<OP_SLOTS;i++) if (c->lease[i].pending<0) c->lease[i].pending=0;
        op_control_release(h);
        if (!removed) { c->automatic=false; c->result="disable_failed"; }
        return;
    }
    if (persistent) {
        if (mask!=1 || pct || watt || !eligible || !c->ready || !c->available || c->automatic || c->armed || c->held) {
            if (!c->held) c->result="rejected";
            return;
        }
        if (!automatic_mode(h,true)) { c->result="journal_error"; return; }
        activate(h,c->available,100,0); return;
    }
    if (c->automatic || !eligible || c->armed || c->held || (mask&~c->available) || pct<10 || pct>80 || watt<5 || watt>30 ||
        s->op.mmi!=1 || (h->op_test.state && !strcmp(h->op_test.state,"running"))) {
        if (!c->held) c->result="rejected";
        return;
    }
    activate(h,mask,pct,watt);
}
static bool online(cp_hal_t *h) {
    char path[SIZE],usb[16];
    snprintf(path,sizeof(path),"%s/sys/class/power_supply/usb/online",h->sysfs_root);
    return !cp_read_node_line(path,usb,sizeof(usb)) && (!strcmp(usb,"1\n") || !strcmp(usb,"1"));
}
static void step(cp_hal_t *h,int i,const char *target) {
    op_control_t *c=&h->op_control; unsigned bit=1u<<i;
    op_lease_t *l=&c->lease[i]; char cur[40];
    if (!target || (c->blocked&bit)) { release_one(h,i); return; }
    if (!(c->armed&bit)) return;
    if (!current(h,i,cur)) { c->blocked|=bit; c->result="unreadable"; return; }
    if (c->held&bit) {
        if (l->pending<0) { release_one(h,i); return; }
        if (strcmp(cur,l->requested)) {
            if (l->pending>0 && (!strcmp(cur,l->before) || !strcmp(cur,l->previous)) && --l->pending>0) return;
            c->blocked|=bit; c->result="conflict";
            if (*l->previous && !strcmp(cur,l->previous)) release_one(h,i); else forget(h,i);
            return;
        }
        confirmed(h,i);
        if ((c->blocked&bit) || !strcmp(cur,target)) return;
        if (i!=OP_SLOW_SLOT || !c->automatic || !allowed(i,l->before,target)) { release_one(h,i); return; }
        /* Update in place instead of dropping the old ceiling for a poll. */
        strcpy(l->previous,cur);
    } else {
        if (!allowed(i,cur,target) || (observed_ota(h) && strcmp(c->baseline[i],cur))) {
            c->blocked|=bit; c->result="conflict"; return;
        }
        *l=(op_lease_t){0}; strcpy(l->before,cur);
    }
    strcpy(l->requested,target); l->pending=3;
    if (!remember(h,i)) {
        if (*l->previous) { strcpy(l->requested,l->previous); l->previous[0]=0; l->pending=0; }
        c->blocked|=bit; c->result="journal_error"; release_one(h,i); return;
    }
    if (!online(h) || !current(h,i,cur) || strcmp(cur,*l->previous?l->previous:l->before)) {
        c->blocked|=bit; c->result="conflict";
        if (*l->previous) release_one(h,i); else forget(h,i);
        return;
    }
    if (!send_value(h,i,target)) { c->blocked|=bit; c->result="write_failed"; release_one(h,i); return; }
    if (current(h,i,cur) && !strcmp(cur,target)) confirmed(h,i);
}
/* PJX110 SVOOC: the reference driver computes W*1000/11, then applies
 * the curve and a 1500 mA protocol floor. 50 and 65 use a different 10 V
 * divisor; round down past those discontinuities. Not battery telemetry. */
static int power_step(int ma) {
    if (ma<=1500) return 16;
    if (ma>=9100) return 100;
    int watt=ma*11/1000;
    return watt==50 || watt==65 ? watt-1 : watt;
}
void op_control_apply(cp_hal_t *h,const cp_config_t *cfg,const sensor_snapshot_t *s,const engine_decision_t *d) {
    op_control_t *c=&h->op_control;
    if (!c->armed) return;
    if (!s->valid || s->src!=CHG_SRC_WIRED || s->op.usb_online!=1 || cfg->dry_run || !c->ready || !supported_ota(h)) {
        op_control_release(h); return;
    }
    bool stop=(c->armed&OP_STOP) && d->want_charge_stop;
    bool hard=d->state==ARB_HARD_CUTOFF;
    bool night=cfg->night_enable && engine_is_night_time(d->night_local_min,cfg->night_start_min,cfg->night_end_min);
    bool plc=(c->armed&OP_PLC) && d->want_bypass && !night && !stop && !hard && s->soc>=20 &&
             s->temp_deci_c>=100 && s->temp_deci_c<cfg->hard_cutoff_deci && s->op.mmi==1 &&
             (s->temp_deci_c<d->active_wall_deci_c || (d->state==ARB_TEMP_BYPASS &&
              cfg->bypass_temp_enable && config_temp_bypass_valid(cfg) && (c->armed&OP_STOP)));
    if (stop) step(h,OP_MMI_SLOT,"0");
    bool stopped=(c->held&OP_STOP) && !c->lease[OP_MMI_SLOT].pending;
    /* Without a confirmed stop do not drop a valid ceiling at the hard wall. */
    int target=hard && d->target_ma>1500 ? 1500 : d->target_ma;
    bool slow=(c->armed&OP_SLOW) && s->op.protocol_type==2 && s->op.fast==1 && !plc &&
              (c->automatic ? (target>0 && s->op.vooc_charging==1 && !stopped && (!stop || hard)) :
                              (night && !stop && !hard));
    c->policy_ma=c->automatic && (c->armed&OP_SLOW) && !stopped && (!stop || hard) && !plc ? target : 0;
    if (c->automatic) c->watt=slow?power_step(target):0;
    char limit[40],power[40];
    snprintf(limit,sizeof(limit),"1,%d,0,%d,0",cfg->soc_max,cfg->soc_min);
    snprintf(power,sizeof(power),"%d,%d,1",c->pct,c->watt);
    if (plc && (c->held&OP_SLOW)) {
        release_one(h,OP_SLOW_SLOT);
        if (c->blocked&OP_SLOW) plc=false;
    }
    step(h,OP_PLC_SLOT,plc && !(c->held&OP_SLOW)?"1":NULL);
    step(h,OP_SLOW_SLOT,slow && !(c->held&OP_PLC)?power:NULL);
    step(h,OP_SOC_SLOT,(c->armed&OP_SOC) && cfg->soc_limit_enable && cfg->soc_max<100 ? limit:NULL);
    if (!stop) step(h,OP_MMI_SLOT,NULL);
    if (c->automatic) {
        /* An asynchronous store may still be waiting for an older target. */
        int values[3];
        c->watt=(c->held&OP_SLOW) && !(c->blocked&OP_SLOW) &&
            fields(c->lease[OP_SLOW_SLOT].requested,values,3) ? values[1] : 0;
        c->vote_ma=c->watt==0 ? 0 : c->watt*1000/11;
        if (c->watt && c->vote_ma<1500) c->vote_ma=1500;
    }
    if (!c->blocked && c->held) {
        c->result="readback";
        for (int i=0;i<OP_SLOTS;i++) if (c->held&(1u<<i)) {
            if (c->lease[i].pending<0) { c->result="restore_pending"; break; }
            if (c->lease[i].pending>0) c->result="confirming";
        }
    }
    if (c->blocked) {
        c->armed&=~c->blocked;
        if (c->blocked&c->held) c->result="restore_pending";
    }
    publish(h);
}
