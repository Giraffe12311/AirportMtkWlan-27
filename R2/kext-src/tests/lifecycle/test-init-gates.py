from pathlib import Path
import ctypes
import os
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'SimpleMtkWlan/hal_mwx/MtkMwx.cpp').read_text()


def section(start, end):
    offset = source.index(start)
    return source[offset:source.index(end, offset)]


code = r'''
#include <errno.h>
#include <stdint.h>
static int gate, resets, downloads, failure, sleep_calls;
int mtk27_gate_level() { return gate; }
#define printf(...) ((void)0)
#define MWX_DEV_LOG(...) ((void)0)
#define MXMARK(...) ((void)0)
#define mwx_boot_mark(...) ((void)0)
#define mwx_write(...) ((void)0)
#define mwx_barrier(...) ((void)0)
#define mwx_read(...) 0
#define mwx_set(...) ((void)0)
#define mwx_poll(...) 0
#define delay(...) ((void)0)
#define MWX_WTBL_RESERVED 1
struct ifnet { int if_flags; };
struct mwx_softc {
    struct { ifnet ic_if; } sc_ic;
    bool sc_suspended, sc_quiescing;
    struct { struct { int wcid; } vif_mn; } sc_vif;
    int sc_force_fw_reload, sc_fw_loaded;
};
int mwx_dma_reset(mwx_softc *, int) {
    return ++resets == 2 && failure == 2 ? ETIMEDOUT : 0;
}
int mwx_load_firmware(mwx_softc *) {
    ++downloads;
    return failure && (failure != 3 || downloads == 1) ? EIO : 0;
}
int mwx_mcu_set_deep_sleep(mwx_softc *, int) { ++sleep_calls; return 0; }
int mt7921_mcu_get_nic_capability(mwx_softc *) { return 0; }
int mt7921_mcu_fw_log_2_host(mwx_softc *, int) { return 0; }
int mt7921_mcu_set_eeprom(mwx_softc *) { return 0; }
void mwx_mac_init(mwx_softc *) {}
'''
code += section('#define MXGATE_RV', 'static IORegistryEntry *')
code += section('int\nmt7921_mcu_init(struct mwx_softc *sc)', '\nstatic inline uint32_t')
code += section('int\nmwx_init_hardware(struct mwx_softc *sc)', '\nint\nmt7921_mcu_init')
code += 'int mwx_preinit(mwx_softc *sc) { int rv;\n'
code += section('\trv = mwx_init_hardware(sc);', '\tic->ic_sup_rates[IEEE80211_MODE_11B]')
code += 'sc->sc_fw_loaded = 1; return 0; }\n'
code += 'int start_interface(mwx_softc *sc) { int rv;\n'
code += section('\tif (!sc->sc_fw_loaded) {\n\t\trv = mwx_preinit(sc);', '\tMXGATE_RV(72,')
code += 'return 0; }\n'
code += r'''
#define MWX_LOG(...) ((void)0)
using IOReturn = int;
enum { kIOReturnSuccess, kIOReturnNotReady, kIOReturnNotAttached, kIOReturnError };
constexpr int IFF_UP = 1;
struct IONetworkInterface {};
struct MtkMwx {
    mwx_softc *com;
    int mwx_init(ifnet *) { return start_interface(com); }
    IOReturn enable(IONetworkInterface *);
};
'''
code += section('IOReturn\nMtkMwx::enable(', '\nIOReturn\nMtkMwx::disable(')
code += r'''
extern "C" int check() {
    mwx_softc state{};
    for (int mode : {-1, 99}) {
        gate = mode;
        for (failure = 0; failure <= 2; ++failure) {
            resets = downloads = 0;
            int result = mwx_init_hardware(&state);
            if (resets != (failure ? 2 : 1) || downloads != 1) return 1;
            if (result != (failure == 2 ? ETIMEDOUT : failure ? EAGAIN : 0)) return 2;
        }
    }
    for (gate = 40; gate <= 49; ++gate) {
        failure = resets = downloads = 0;
        if (start_interface(&state) != ECANCELED) return gate;
        if (downloads != (gate >= 44) || resets != (gate > 40)) return gate;
        if (state.sc_force_fw_reload || state.sc_fw_loaded) return gate;
    }
    MtkMwx adapter{&state};
    for (gate = 70; gate <= 71; ++gate) {
        for (int attempt = 0; attempt < 2; ++attempt) {
            sleep_calls = resets = downloads = 0;
            if (adapter.enable(nullptr) != kIOReturnError) return gate;
            if (state.sc_ic.ic_if.if_flags || state.sc_fw_loaded) return gate;
            if (resets != 1 || downloads != 1 || sleep_calls != gate - 70) return gate;
        }
    }
    for (int mode : {-1, 99, 49}) {
        state = {};
        gate = mode;
        failure = 3;
        resets = downloads = 0;
        if (start_interface(&state) != (gate == 49 ? ECANCELED : 0)) return 3;
        if (downloads != 2 || resets != 3 || state.sc_force_fw_reload) return 4;
        if (state.sc_fw_loaded != (gate != 49)) return 5;
    }
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='mtk-gates-') as temp:
    program = Path(temp) / 'test.cpp'
    library = Path(temp) / 'test.dylib'
    program.write_text('#include <initializer_list>\n' + code)
    compiler = shlex.split(os.environ.get('CXX', 'clang++'))
    subprocess.run(compiler + ['-std=c++17', '-dynamiclib', '-nostdlib', '-lSystem',
                               str(program), '-o', str(library)], check=True, timeout=30)
    result = ctypes.CDLL(str(library)).check()
    assert result == 0, result
print('PASS HAL gates 40-49/70/71, repeated enable, retry and DMA recovery')
