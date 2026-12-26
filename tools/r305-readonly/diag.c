// SPDX-License-Identifier: GPL-3.0-or-later
// Radio 305 PPSA01547 metadata-only diagnostic, experimental.
// No game memory reads or writes, hooks, pointer dereferences, watchdog or network.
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
#define LOG "/data/radio305/readonly-diagnostic.log"
#define CHECKS 24u
#define MAX_OFFSET UINT64_C(0x40000000)
#define USER_LIMIT UINT64_C(0x0000800000000000)
#define MAX_MAPS 8192u
#define R 1u
#define W 2u
#define X 4u

typedef struct { uint64_t at, target; } Check;
typedef struct { const char *name; unsigned prot; uint64_t offset; bool found; } Key;
typedef struct {
    Check checks[CHECKS];
    size_t count;
    Key keys[8];
    uint64_t end;
    bool end_found;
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
    Map m[]={{0x400000,0x402000,0,X,true},{0x402000,0x403000,0x2000,R|W,true}};
    uint64_t base;
    assert(find_base(m,2,t.end,&base) && base==0x400000);
    assert(mapped(m,2,base,t.checks[0].at,8,R));
    assert(mapped(m,2,base,t.checks[0].target,1,X));
    assert(!mapped(m,2,base,0x100,8,R));
    assert(!mapped(m,2,base,0x1fff,8,R));
    assert(!mapped(m,2,base,UINT64_MAX,8,R));
    assert(!mapped(m,2,base,0x2fff,8,R));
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
    assert(remove("diag-host-input.tmp") == 0);
    if (argc == 2) {
        f = fopen(argv[1], "r"); assert(f && parse_table(f, &t)); fclose(f);
        puts("PASS: supplied signature table parses");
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

static int run(void) {
    if (!log_line("BEGIN metadata-only diagnostic v2; time=%lld; own PID=%d; no game-memory access",
                  (long long)time(NULL),(int)getpid())) return 1;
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
    free(maps);
    if (!log_line("SUMMARY map coverage only: %zu/%zu fingerprint locations, %zu/%zu code targets, %zu/8 keys, bss-end %s",
                  slots,t.count,targets,t.count,keys,tail?"mapped writable":"not confirmed")) return 5;
    if (!log_line("END. No live pointers read; no game writes; NOT a runtime fingerprint pass; no hook installed.")) return 5;
    return (slots==t.count && targets==t.count && keys==8 && tail)?0:6;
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
