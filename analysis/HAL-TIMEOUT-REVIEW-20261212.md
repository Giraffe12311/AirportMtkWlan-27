# HAL attach timeout review

## Status

Not fixed or integrated. EFI not modified and driver not enabled this turn. The per-instance atomic MtkAttachState prototype in include/HAL and its compilation test are isolated, unused by production HAL. Compile-only transition scenarios are not runtime race tests.

## Confirmed ownership boundaries

- HAL initWithController retains controller, command gate and workloop. Retaining HAL alone does not prevent explicit super::stop, removeEventSource or provider PMstop.
- HAL attach timeout currently returns false without stopping worker.
- Controller halAttached is only set on successful attach, so partial attach failure skips HAL detach.
- Wrapper publishes global workloop; timeout compatibility code, systq and gMwxHal also use global state. Per-instance completion state alone does not prevent a new instance overwriting them.
- Controller owns HAL, HAL retains controller, wrapper owns HAL. Explicit unbind after safe normal detach is needed to break the normal reference cycle. Waiting for HAL::free alone is insufficient.
- taskQueueOwned is set after diagnostic early returns; partial IRQ map ownership is local before establish. These need explicit ownership tracking for complete failure rollback.

## Required protocol

1. Per-instance Idle -> Running -> Succeeded/Failed or Running -> Abandoned using acquire/release CAS. Abandoned remains terminal.
2. Worker takes owned HAL/device/provider references before creation; failed creation publishes Failed and releases those references without running HAL inline.
3. Worker publishes completion only after all mutation/rollback; late completion after Abandoned cannot publish success or release isolation references prematurely.
4. Timeout arbitration must handle completion winning exactly at deadline by re-reading terminal state.
5. Airport controller attach-failure path, stop, releaseAll and wrapper stop must honor quarantine before super::stop/PMstop/removing gate.
6. Global admission lock must be acquired before wrapper publishes global workloop; quarantine retains ownership until reboot. Handle re-attach and second device explicitly.
7. Normal failure rollback must run partial-safe detach before Failed publication, outside the boot thread; cleanup itself may block and then requires quarantine.
8. Normal successful detach explicitly unbinds controller/workloop/gate and releases references once. Timeout isolation intentionally retains resources until reboot.

## Validation before EFI activation

Host fault injection: no worker, normal success/failure, permanently blocked worker, late success/failure, finish/timeout racing, wrapper stop, second instance admission, duplicate attach, reference counts and exactly-once rollback. Compile tests for atomic helper alone cannot establish this.

## Deterministic partial-attach fix

`taskq_init()` success now sets `taskQueueOwned` immediately, before diagnostic/attach-stage early returns. This ensures detach owns destruction for stage 2/25/26 and later partial attach failures. The old assignment after those early returns was a confirmed leak. Interface guard and atomic state compile tests continue to pass.

Latest build SHA256 after this change: 94fe65fbaa5ac460ea8ed16ce568e3a468f7bca71c7c102cd8a13d777fd924e8. Not installed or hardware-tested.

## Quarantine prototype status

A per-instance atomic attach state and worker-owned HAL/device references are prototyped. Wrapper `stop()` and `free()` now detect `attachQuarantined()` and retain provider/HAL/workloop until reboot. The production kext compiles with these guards, but the prototype remains deliberately **not installable**: global workloop/systq/gMwxHal admission still needs a single-owner protocol, and normal unbind/partial cleanup needs the exact-once handshake. Do not enable this prototype on hardware yet.

## Deterministic partial-attach cleanup

When `mwx_attach()` returns false, `mtkAttachBody()` now calls `detach(device)` because mwx_attach explicitly assigns partial cleanup to its caller. The diagnostic `mtk_att_stage() <= 3` early return also calls detach after taskq ownership is established. This closes the confirmed synchronous partial-attach/taskq leak; timeout quarantine remains separate and unimplemented.

Latest build SHA256: 22803f8af739d5564461ca6aafb1fb21ae820d970febf8a0e1b367821bdb33e9. Interface and atomic state compile tests passed; not installed or hardware-tested.

## Early partial-detach hardening

`mtkAttachBody()` now calls `detach(device)` when `mwx_attach()` returns false, matching mwx_attach's caller-cleanup contract. The diagnostic stage <=3 early return also detaches after taskq ownership is established. `MtkMwx::detach()` now guards the timer, network task queue, and task queue destruction for early partial states, preventing cleanup from dereferencing resources that were not created. Interface, attach-state and partial-cleanup source checks passed.

Latest build SHA256 before wrapper quarantine guards: 4b9a59a32cd707a313836702dc6fa4e03fc7825d04e11058e2a7acc0cfa00b53. Not installed or hardware-tested.

Wrapper quarantine prototype build SHA256: 9afc2eab8e257b21cc3dc0b8089ba63cf636e19f84706b68c07729c1f0448156. It adds stop/free/setPowerState guards, passes full build, diff and signature checks, but is not installed or hardware-tested.

Global admission prototype build SHA256: 25fd2fb73aba6a70fae45b19cb33f294adc90e7d06008b35b52377917c17ab8f. `gMwxHal` now uses atomic compare-and-exchange for admission and owner-only release; a second instance detaches before publishing global state. This is compile-checked only and not installed.

The remaining unsolved item is full normal-path unbind and timeout quarantine ownership across wrapper stop/free, global workloop/systq, and HAL/controller references. Do not enable this candidate until that handshake and hardware fault-injection test exist.

## Current validated production candidate

Interface start phase fix, fail-closed worker-creation path, explicit worker thread exit, allocation pressure probe opt-in. No unsafe MCU waiter cleanup or partial quarantine wiring remains. Full 58-source build and interface guard compile-time regression passed. Build SHA256 797b971e815c899955222bdf4adb6845334ba34a823614b1d21a992c5ee232f5. Hardware boot has not been verified.
