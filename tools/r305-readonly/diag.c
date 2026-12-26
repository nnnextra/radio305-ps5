// SPDX-License-Identifier: GPL-3.0-or-later
// Radio 305 PPSA01547 metadata-only diagnostic, experimental.
// Default: no game-memory access. DIAG_LIVE_CHECKS: bounded SDK debugger reads only.
// DIAG_RADIO_STATE: the same live checks, then a bounded read-only snapshot of the radio state.
// Nor does any mode install hooks, write game memory, start a watchdog or contact the network.
// The PS5 SDK's normal loader runtime still initializes its own privileges.
#include <errno.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TITLE "PPSA01547"
#define TABLE "/data/radio305/gta6-sigs.txt"
#if defined(DIAG_LIVE_CHECKS)
#define LOG "/data/radio305/live-fingerprint.log"
#define DIAG_LIVE 1
#elif defined(DIAG_RADIO_STATE)
#define LOG "/data/radio305/radio-state.log"
#define DIAG_LIVE 1
#else
#define LOG "/data/radio305/readonly-diagnostic.log"
#endif
#define CHECKS 24u
#define MAX_OFFSET UINT64_C(0x40000000)
#define USER_LIMIT UINT64_C(0x0000800000000000)
#define MAX_MAPS 8192u
#define R 1u
#define W 2u
#define X 4u

typedef struct { uint64_t at, target; } Check;
typedef struct { const char *name; unsigned prot; uint64_t offset; bool found; } Key;
#define MAX_VALS 128u
typedef struct { char name[48]; uint64_t value; } Val;
typedef struct {
    Check checks[CHECKS];
    size_t count;
    Key keys[8];
    uint64_t end;
    bool end_found;
    Val vals[MAX_VALS];
    size_t nvals;
} Table;

static void table_init(Table *t) {
    memset(t, 0, sizeof *t);
    const Key keys[] = {
        {"radio_mgr", R, 0, false},
        {"audio_engine", R, 0, false},
        {"mixer", R, 0, false},
        {"wave_player_vtable", R, 0, false},
        {"wave_player_generate", X, 0, false},
        {"import.sceKernelMprotect", R, 0, false},
        {"import.__error", R, 0, false},
        {"script_events", R, 0, false},
    };
    memcpy(t->keys, keys, sizeof keys);
}

static bool hex_offset(const char *s, uint64_t *v) {
    if (s[0] != '0' || s[1] != 'x' || !s[2]) return false;
    uint64_t n = 0;
    for (s += 2; *s; ++s) {
        unsigned d = 16;
        if (*s >= '0' && *s <= '9') d = (unsigned)(*s - '0');
        else if (*s >= 'a' && *s <= 'f') d = 10u + (unsigned)(*s - 'a');
        else if (*s >= 'A' && *s <= 'F') d = 10u + (unsigned)(*s - 'A');
        if (d > 15 || n > (MAX_OFFSET - d) / 16) return false;
        n = n * 16 + d;
    }
    if (!n || n >= MAX_OFFSET) return false;
    *v = n;
    return true;
}

static bool parse_table(FILE *f, Table *t) {
    char line[256];
    size_t lines = 0;
    table_init(t);
    while (fgets(line, sizeof line, f)) {
        if (++lines > 256 || (!strchr(line, '\n') && !feof(f))) return false;
        line[strcspn(line, "\r\n")] = 0;
        if (!*line || *line == '#') continue;
        char *eq = strchr(line, '=');
        if (!eq || eq == line || strchr(eq+1, '=')) return false;
        *eq++ = 0;
        uint64_t value;
        if (!hex_offset(eq, &value)) return false;
        if (!strncmp(line, "check.", 6)) {
            uint64_t at;
            if (t->count >= CHECKS || !hex_offset(line+6, &at) || (at & 7))
                return false;
            for (size_t i = 0; i < t->count; ++i)
                if (t->checks[i].at == at) return false;
            t->checks[t->count++] = (Check){at, value};
        } else if (!strcmp(line, "image.bss_end")) {
            if (t->end_found) return false;
            t->end = value;
            t->end_found = true;
        } else {
            for (size_t i = 0; i < sizeof t->keys / sizeof t->keys[0]; ++i) {
                if (strcmp(line, t->keys[i].name)) continue;
                if (t->keys[i].found) return false;
                t->keys[i].offset = value;
                t->keys[i].found = true;
            }
            if (t->nvals >= MAX_VALS || strlen(line) >= sizeof t->vals[0].name) return false;
            for (size_t i = 0; i < t->nvals; ++i)
                if (!strcmp(t->vals[i].name, line)) return false;
            strcpy(t->vals[t->nvals].name, line);
            t->vals[t->nvals].value = value;
            t->nvals++;
        }
    }
    if (ferror(f) || t->count != CHECKS || !t->end_found) return false;
    for (size_t i = 0; i < t->count; ++i)
        if (t->checks[i].at > t->end || t->end - t->checks[i].at < 8 ||
            t->checks[i].target >= t->end) return false;
    for (size_t i = 0; i < sizeof t->keys / sizeof t->keys[0]; ++i)
        if (!t->keys[i].found || t->keys[i].offset >= t->end ||
            (t->keys[i].prot != X && t->end - t->keys[i].offset < 8)) return false;
    return true;
}

#if defined(DIAG_HOST_TEST) || defined(DIAG_RADIO_STATE)
static bool val_get(const Table *t, const char *name, uint64_t *out) {
    for (size_t i = 0; i < t->nvals; ++i)
        if (!strcmp(t->vals[i].name, name)) {
            *out = t->vals[i].value;
            return true;
        }
    return false;
}
#endif

typedef struct {
    uint64_t lo, hi, fileoff;
    unsigned prot;
    bool eboot;
} Map;

static bool valid_map(const Map *m) {
    return m->lo < m->hi && m->hi <= USER_LIMIT;
}

