#include "memutil.h"

bool read_tolerant(u64 addr, u8* buf, u64 n, u8* pageOk) {
    const u64 pages = (n + MU_PAGE - 1) / MU_PAGE;
    if (plat::proc_read(addr, buf, n)) {
        for (u64 i = 0; i < pages; i++) pageOk[i] = 1;
        return true;
    }
    bool any = false;
    for (u64 i = 0; i < pages; i++) {
        const u64 off = i * MU_PAGE;
        const u64 m = min_u64(MU_PAGE, n - off);
        if (plat::proc_read(addr + off, buf + off, m)) {
            pageOk[i] = 1;
            any = true;
        } else {
            pageOk[i] = 0;
            mem_zero(buf + off, m);
        }
    }
    return any;
}
