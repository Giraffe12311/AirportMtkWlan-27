// Per-instance completion/timeout arbitration. No kernel-only dependencies.
#ifndef MTK_ATTACH_STATE_HPP
#define MTK_ATTACH_STATE_HPP
class MtkAttachState {
public:
    enum Phase { Idle, Running, Succeeded, Failed, Abandoned };
    bool begin() {
        int expected = Idle;
        return __atomic_compare_exchange_n(&phase, &expected, Running, false,
                                           __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    }
    bool finish(bool ok) {
        int expected = Running;
        return __atomic_compare_exchange_n(&phase, &expected, ok ? Succeeded : Failed,
                                           false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    }
    bool abandon() {
        int expected = Running;
        return __atomic_compare_exchange_n(&phase, &expected, Abandoned, false,
                                           __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    }
    Phase load() const { return static_cast<Phase>(__atomic_load_n(&phase, __ATOMIC_ACQUIRE)); }
private:
    int phase = Idle;
};
#endif