static bool find_base(const Map *maps, size_t n, uint64_t image_end, uint64_t *base) {
    size_t candidates = 0;
    *base = 0;
    for (size_t i = 0; i < n; i++) {
        const Map *m = &maps[i];
        if (!valid_map(m)) return false;
        if (m->eboot && !m->fileoff && (m->prot & X)) {
            ++candidates;
            *base = m->lo;
        }
    }
    return candidates == 1 && *base && image_end < USER_LIMIT - *base;
}

static bool mapped(const Map *maps, size_t n, uint64_t base, uint64_t rel,
                   uint64_t bytes, unsigned needed) {
    if (base >= USER_LIMIT || rel >= USER_LIMIT - base ||
        !bytes || bytes > USER_LIMIT - (base + rel)) return false;
    uint64_t addr = base + rel, stop = addr + bytes;
    // No pointer access: only compare numeric ranges from the OS map.
    for (size_t i = 0; i < n; i++)
        if (valid_map(&maps[i]) && addr >= maps[i].lo && stop <= maps[i].hi &&
            (maps[i].prot & needed) == needed) return true;
    return false;
}

// Absolute-address variant for pointers read from the game: the whole range must
// sit inside one readable map and one 4 KiB page, so every debugger read stays small.
#if defined(DIAG_HOST_TEST) || defined(DIAG_RADIO_STATE)
static bool mapped_abs(const Map *maps,size_t n,uint64_t addr,uint64_t bytes,unsigned needed) {
    if (!bytes || bytes > 4096 || addr >= USER_LIMIT || bytes > USER_LIMIT - addr) return false;
    if ((addr >> 12) != ((addr + bytes - 1) >> 12)) return false;
    uint64_t stop = addr + bytes;
    for (size_t i = 0; i < n; i++)
        if (valid_map(&maps[i]) && addr >= maps[i].lo && stop <= maps[i].hi &&
            (maps[i].prot & needed) == needed) return true;
    return false;
}
#endif

// Layout from the user's newer PPSA01547 ELF program headers, rounded where
// the loader maps whole 16 KiB pages. Only metadata, not game code or data.
#define TEXT_END UINT64_C(0x8ecc000)
#define RODATA_END UINT64_C(0x9e28000)
#define RELRO_END UINT64_C(0xa34c000)
#define EXPECTED_BSS_END UINT64_C(0xe6e1da8)
#define ENTRY_OFFSET UINT64_C(0x421af60)

static int map_order(const void *a, const void *b) {
    const Map *x=a,*y=b;
    return (x->lo>y->lo)-(x->lo<y->lo);
}

// A range may be split into adjacent maps. Accept complete coverage only;
// no holes, no relocation guesses, and no access to the memory itself.
static bool mapped_span(const Map *maps,size_t n,uint64_t base,uint64_t from,
                        uint64_t to,unsigned need,unsigned forbid) {
    if (!base || base>=USER_LIMIT || to<=from || to>USER_LIMIT-base) return false;
    uint64_t cursor=base+from,stop=base+to;
    for (size_t i=0;i<n;i++) {
        const Map *m=&maps[i];
        if (!valid_map(m)) return false;
        if (m->hi<=cursor) continue;
        if (m->lo>cursor) return false; // sorted list: gap, fail closed
        if ((m->prot&need)!=need || (m->prot&forbid)) continue;
        cursor=m->hi;
        if (cursor>=stop) return true;
    }
    return false;
}

typedef struct {size_t text,rodata,relro,data,complete;uint64_t base;} LayoutResult;

// The eboot mapping is unnamed on some PS5 firmware. Use the entire known
// ELF segment geometry, not a fixed image base or largest-map guess. The
// result is only a candidate for metadata validation, never a patch address.
static LayoutResult find_layout(Map *maps,size_t n,uint64_t image_end) {
    LayoutResult r={0};
    if (image_end!=EXPECTED_BSS_END || !n || n>MAX_MAPS) return r;
    qsort(maps,n,sizeof *maps,map_order);
    for (size_t i=0;i<n;i++) if (!valid_map(&maps[i])) return r;
    for (size_t i=0;i<n;i++) {
        uint64_t b=maps[i].lo;
        if (!b || (b&0x3fff) || !(maps[i].prot&X) ||
            b>=USER_LIMIT-image_end || (i && maps[i-1].lo==b)) continue;
        if (!mapped_span(maps,n,b,0,TEXT_END,X,W)) continue;
        if (!mapped(maps,n,b,ENTRY_OFFSET,1,X)) continue;
        ++r.text;
        if (!mapped_span(maps,n,b,TEXT_END,RODATA_END,R,X)) continue;
        ++r.rodata;
        if (!mapped_span(maps,n,b,RODATA_END,RELRO_END,R,X)) continue;
        ++r.relro;
        if (!mapped_span(maps,n,b,RELRO_END,image_end,R,X)) continue;
        ++r.data;
        if (!mapped(maps,n,b,image_end-1,1,W)) continue;
        ++r.complete;
        r.base=b;
    }
    if (r.complete!=1) r.base=0;
    return r;
}

#if defined(DIAG_HOST_TEST) || defined(DIAG_LIVE)
#define MAX_READ 64u
#define MAX_BATCHES CHECKS
// Bound the live variant to the exact fingerprint-pair metadata previously
// generated from the user's supplied ELF. This is an accidental-mixup guard,
// not a cryptographic authenticity claim.
#define EXPECTED_PAIR_ID UINT64_C(0x0a33414ac46f3d6e)
typedef struct { size_t first,count,bytes;uint64_t offset; } ReadBatch;
typedef struct { Check checks[CHECKS];ReadBatch batch[MAX_BATCHES];size_t count; } ReadPlan;

