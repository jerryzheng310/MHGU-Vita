/* Synthetic fixtures/checks only: no original game body in this source. */
#include "leaf_adapter.h"
#include <string.h>
static void put32(uint8_t *p, uint32_t v) {
    for (unsigned i=0; i<4; ++i) p[i]=(uint8_t)(v>>(8*i));
}
static void init(Cpu *c, Memory *m, uint32_t buf, uint32_t n, uint32_t apsr) {
    memset(m, 0, sizeof(*m)); memset(m->bytes, 0xa5, WINDOW_SIZE); m->registered=1;
    for (unsigned i=0; i<15; ++i) c->r[i]=0x91000000u+0x010101u*i;
    c->r[0]=WINDOW_BASE+0x100; c->r[13]=WINDOW_BASE+0xe00; c->r[14]=0x03000000;
    c->apsr=apsr; put32(m->bytes+0x104,n); put32(m->bytes+0x108,buf);
}
static void regs(FILE *out, const Cpu *c) {
    fputc('[',out);
    for (unsigned i=0;i<15;++i) fprintf(out,"%s%lu",i?",":"",(unsigned long)c->r[i]);
    fputc(']',out);
}
static void memory(FILE *out,const uint8_t *p) {
    fputc('"',out);
    for (size_t i=0;i<WINDOW_SIZE;++i) fprintf(out,"%02x",p[i]);
    fputc('"',out);
}
static const char *kind(ReturnKind k) {
    return k==NormalReturn?"NormalReturn":k==MemoryFault?"MemoryFault":"UnsupportedThumb";
}
int run_suite(FILE *out, const char *platform) {
    static const uint32_t bufs[]={WINDOW_BASE+0x400,WINDOW_BASE+0xffc,WINDOW_BASE+0x500};
    static const uint32_t ns[]={1,4,32}, apsrs[]={0,0xf80f0000,0xa0050000};
    /* Static storage avoids a large Vita stack and setjmp indeterminate locals. */
    static Memory m;
    static Cpu c, before, expected;
    static uint8_t input[WINDOW_SIZE], want[WINDOW_SIZE];
    int pass=1;
    fprintf(out,"{\"platform\":\"%s\",\"pointer_bits\":%u,\"cases\":[",platform,(unsigned)(8*sizeof(void*)));
    for (unsigned v=0;v<9;++v) {
        unsigned b=v/3, a=v%3;
        init(&c,&m,bufs[b],ns[b],apsrs[a]); before=c; expected=c;
        memcpy(input,m.bytes,WINDOW_SIZE); memcpy(want,m.bytes,WINDOW_SIZE);
        memcpy(expected.r,oracle_r[v],sizeof(expected.r)); expected.apsr=oracle_apsr[v];
        memcpy(want,oracle_memory[v],WINDOW_SIZE);
        Result r=execute_leaf(&c,&m);
        int ok=memcmp(c.r,expected.r,sizeof(c.r))==0 && c.apsr==expected.apsr &&
            memcmp(m.bytes,want,WINDOW_SIZE)==0 && !m.fault && m.write_count==1 &&
            m.writes[0].addr==oracle_write_addr[v] && m.writes[0].size==1 && m.writes[0].value==0 &&
            r.kind==NormalReturn && r.target==oracle_target[v] && r.t==oracle_t[v];
        pass &= ok;
        fprintf(out,"%s{\"id\":%u,\"input_r\":",v?",":"",v); regs(out,&before);
        fprintf(out,",\"input_apsr\":%lu,\"input_memory\":",(unsigned long)before.apsr); memory(out,input);
        fprintf(out,",\"r\":"); regs(out,&c);
        fprintf(out,",\"apsr\":%lu,\"memory\":",(unsigned long)c.apsr); memory(out,m.bytes);
        fprintf(out,",\"return\":{\"kind\":\"%s\",\"target\":%lu,\"t\":%lu},\"fault\":%d,\"writes\":[",
            kind(r.kind),(unsigned long)r.target,(unsigned long)r.t,m.fault);
        for (size_t i=0;i<m.write_count;++i) fprintf(out,"%s{\"addr\":%lu,\"size\":%lu,\"value\":%lu}",
            i?",":"",(unsigned long)m.writes[i].addr,(unsigned long)m.writes[i].size,(unsigned long)m.writes[i].value);
        fprintf(out,"],\"fixture_pass\":%s}",ok?"true":"false");
    }
    fputs("],\"negative\":[",out);
    const char *names[]={"unregistered","read_lower_guard","read_upper_guard","read_cross_boundary",
        "write_lower_guard","write_upper_guard","write_u32_wrap","odd_lr_unsupported_thumb"};
    for (unsigned v=0;v<8;++v) {
        init(&c,&m,bufs[0],ns[0],0);
        if(v==0) m.registered=0;
        if(v==1) c.r[0]=WINDOW_BASE-8;
        if(v==2) c.r[0]=WINDOW_BASE+WINDOW_SIZE;
        if(v==3) c.r[0]=WINDOW_BASE+WINDOW_SIZE-6;
        if(v>=4 && v<=6) { put32(m.bytes+0x104,1); put32(m.bytes+0x108,
            v==4?WINDOW_BASE-1:v==5?WINDOW_BASE+WINDOW_SIZE:UINT32_MAX); }
        if(v==7) c.r[14] |= 1u;
        before=c; memcpy(input,m.bytes,WINDOW_SIZE);
        Result r=execute_leaf(&c,&m);
        int ok=r.kind==(v==7?UnsupportedThumb:MemoryFault) && m.write_count==0 &&
            memcmp(input,m.bytes,WINDOW_SIZE)==0 && (v!=7 || memcmp(&before,&c,sizeof(c))==0);
        pass &= ok;
        fprintf(out,"%s{\"name\":\"%s\",\"kind\":\"%s\",\"writes\":%lu,\"memory_unchanged\":%s,\"pass\":%s}",
            v?",":"",names[v],kind(r.kind),(unsigned long)m.write_count,
            memcmp(input,m.bytes,WINDOW_SIZE)==0?"true":"false",ok?"true":"false");
    }
    fprintf(out,"],\"suite_pass\":%s}\n",pass?"true":"false");
    return pass && !ferror(out) ? 0 : 1;
}
