// JC1060 V3 only. Compiled once into the pinned Hosted transport.
// RX publishes the INIT version. Only the synchronous version RPC can
// authorize Wi-Fi commands. A conflicting second INIT closes the session.
#include <stdint.h>

enum {
    JC_C6_232 = 0x020302,
    JC_C6_2123 = 0x020c03,
    JC_C6_UNVERSIONED = 1,
    JC_C6_CONFIRMED = 0x1000000,
    JC_C6_CONFLICT = 0x2000000
};
static unsigned jc_c6_peer;

int jc_v3_c6_select(unsigned major, unsigned minor, unsigned patch);
int jc_v3_c6_permit(unsigned request, int extended);

static int jc_c6_announce(uint32_t version)
{
    unsigned next = version ? version : JC_C6_UNVERSIONED;
    if (version && version != JC_C6_232 && version != JC_C6_2123)
        next = JC_C6_CONFLICT;
    unsigned prior = 0;
    if (__atomic_compare_exchange_n(&jc_c6_peer, &prior, next, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return next != JC_C6_CONFLICT;
    if (prior != JC_C6_CONFLICT &&
        ((prior & ~JC_C6_CONFIRMED) == next ||
         (!version && (prior & JC_C6_CONFIRMED)))) return 1;
    __atomic_store_n(&jc_c6_peer, JC_C6_CONFLICT, __ATOMIC_RELEASE);
    return 0;
}

int jc_v3_c6_select(unsigned major, unsigned minor, unsigned patch)
{
    unsigned peer = __atomic_load_n(&jc_c6_peer, __ATOMIC_ACQUIRE);
    if (major == 2 && ((minor == 3 && patch == 2) || (minor == 12 && patch == 3))) {
        const unsigned ver = (major << 16) | (minor << 8) | patch;
        if ((peer == ver || peer == JC_C6_UNVERSIONED) &&
            __atomic_compare_exchange_n(&jc_c6_peer, &peer, ver | JC_C6_CONFIRMED, 0,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            return ver == JC_C6_232 ? 1 : 2;
    }
    __atomic_store_n(&jc_c6_peer, JC_C6_CONFLICT, __ATOMIC_RELEASE);
    return 0;
}

int jc_v3_c6_permit(unsigned request, int extended)
{
    const unsigned peer = __atomic_load_n(&jc_c6_peer, __ATOMIC_ACQUIRE);
    if (!peer || peer == JC_C6_CONFLICT) return 0;
    // GetCoprocessorFwVersion (350) also serves a newer chip-info API
    // whose response needs fields absent from 2.3.2.
    if (request == 350 && !extended) return 1;
    if (request <= 256 || request >= 397 || request == 266 ||
        (request >= 272 && request <= 274) || request == 295 || request == 296) return 0;
    if (peer == (JC_C6_2123 | JC_C6_CONFIRMED)) return 1;
    if (extended || peer != (JC_C6_232 | JC_C6_CONFIRMED)) return 0;
    // Intersection of the 2.3.2 RPC schema (ddf88781) and the actual
    // 2.12.3 client calls. 261..269 are newer despite their low IDs.
    return (request >= 257 && request <= 260) ||
           (request >= 270 && request <= 271) ||
           (request >= 275 && request <= 294) ||
           (request >= 297 && request <= 304) ||
           (request >= 311 && request <= 313) ||
           (request >= 325 && request <= 326) ||
           (request >= 334 && request <= 335) ||
           (request >= 338 && request <= 339) ||
           (request >= 341 && request <= 352) ||
           (request >= 354 && request <= 360);
}