static int check_order(const void *a,const void *b) {
    const Check *x=a,*y=b;
    return (x->at>y->at)-(x->at<y->at);
}
static uint64_t pair_id(const ReadPlan *p) {
    uint64_t h=UINT64_C(0xcbf29ce484222325);
    for(size_t i=0;i<CHECKS;i++) {
        uint64_t v[2]={p->checks[i].at,p->checks[i].target};
        for(size_t j=0;j<2;j++)
            for(unsigned b=0;b<8;b++) {
                h^=(v[j]>>(8*b))&0xff;
                h*=UINT64_C(0x100000001b3);
            }
    }
    return h;
}
static bool make_plan(const Table *t,ReadPlan *p) {
    if(t->count!=CHECKS)return false;
    memset(p,0,sizeof *p);
    memcpy(p->checks,t->checks,sizeof p->checks);
    qsort(p->checks,CHECKS,sizeof p->checks[0],check_order);
    for(size_t i=0;i<CHECKS;i++) {
        uint64_t at=p->checks[i].at, target=p->checks[i].target;
        if((at&7) || at>=t->end || t->end-at<8 ||
           target>=t->end || !target || (i && p->checks[i-1].at==at))
            return false;
        ReadBatch *b=p->count?&p->batch[p->count-1]:NULL;
        if(!b || at-b->offset>MAX_READ-8 || (at>>12)!=(b->offset>>12)) {
            if(p->count>=MAX_BATCHES)return false;
            b=&p->batch[p->count++];
            *b=(ReadBatch){i,0,0,at};
        }
        b->count++;
        b->bytes=(size_t)(at-b->offset+8);
    }
    return true;
}
#endif

#ifdef DIAG_HOST_TEST
#include <assert.h>
static FILE *sample(bool duplicate, bool bad_target, unsigned count) {
    FILE *f = fopen("diag-host-input.tmp","w+");
    assert(f);
    fputs("radio_mgr=0x2400\naudio_engine=0x2408\nmixer=0x2410\n"
          "wave_player_vtable=0x2300\nwave_player_generate=0x100\n"
          "import.sceKernelMprotect=0x2500\nimport.__error=0x2508\n"
          "script_events=0x2510\nwave_player.sound_id=0x34\nimage.bss_end=0x3000\n", f);
    for (unsigned i = 0; i < count; ++i)
        fprintf(f, "check.0x%x=0x%x\n", 0x2000 + (duplicate && i == 1 ? 0 : i*8),
                bad_target && i == 1 ? 0x4000 : 0x100 + i*8);
    rewind(f);
    return f;
}
int main(int argc, char **argv) {
    Table t;
    FILE *f = sample(false,false,CHECKS);
    assert(parse_table(f,&t)); fclose(f);
    f=sample(true,false,CHECKS); assert(!parse_table(f,&t)); fclose(f);
    f=sample(false,true,CHECKS); assert(!parse_table(f,&t)); fclose(f);
    f=sample(false,false,CHECKS-1); assert(!parse_table(f,&t)); fclose(f);
    f=sample(false,false,CHECKS+1); assert(!parse_table(f,&t)); fclose(f);
    f=sample(false,false,CHECKS); assert(parse_table(f,&t)); fclose(f);
    uint64_t v=0;
    assert(val_get(&t,"radio_mgr",&v) && v==0x2400);
    assert(val_get(&t,"wave_player.sound_id",&v) && v==0x34);
    assert(!val_get(&t,"no.such.key",&v));
    Map m[]={{0x400000,0x402000,0,X,true},{0x402000,0x403000,0x2000,R|W,true}};
    uint64_t base;
    assert(find_base(m,2,t.end,&base) && base==0x400000);
    assert(mapped(m,2,base,t.checks[0].at,8,R));
    assert(mapped(m,2,base,t.checks[0].target,1,X));
    assert(!mapped(m,2,base,0x100,8,R));
    assert(!mapped(m,2,base,0x1fff,8,R));
    assert(!mapped(m,2,base,UINT64_MAX,8,R));
    assert(!mapped(m,2,base,0x2fff,8,R));
    assert(mapped_abs(m,2,0x402000,8,R));
    assert(mapped_abs(m,2,0x402ff8,8,R|W));
    assert(!mapped_abs(m,2,0x402ff8,16,R|W));
    assert(!mapped_abs(m,2,0x401ff8,16,R));
    assert(!mapped_abs(m,2,0x400000,8,R));
    assert(!mapped_abs(m,2,0x402000,0,R));
    m[1].prot |= X; m[1].fileoff=0;
    assert(!find_base(m,2,t.end,&base));
    m[0].eboot=false; m[1].eboot=false;
    assert(!find_base(m,2,t.end,&base));
    // Model anonymous, split, execute-only text followed by R/RELRO and RW.
    const uint64_t b=UINT64_C(0x100000000), b2=UINT64_C(0x200000000);
    Map layout[]={
        {b,b+TEXT_END/2,0,X,false},
        {b+TEXT_END/2,b+TEXT_END,0,X,false},
        {b+TEXT_END,b+RODATA_END,0,R,false},
        {b+RODATA_END,b+RELRO_END,0,R,false},
        {b+RELRO_END,b+EXPECTED_BSS_END+0x2000,0,R|W,false}
    };
    LayoutResult result=find_layout(layout,5,EXPECTED_BSS_END);
    assert(result.complete==1 && result.base==b);
    assert(!find_layout(layout,5,EXPECTED_BSS_END-1).base);
    layout[1].lo+=0x4000;
    assert(!find_layout(layout,5,EXPECTED_BSS_END).base);
    layout[1].lo-=0x4000;
    layout[2].prot=X;
    assert(!find_layout(layout,5,EXPECTED_BSS_END).base);
    layout[2].prot=R;
    layout[4].prot=R;
    assert(!find_layout(layout,5,EXPECTED_BSS_END).base);
    layout[4].prot=R|W;
    Map double_layout[10];
    memcpy(double_layout,layout,sizeof layout);
    for (size_t i=0;i<5;i++) {
        double_layout[i+5]=layout[i];
        double_layout[i+5].lo+=b2-b;
        double_layout[i+5].hi+=b2-b;
    }
    result=find_layout(double_layout,10,EXPECTED_BSS_END);
    assert(result.complete==2 && !result.base);
    puts("PASS: anonymous split-text layout, wrong version, gap, protections, and duplicate-layout rejection");
    ReadPlan plan;
    assert(make_plan(&t,&plan) && plan.count==3);
    assert(pair_id(&plan)!=EXPECTED_PAIR_ID);
    for(size_t i=0;i<plan.count;i++) assert(plan.batch[i].bytes<=MAX_READ);
    t.checks[1].at=t.checks[0].at;
    assert(!make_plan(&t,&plan));
    f=sample(false,false,CHECKS);assert(parse_table(f,&t));fclose(f);
    t.checks[0].at=0xff8;t.checks[1].at=0x1000;
    assert(make_plan(&t,&plan));
    assert(plan.batch[0].bytes==8 && plan.batch[1].offset==0x1000);
    puts("PASS: sorted bounded batches, duplicate rejection and 4 KiB boundary separation");
    assert(remove("diag-host-input.tmp") == 0);
    if (argc == 2) {
        f = fopen(argv[1], "r"); assert(f && parse_table(f, &t)); fclose(f);
        assert(make_plan(&t,&plan) && pair_id(&plan)==EXPECTED_PAIR_ID);
        assert(plan.count==6);
        printf("PASS: supplied signature table matches pair identity; %zu bounded batches\n",plan.count);
    }
    puts("PASS: table parsing, duplicate/missing/excess checks, range and permission validation, ambiguous/missing base");
    return 0;
}

