/* Headless diagnostic only. Never installs or deploys anything. */
#include "leaf_adapter.h"
#include <assert.h>
#include <errno.h>
#include <string.h>
#include <psp2/kernel/processmgr.h>
static_assert(sizeof(void *)==4, "Vita fixture requires Native32");
int main(void) {
    const char *path="ux0:data/mhgu_recomp_probe_report.json";
    FILE *out=fopen(path,"wb");
    int rc=1;
    if (!out) {
        fprintf(stderr,"recomp-probe: fopen %s: %s\n",path,strerror(errno));
    } else {
        rc=run_suite(out,"VitaNative32");
        if (fflush(out)!=0 || ferror(out)) {
            fprintf(stderr,"recomp-probe: report write/flush failed: %s\n",strerror(errno)); rc=1;
        }
        if (fclose(out)!=0) {
            fprintf(stderr,"recomp-probe: report close failed: %s\n",strerror(errno)); rc=1;
        }
    }
    fprintf(stderr,"recomp-probe: %s, exit=%d\n",path,rc);
    sceKernelExitProcess(rc);
    return rc;
}
