/* Optional local kernel type metadata. Only accept a named, unambiguous
 * three-value enum. Never guess a number from a current measurement. */
#include "hal.h"
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdio.h>

static uint32_t u32(const unsigned char *p) {
    return p[0] | (uint32_t)p[1]<<8 | (uint32_t)p[2]<<16 | (uint32_t)p[3]<<24;
}
static const char *btname(const unsigned char *str, unsigned len, unsigned base, unsigned id) {
    if (id < base || id-base >= len) return "";
    const char *s = (const char *)str + (id-base);
    return memchr(s, 0, len-(id-base)) ? s : "";
}
static bool read_all(int fd, unsigned char *b, size_t len) {
    while (len) {
        ssize_t n = read(fd, b, len);
        if (n <= 0) return false;
        b += n; len -= (size_t)n;
    }
    return true;
}
/* Walk BTF records, not arbitrary byte matches. Split modules may reference
 * base strings; an unresolved name simply cannot qualify a candidate. */
static int scan(int fd, unsigned base, unsigned *size_out, int *off, int *on, int *denied) {
    unsigned char head[24];
    if (!read_all(fd,head,sizeof(head)) || u32(head)!=0x1eb9f || u32(head+4)!=24 || u32(head+8)!=0) return 0;
    unsigned types=u32(head+12), len=u32(head+20);
    if (!types || types%4 || u32(head+16)!=types || types>24*1024*1024 || !len || len>12*1024*1024) return 0;
    unsigned char *buf=malloc(types+len);
    if (!buf) return 0;
    int found=0;
    if (!read_all(fd,buf,types+len)) goto done;
    const unsigned char *str=buf+types;
    if (str[len-1]) goto done;
    static const unsigned unit[]={0,0,0,0,12,12,8,0,0,0,0,0,0,8,0,12,0,0,0,12};
    for (unsigned pos=0; pos<types;) {
        const unsigned char *p=buf+pos;
        if (types-pos<12) { found=0; goto done; }
        unsigned info=u32(p+4), kind=(info>>24)&31, n=info&65535;
        if (!kind || kind>=sizeof(unit)/sizeof(*unit)) { found=0; goto done; }
        unsigned size=12+unit[kind]*n+(kind==1 || kind==14 || kind==17 ? 4 : kind==3 ? 12 : 0);
        if (size>types-pos) { found=0; goto done; }
        pos+=size;
        if (kind!=6 || strcmp(btname(str,len,base,u32(p)),"plc_enable_status")) continue;
        int a=-1,b=-1,c=-1;
        if (n!=3 || u32(p+8)!=4 || found) { found=-1; goto done; }
        for (unsigned j=12;j<size;j+=8) {
            const char *key=btname(str,len,base,u32(p+j));
            unsigned val=u32(p+j+4);
            if (val>999) continue;
            if (!strcmp(key,"PLC_STATUS_DISABLE")) a=(int)val;
            if (!strcmp(key,"PLC_STATUS_ENABLE")) b=(int)val;
            if (!strcmp(key,"PLC_STATUS_NOT_ALLOW")) c=(int)val;
        }
        if (a<0 || b<0 || c<0 || a==b || a==c || b==c) { found=-1; goto done; }
        *off=a; *on=b; *denied=c; found=1;
    }
    *size_out=len;
done:
    free(buf); return found;
}
void op_plc_enum(cp_hal_t *h) {
    op_control_t *c=&h->op_control;
    c->plc_off=c->plc_on=-1;
    const char *names[]={"vmlinux","oplus_chg","oplus_chg_v2","oplus_charger","oplus_chg_plc"};
    unsigned base=0;
    int off=-1,on=-1,denied=-1;
    for (unsigned i=0;i<sizeof(names)/sizeof(*names);i++) {
        char path[CP_MAX_PATH+64];
        snprintf(path,sizeof(path),"%s/sys/kernel/btf/%s",h->sysfs_root,names[i]);
        int fd=open(path,O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK);
        if (fd<0) { if (!i) return; continue; }
        int a=-1,b=-1,d=-1; unsigned len=0;
        int rc=scan(fd,base,&len,&a,&b,&d); close(fd);
        if (!len || rc<0) return;
        if (!i) base=len;
        if (!rc) continue;
        if (off!=-1 && (a!=off || b!=on || d!=denied)) return;
        off=a; on=b; denied=d;
    }
    c->plc_off=off; c->plc_on=on;
}