#else
#include <stddef.h>
#include <sys/types.h>
#include <sys/sysctl.h>
#include <sys/user.h>
#include <sys/stat.h>
#include <unistd.h>
#include <time.h>
#ifdef DIAG_LIVE
#include <ps5/mdbg.h>
#endif
#ifdef DIAG_RADIO_STATE
#include <ps5/kernel.h>
#endif

extern int sceKernelGetAppInfo(int pid, void *info);

#define QUERY_MAX (16u*1024u*1024u)
static FILE *logfile;

static bool log_line(const char *fmt, ...) {
    va_list ap;
    printf("r305diag: ");
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
    fflush(stdout);
    va_start(ap, fmt);
    int r = vfprintf(logfile, fmt, ap);
    va_end(ap);
    if (r < 0 || fputc('\n', logfile) == EOF || fflush(logfile)) return false;
    return fsync(fileno(logfile)) == 0;
}

static unsigned char *query(const int mib[4], const char *label, size_t *sz) {
    *sz = 0;
    if (!log_line("BEGIN %s size",label)) return NULL;
    if (sysctl((int *)mib,4,NULL,sz,NULL,0) || !*sz || *sz > QUERY_MAX) {
        log_line("STOP %s size unavailable/invalid: errno=%d size=%zu",label,errno,*sz);
        return NULL;
    }
    size_t cap = *sz;
    unsigned char *bytes=malloc(cap);
    if (!bytes) { log_line("STOP allocation failed"); return NULL; }
    if (!log_line("BEGIN %s query (%zu bytes)",label,cap)) {free(bytes);return NULL;}
    if (sysctl((int *)mib,4,bytes,sz,NULL,0) || !*sz || *sz > cap) {
        log_line("STOP %s query unavailable: errno=%d size=%zu",label,errno,*sz);
        free(bytes);
        return NULL;
    }
    return bytes;
}

static bool is_title(const unsigned char *info,size_t size) {
    for (size_t i=0;i+sizeof(TITLE)-1<=size;i++)
        if (!memcmp(info+i,TITLE,sizeof(TITLE)-1) &&
            (i+sizeof(TITLE)-1==size || info[i+sizeof(TITLE)-1]==0))
            return true;
    return false;
}

static int find_pid(void) {
    const int mib[]={CTL_KERN,KERN_PROC,KERN_PROC_PROC,0};
    size_t size=0;
    unsigned char *buf=query(mib,"process list",&size);
    if (!buf) return -1;
    int found=-1;
    size_t candidates=0, records=0, matches=0;
    for (size_t off=0;off<size;) {
        int len;
        if (size-off < sizeof len) {found=-1;break;}
        memcpy(&len,buf+off,sizeof len);
        size_t need=offsetof(struct kinfo_proc,ki_comm)+sizeof(((struct kinfo_proc*)0)->ki_comm);
        if (need<offsetof(struct kinfo_proc,ki_pid)+sizeof(pid_t))
            need=offsetof(struct kinfo_proc,ki_pid)+sizeof(pid_t);
        if (len<=0 || (size_t)len<need || (size_t)len>size-off) {
            log_line("STOP process record ABI mismatch (record=%d remaining=%zu)",len,size-off);
            found=-1; break;
        }
        pid_t pid;
        memcpy(&pid,buf+off+offsetof(struct kinfo_proc,ki_pid),sizeof pid);
        const char *name=(const char*)buf+off+offsetof(struct kinfo_proc,ki_comm);
        off+=(size_t)len;
        ++records;
        if (pid<=0 || memcmp(name,"eboot.bin",10)) continue;
        if (++candidates>64) {found=-1;break;}
        unsigned char info[256]={0};
        if (!log_line("BEGIN candidate eboot PID %d title query",(int)pid)) {found=-1;break;}
        int rc=sceKernelGetAppInfo((int)pid,info);
        if (rc) {log_line("app info query failed rc=%#x",(unsigned)rc);continue;}
        if (!is_title(info,sizeof info)) continue;
        ++matches;
        found=(int)pid;
    }
    free(buf);
    if (matches!=1 || found<=0) {
        log_line("STOP expected one " TITLE " candidate, matched %zu (records=%zu)",matches,records);
        return -1;
    }
    if (!log_line("Found " TITLE " PID %d (records=%zu)",found,records)) return -1;
    return found;
}

static bool is_eboot(const char *path,size_t avail) {
    const char *end=memchr(path,0,avail);
    if (!end) return false;
    const char *name=path;
    for (const char *p=path;p<end;p++) if (*p=='/') name=p+1;
    return (size_t)(end-name)==9 && !memcmp(name,"eboot.bin",9);
}

