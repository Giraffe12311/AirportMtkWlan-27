// Kmod glue reconstructed from 0x3b5d..0x3bc2 and __DATA at 0x5428.
// The embedded identifier differs from the bundle's Info.plist.
#include <mach/kmod.h>
extern "C" {
kmod_start_func_t *_realmain = nullptr;
kmod_stop_func_t *_antimain = nullptr;
int _kext_apple_cc = 6000;

kern_return_t _start(kmod_info_t *info, void *data) {
    return _realmain ? _realmain(info, data) : KERN_SUCCESS;
}
kern_return_t _stop(kmod_info_t *info, void *data) {
    return _antimain ? _antimain(info, data) : KERN_SUCCESS;
}
KMOD_EXPLICIT_DECL(com.nullmoth.RTW89Bridge, "1.0.0", _start, _stop)
const char *OSKextGetCurrentIdentifier() { return kmod_info.name; }
const char *OSKextGetCurrentVersionString() { return kmod_info.version; }
uint32_t OSKextGetCurrentLoadTag() { return kmod_info.id; }
}
