# SP7 validation

- All 57 x86_64 Mach-O kernel translation units cross-compiled with pinned source and MacKernelSDK; final Apple linking/signing and hardware testing required.
- New test-ready-sp7.py extracts actual readiness and link handlers. Tests pass for beacon before RUN, port before beacon, early UP while ASSOC, actual-frame counter required, exactly ordered/single LinkStatus+FirstBeacon+ConnectComplete, cancel before ready and during notification, invalid BSS/association, stop and link-down. Protected networks may receive FirstBeacon after RUN to start native authentication, while ConnectComplete still waits for real port authorization.
- Actual SP6 firmware scan request, sequence/generation handling and scan restart tests pass; SP5 sleep/ready/native request handoff regression passes. Hardware recovery code is unchanged from SP6/SP5.
- Installer tests pass: current alias AirportMtkWlan-SP5.kext carrying version 0.1.6 identified correctly; disabled legacy bundle retained; config.plist and config-SP5.plist unchanged; alias disagreement rejected; install/restore hashes; injected rename rollback; later-edit guard. Host tests mock signature verification; native installer requires real codesign verification.
- Python and Bash syntax, source/object hashes, incremental patch application and ZIP integrity checked. Host C++ tests use mocked hardware without sanitizers in this Windows run; native test scripts default to ASan/UBSan.
- Source pin 4a66c7e5b3a65bd7315ac26e401ad718b0c29735; SDK pin 3f750085caa17ec3a7880f11c11bf4f48cd6a164. Cumulative base SleepProbe5.patch, then SleepProbe6-from-SP5.patch, then SleepProbe7-from-SP6.patch.

## Evidence and limits

SP6 log shows one failed join receiving a real beacon during ASSOC/port=0 while MCU RUN setup is in progress. Native leave precedes eventual LINK_STATE_IS_UP. Two successful joins notify at RUN/port=1. This proves early notifications are possible and correlates with this failure, not that every -3905 has the same cause. SP7 gates those notifications on real state, retains actual received beacon data and respects native cancellation. It does not fabricate beacons, force a remembered SSID, enlarge native timeout or claim the platform automatic wake fixed.