static Map *get_maps(int pid,size_t *count) {
    const int mib[]={CTL_KERN,KERN_PROC,KERN_PROC_VMMAP,pid};
    size_t size=0;
    unsigned char *buf=query(mib,"game VM map",&size);
    if (!buf) return NULL;
    Map *maps=calloc(MAX_MAPS,sizeof *maps);
    if (!maps) {free(buf);return NULL;}
    bool valid=true;
    *count=0;
    const size_t path_off=offsetof(struct kinfo_vmentry,kve_path);
    for (size_t off=0;off<size;) {
        int len;
        if (size-off<sizeof len || *count==MAX_MAPS) {valid=false;break;}
        memcpy(&len,buf+off,sizeof len);
        if (len<=0 || (size_t)len<path_off || (size_t)len>size-off) {
            log_line("STOP VM record ABI mismatch (record=%d remaining=%zu)",len,size-off);
            valid=false;break;
        }
        struct kinfo_vmentry v={0};
        memcpy(&v,buf+off,(size_t)len<sizeof v?(size_t)len:sizeof v);
        Map m={v.kve_start,v.kve_end,v.kve_offset,(unsigned)v.kve_protection,
               is_eboot(v.kve_path,(size_t)len-path_off<sizeof v.kve_path?(size_t)len-path_off:sizeof v.kve_path)};
        if (!valid_map(&m)) {valid=false;break;}
        maps[(*count)++]=m;
        off+=(size_t)len;
    }
    free(buf);
    if (!valid || !*count) {free(maps);log_line("STOP invalid/unavailable VM records");return NULL;}
    return maps;
}

#ifdef DIAG_LIVE
// Deliberately use only the existing SDK debugger copyout wrapper. It
// temporarily changes this diagnostic process's own credentials internally;
// there is no game write, direct kernel-memory helper, fallback, or retry.
static int check_live(int pid,uint64_t base,const Table *t,const Map *maps,size_t n) {
    ReadPlan plan;
    if(!make_plan(t,&plan) || pair_id(&plan)!=EXPECTED_PAIR_ID) {
        log_line("STOP live check: table pair identity does not match this build");
        return 7;
    }
    for(size_t i=0;i<plan.count;i++) {
        const ReadBatch *b=&plan.batch[i];
        if(!mapped(maps,n,base,b->offset,b->bytes,R) ||
           (b->bytes>MAX_READ) ||
           ((base+b->offset)>>12)!=((base+b->offset+b->bytes-1)>>12)) {
            log_line("STOP live check: batch %zu not entirely inside a readable map/page",i+1);
            return 7;
        }
    }
    if(!log_line("LIVE stage: %u pointer checks in at most %zu bounded debugger reads; no fallback or writes",CHECKS,plan.count))return 7;
    size_t passed=0;
    for(size_t i=0;i<plan.count;i++) {
        const ReadBatch *b=&plan.batch[i];
        unsigned char info[256]={0};
        if(!log_line("BEGIN live batch %zu/%zu (PID %d, offset=%#" PRIx64 ", %zu bytes)",i+1,plan.count,pid,b->offset,b->bytes))
            return 7;
        if(sceKernelGetAppInfo(pid,info) || !is_title(info,sizeof info)) {
            log_line("STOP game identity changed/unavailable before debugger read");
            return 7;
        }
        if(!log_line("BEGIN mdbg_copyout batch %zu",i+1))return 7;
        unsigned char bytes[MAX_READ];
        memset(bytes,0xa5,sizeof bytes);
        int rc=mdbg_copyout((pid_t)pid,(intptr_t)(base+b->offset),bytes,b->bytes);
        if(!log_line("RETURN mdbg_copyout batch %zu rc=%d",i+1,rc))return 7;
        if(rc!=0) {
            log_line("STOP debugger read failed, %zu/%u confirmed; no retry/fallback",passed,CHECKS);
            return 8;
        }
        for(size_t k=0;k<b->count;k++) {
            const Check *c=&plan.checks[b->first+k];
            uint64_t got;
            memcpy(&got,bytes+(size_t)(c->at-b->offset),sizeof got);
            uint64_t want=base+c->target;
            if(!log_line("LIVE %s check offset=%#" PRIx64 " got=%#" PRIx64 " expected=%#" PRIx64,
                         got==want?"OK":"MISMATCH",c->at,got,want))return 7;
            if(got!=want) {
                log_line("STOP fingerprint mismatch, %zu/%u confirmed; no more reads",passed,CHECKS);
                return 9;
            }
            passed++;
        }
    }
    if(!log_line("SUMMARY live fingerprint: %zu/%u matched; no game writes or hook installed",passed,CHECKS))return 7;
    return passed==CHECKS?0:9;
}

#ifdef DIAG_RADIO_STATE
#define STATE_MAX_CHUNK 256u
#define STATE_MAX_READS 1600u
#define STATE_MAX_STATIONS 512u
#define STATE_HASH UINT32_C(0xfd094486)

typedef struct {
    int pid;
    const Map *maps;
    size_t nmaps;
    unsigned reads;
} StateCtx;

static bool state_identity(int pid) {
    unsigned char info[256] = {0};
    return !sceKernelGetAppInfo(pid, info) && is_title(info, sizeof info);
}

static bool state_read_raw(StateCtx *c, uint64_t addr, void *out, size_t len, const char *what) {
    if (!len || len > STATE_MAX_CHUNK || c->reads >= STATE_MAX_READS) {
        log_line("STOP state %s: read budget or chunk size exceeded", what);
        return false;
    }
    if (!mapped_abs(c->maps, c->nmaps, addr, len, R)) {
        log_line("STOP state %s: %#" PRIx64 " + %zu not readable in one mapped page", what, addr, len);
        return false;
    }
    if (!state_identity(c->pid)) {
        log_line("STOP state %s: game identity changed/unavailable", what);
        return false;
    }
    memset(out, 0xa5, len);
    ++c->reads;
    int rc = mdbg_copyout((pid_t)c->pid, (intptr_t)addr, out, len);
    if (rc != 0) {
        log_line("STOP state %s: debugger read failed at %#" PRIx64 " (%zu bytes) rc=%d; no retry/fallback",
                 what, addr, len, rc);
        return false;
    }
    return true;
}

// Splits a pointer range into page-bounded chunks (each <= STATE_MAX_CHUNK) and
// validates every chunk against the VM map before any debugger call.
static bool state_read(StateCtx *c, uint64_t addr, void *out, size_t len, const char *what) {
    unsigned char *d = (unsigned char *)out;
    for (size_t off = 0; off < len;) {
        size_t chunk = len - off;
        if (chunk > STATE_MAX_CHUNK) chunk = STATE_MAX_CHUNK;
        size_t page = 4096u - (size_t)((addr + off) & 4095u);
        if (chunk > page) chunk = page;
        if (!state_read_raw(c, addr + off, d + off, chunk, what)) return false;
        off += chunk;
    }
    return true;
}

// 4-byte alignment is enough: live PPSA01547 asset pointers end in 0xc (e.g. 0x100e14ca5c).
static bool state_ptr_ok(uint64_t p) { return p && p < USER_LIMIT && !(p & 3); }

static bool state_key(const Table *t, const char *name, uint64_t *out) {
    return val_get(t, name, out) && *out < t->end;
}

static int check_state(int pid, uint64_t base, const Table *t, const Map *maps, size_t n) {
    StateCtx c = {pid, maps, n, 0};
    uint64_t oMgr = 0, oCount = 0, oList = 0, oWheel = 0, oCb = 0, oAsset = 0, oTuned = 0, oCbv = 0;
    uint64_t oTc = 0, oTb = 0, oTp = 0, oTs = 0;
#define STATE_KEY(var, name)                                                                        \
    do {                                                                                            \
        if (!state_key(t, name, &(var))) {                                                          \
            log_line("STOP state: signature value '%s' missing or out of range in table", name);   \
            return 10;                                                                              \
        }                                                                                           \
    } while (0)
    STATE_KEY(oMgr, "radio_mgr");
    STATE_KEY(oCount, "radio_mgr.count");
    STATE_KEY(oList, "radio_mgr.list");
    STATE_KEY(oWheel, "radio_mgr.wheel");
    STATE_KEY(oCb, "radio_mgr.callbacks");
    STATE_KEY(oAsset, "station.asset");
    STATE_KEY(oTuned, "radio_mgr.tuned");
    STATE_KEY(oCbv, "callback_vtable");
    STATE_KEY(oTc, "text_store.count");
    STATE_KEY(oTb, "text_store.bitmap");
    STATE_KEY(oTp, "text_store.pool");
    STATE_KEY(oTs, "text_store.stride");
#undef STATE_KEY
    if (!log_line("STATE stage: bounded read-only radio-state snapshot; no writes, hooks or retries")) return 7;

    uint64_t mgr = 0;
    if (!state_read(&c, base + oMgr, &mgr, 8, "radio_mgr")) return 8;
    if (!log_line("STATE radio_mgr pointer=%#" PRIx64 " (table offset=%#" PRIx64 ")", mgr, oMgr)) return 7;
    if (!state_ptr_ok(mgr)) {
        log_line("STOP state: radio_mgr pointer implausible (%#" PRIx64 ")", mgr);
        return 10;
    }

    uint32_t count = 0, wheel = 0, cbcount = 0;
    if (!state_read(&c, mgr + oCount, &count, 4, "radio_mgr.count") ||
        !state_read(&c, mgr + oWheel, &wheel, 4, "radio_mgr.wheel") ||
        !state_read(&c, mgr + oCb + 0x14, &cbcount, 4, "radio_mgr.callbacks.count")) return 8;
    if (!log_line("STATE manager: station count=%u, wheel count=%u, callback count=%u", count, wheel, cbcount)) return 7;

    if (cbcount > 0 && cbcount <= 16) {
        uint64_t arr = 0;
        if (!state_read(&c, mgr + oCb + 0x18, &arr, 8, "radio_mgr.callbacks.entries")) return 8;
        if (!log_line("STATE callbacks: entries=%#" PRIx64, arr)) return 7;
        if (state_ptr_ok(arr)) {
            const unsigned k = cbcount < 4 ? cbcount : 4;
            for (unsigned i = 0; i < k; ++i) {
                uint64_t ent = 0, vt = 0;
                if (!state_read(&c, arr + (uint64_t)i * 8, &ent, 8, "callback entry")) return 8;
                if (!state_ptr_ok(ent)) {
                    if (!log_line("STATE callback[%u]: entry=%#" PRIx64 " implausible", i, ent)) return 7;
                    continue;
                }
                if (!state_read(&c, ent, &vt, 8, "callback vtable")) return 8;
                if (!log_line("STATE callback[%u]: entry=%#" PRIx64 " vtable=%#" PRIx64 " %s", i, ent, vt,
                              vt == base + oCbv ? "matches callback_vtable" : "does not match callback_vtable")) return 7;
            }
        }
    }

    uint64_t tuned = 0;
    if (!state_read(&c, mgr + oTuned, &tuned, 8, "radio_mgr.tuned")) return 8;
    if (!log_line("STATE tuned station pointer=%#" PRIx64, tuned)) return 7;

    if (!count || count > STATE_MAX_STATIONS) {
        log_line("STOP state: station count implausible (%u)", count);
        return 10;
    }
    uint64_t stations[STATE_MAX_STATIONS];
    if (!state_read(&c, mgr + oList, stations, (size_t)count * 8, "station list")) return 8;

    int target = -1;
    uint64_t target_station = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint64_t st = stations[i];
        if (!st) continue;
        if (!state_ptr_ok(st)) {
            if (!log_line("STOP state: station[%u] pointer implausible (%#" PRIx64 ")", i, st)) return 7;
            return 10;
        }
        uint64_t asset = 0;
        if (!state_read(&c, st + oAsset, &asset, 8, "station.asset")) return 8;
        if (!state_ptr_ok(asset)) {
            if (!log_line("STOP state: station[%u] asset pointer implausible (%#" PRIx64 ")", i, asset)) return 7;
            return 10;
        }
        unsigned char ab[0x30];
        if (!state_read(&c, asset, ab, sizeof ab, "station asset")) return 8;
        uint16_t sound = 0;
        if (!state_read(&c, st + 8, &sound, 2, "station sound id")) return 8;
        uint32_t hash = 0, order = 0, effect = 0;
        memcpy(&hash, ab + 8, 4);
        memcpy(&order, ab + 0xC, 4);
        memcpy(&effect, ab + 0x2C, 4);
        const unsigned flags = ab[1];
        if (!log_line("STATE station[%u] %s: hash=%08x sound=%u flags=%#x order=%u effect=%#x%s",
                      i, i < wheel ? "WHEEL" : "     ", hash, (unsigned)sound, flags, order, effect,
                      hash == STATE_HASH ? " TARGET" : "")) return 7;
        if (hash == STATE_HASH && target < 0) {
            target = (int)i;
            target_station = st;
            if (!log_line("STATE TARGET station[%u]: ptr=%#" PRIx64 " asset=%#" PRIx64 " hash=%08x sound_id=%u flags=%#x order=%u effect=%#x",
                          i, st, asset, hash, (unsigned)sound, flags, order, effect)) return 7;
        }
    }

    uint32_t tcount = 0, tstride = 0;
    uint64_t tbitmap = 0, tpool = 0;
    if (!state_read(&c, base + oTc, &tcount, 4, "text_store.count") ||
        !state_read(&c, base + oTb, &tbitmap, 8, "text_store.bitmap") ||
        !state_read(&c, base + oTp, &tpool, 8, "text_store.pool") ||
        !state_read(&c, base + oTs, &tstride, 4, "text_store.stride")) return 8;
    if (!log_line("STATE text store: count=%u bitmap=%#" PRIx64 " pool=%#" PRIx64 " stride=%u plausible=%s",
                  tcount, tbitmap, tpool, tstride,
                  (tcount > 0 && tcount <= 0x3fffffu && tstride > 0 && tstride < 0x1000u) ? "yes" : "no")) return 7;

    // Hook target probe: report the first 32 bytes of station_current_track and whether
    // the first 8 match the no-track hook's expected original prologue.
    uint64_t oTrack = 0;
    if (!val_get(t, "station_current_track", &oTrack) || oTrack >= t->end) {
        if (!log_line("STATE hook target: station_current_track missing/out of range in table")) return 7;
    } else {
        const uint64_t fn = base + oTrack;
        if (!mapped_abs(maps, n, fn, 32, X)) {
            if (!log_line("STATE hook target: station_current_track fn=%#" PRIx64 " not mapped executable", fn)) return 7;
        } else if (!state_identity(pid) || c.reads >= STATE_MAX_READS) {
            if (!log_line("STATE hook target: station_current_track fn=%#" PRIx64 " not read (identity/budget)", fn)) return 7;
        } else {
            static const unsigned char original8[8] = {0x55, 0x48, 0x89, 0xe5, 0x41, 0x56, 0x53, 0x48};
            unsigned char code[32];
            memset(code, 0xa5, sizeof code);
            ++c.reads;
            int rc = mdbg_copyout((pid_t)pid, (intptr_t)fn, code, sizeof code);
            bool moved = false;
            for (size_t i = 0; i < sizeof code; ++i) if (code[i] != 0xa5) { moved = true; break; }
            int prot = -1, setrc = -1, rc2 = -1;
            if (rc == 0 && !moved) {
                // mdbg_copyout returned 0 without copying on this execute-only page.
                // Try making the page readable+writable briefly, then restore.
                prot = kernel_get_vmem_protection(pid, (intptr_t)fn, sizeof code);
                if (prot >= 0) {
                    setrc = kernel_set_vmem_protection(pid, (intptr_t)fn, sizeof code, prot | 1 | 2);
                    if (setrc == 0) {
                        memset(code, 0xa5, sizeof code);
                        rc2 = mdbg_copyout((pid_t)pid, (intptr_t)fn, code, sizeof code);
                        moved = false;
                        for (size_t i = 0; i < sizeof code; ++i) if (code[i] != 0xa5) { moved = true; break; }
                    }
                    kernel_set_vmem_protection(pid, (intptr_t)fn, sizeof code, prot);
                }
            } else {
                moved = (rc == 0 && moved);
            }
            if (rc != 0) {
                if (!log_line("STATE hook target: station_current_track fn=%#" PRIx64 " debugger read failed rc=%d", fn, rc2 >= 0 ? rc2 : rc)) return 7;
            } else {
                char hex[sizeof code * 2 + 1];
                for (size_t i = 0; i < sizeof code; ++i) snprintf(hex + i * 2, 3, "%02x", code[i]);
                if (!log_line("STATE hook target: station_current_track fn=%#" PRIx64 " original8=%s bytes=%s moved=%s prot=%d setrc=%d rc2=%d", fn,
                              !memcmp(code, original8, sizeof original8) ? "yes" : "no", hex, moved ? "yes" : "no",
                              prot, setrc, rc2)) return 7;
            }
        }
    }

    if (target >= 0) {
        if (!log_line("SUMMARY radio state: %u debugger read(s); target found at station[%d]; tuned %s target; no game writes or hooks",
                      c.reads, target, tuned == target_station ? "matches" : "does not match")) return 7;
        return 0;
    }
    if (!log_line("SUMMARY radio state: %u debugger read(s); target hash %08x NOT found in %u stations; no game writes or hooks",
                  c.reads, (unsigned)STATE_HASH, count)) return 7;
    return 11;
}
#endif
#endif

static int run(void) {
#if defined(DIAG_LIVE_CHECKS)
    if (!log_line("BEGIN live-fingerprint diagnostic v1; time=%lld; own PID=%d; SDK debugger reads only, no game writes",
                  (long long)time(NULL),(int)getpid())) return 1;
#elif defined(DIAG_RADIO_STATE)
    if (!log_line("BEGIN radio-state snapshot diagnostic v1; time=%lld; own PID=%d; SDK debugger reads only, no game writes",
                  (long long)time(NULL),(int)getpid())) return 1;
#else
    if (!log_line("BEGIN metadata-only diagnostic v2; time=%lld; own PID=%d; no game-memory access",
                  (long long)time(NULL),(int)getpid())) return 1;
#endif
    FILE *f=fopen(TABLE,"r");
    if (!f) {log_line("STOP signature file unavailable: errno=%d",errno);return 2;}
    Table t;
    bool table_ok=parse_table(f,&t);
    fclose(f);
    if (!table_ok) {log_line("STOP invalid/incomplete signature table");return 2;}
    if (!log_line("Table shape valid: %zu address pairs; image end offset=%#" PRIx64,t.count,t.end)) return 2;
    int pid=find_pid();
    if (pid<=0) return 3;
    size_t n=0;
    Map *maps=get_maps(pid,&n);
    if (!maps) return 4;
    // Check identity did not change during the metadata queries.
    unsigned char info[256]={0};
    if (!log_line("BEGIN recheck PID %d identity",pid) ||
        sceKernelGetAppInfo(pid,info) || !is_title(info,sizeof info)) {
        free(maps);log_line("STOP game identity changed/unavailable");return 4;
    }
    if (!log_line("VM records=%zu",n)) {free(maps);return 4;}
    size_t named=0;
    for (size_t i=0;i<n;i++) if (maps[i].eboot) {
        named++;
        if (named<=32 && !log_line("eboot range %#" PRIx64 "-%#" PRIx64 " prot=%#x fileoff=%#" PRIx64,
                                  maps[i].lo,maps[i].hi,maps[i].prot,maps[i].fileoff)) {
            free(maps);return 4;
        }
    }
    uint64_t named_base=0;
    bool named_unique=find_base(maps,n,t.end,&named_base);
    LayoutResult layout=find_layout(maps,n,t.end);
    if (!log_line("ELF layout candidates: text=%zu read-only=%zu relro=%zu data=%zu complete=%zu (named=%zu)",
                  layout.text,layout.rodata,layout.relro,layout.data,layout.complete,named)) {
        free(maps);return 5;
    }
    if (!layout.base || (named_unique && named_base!=layout.base)) {
        // Log a bounded summary of the largest executable regions for offline
        // comparison, without reading the actual memory or unrelated processes.
        uint64_t max=UINT64_MAX,last_lo=0;
        for (unsigned rank=0;rank<12;rank++) {
            const Map *best=NULL;
            for(size_t i=0;i<n;i++) {
                const Map *m=&maps[i];
                uint64_t len=m->hi-m->lo;
                if (!(m->prot&X) || len>max || (len==max && m->lo<=last_lo)) continue;
                if (!best || len>best->hi-best->lo || (len==best->hi-best->lo && m->lo<best->lo)) best=m;
            }
            if(!best)break;
            max=best->hi-best->lo;last_lo=best->lo;
            if(!log_line("Largest X map #%u: %#" PRIx64 "-%#" PRIx64 " size=%#" PRIx64 " prot=%#x offset=%#" PRIx64,
                         rank+1,best->lo,best->hi,max,best->prot,best->fileoff)) {
                free(maps);return 5;
            }
            if(rank==0) {
                unsigned shown=0;
                for(size_t i=0;i<n && shown<12;i++) {
                    const Map *m=&maps[i];
                    if(m->lo<best->hi)continue;
                    if(m->lo-best->hi>EXPECTED_BSS_END)break;
                    shown++;
                    if(!log_line("Following map: %#" PRIx64 "-%#" PRIx64 " prot=%#x offset=%#" PRIx64,
                                 m->lo,m->hi,m->prot,m->fileoff)) {
                        free(maps);return 5;
                    }
                }
            }
        }
        free(maps);
        log_line("STOP no unique matching image layout or named/layout disagreement; no guessed base");
        return 5;
    }
    uint64_t base=layout.base;
    if (!log_line("Candidate image base=%#" PRIx64 " (unique ELF layout; %s; not live-pointer confirmed)",
                  base,named_unique?"named map agrees":"unnamed executable maps")) {
        free(maps);return 5;
    }
    size_t slots=0,targets=0,keys=0;
    for (size_t i=0;i<t.count;i++) {
        if (mapped(maps,n,base,t.checks[i].at,8,R)) slots++;
        else if (!log_line("MAP miss: fingerprint location offset %#" PRIx64,t.checks[i].at)) {free(maps);return 5;}
        if (mapped(maps,n,base,t.checks[i].target,1,X)) targets++;
        else if (!log_line("MAP miss: expected code target offset %#" PRIx64,t.checks[i].target)) {free(maps);return 5;}
    }
    for (size_t i=0;i<sizeof t.keys/sizeof t.keys[0];i++) {
        Key *k=&t.keys[i];
        bool ok=mapped(maps,n,base,k->offset,k->prot==X?1:8,k->prot);
        keys+=ok;
        if (!log_line("MAP %s %s (offset=%#" PRIx64 ")",ok?"OK":"MISS",k->name,k->offset)) {free(maps);return 5;}
    }
    bool tail=mapped(maps,n,base,t.end-1,1,W);
    if (!log_line("SUMMARY map coverage only: %zu/%zu fingerprint locations, %zu/%zu code targets, %zu/8 keys, bss-end %s",
                  slots,t.count,targets,t.count,keys,tail?"mapped writable":"not confirmed")) {
        free(maps);return 5;
    }
    bool coverage=slots==t.count && targets==t.count && keys==8 && tail;
#ifdef DIAG_LIVE
    if(!coverage) {
        free(maps);log_line("STOP incomplete map coverage, no live reads");return 6;
    }
    int rc=check_live(pid,base,&t,maps,n);
#ifdef DIAG_RADIO_STATE
    if (rc == 0) rc = check_state(pid,base,&t,maps,n);
#endif
    free(maps);
    return rc;
#else
    free(maps);
    if (!log_line("END. No live pointers read; no game writes; NOT a runtime fingerprint pass; no hook installed.")) return 5;
    return coverage?0:6;
#endif
}

int main(void) {
    if (mkdir("/data/radio305",0755) && errno!=EEXIST) return 1;
    logfile=fopen(LOG,"a");
    if (!logfile) return 1;
    int rc=run();
    log_line("EXIT rc=%d; diagnostic will not restart",rc);
    fclose(logfile);
    return rc;
}
#endif
