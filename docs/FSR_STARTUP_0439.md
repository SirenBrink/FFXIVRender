# FSR startup repair: 0.4.39

## Observed failure

The 0.4.38 game recording ends with an Enabler presentation-worker failure shortly after two-pass NR becomes active. Frame 1683 records producer completion, then no display submission for approximately three seconds. Frame 1685 resumes its output-slot wait, evaluates again, and receives `DXGI_ERROR_DEVICE_REMOVED` from presentation. ReShade reports removal reason zero on its device. Native DLSS and depth capture had been working before this failure.

Local evidence is preserved in `diagnostics/startup-0438/` and `build/crash-0438-timeline.txt`. There is no new crash package, and the inspected Windows event interval contains no matching NVIDIA reset. Neither fact rules out a private-device failure: 0.4.38 did not record that device's removal reason.

## Confirmed defects and repair

The old display fence helper converted every three-second CPU timeout into device removal. A controlled healthy 3.5-second producer dependency reproduces that false fatal result against the saved 0.4.38 library. The new helper checks actual device status, records waits past three seconds, and allows recovery within a ten-second bound. An exhausted deadline remains a timeout, and genuine device errors retain their original result.

The old worker also made failed output groups available for reuse without proving GPU retirement. The new worker keeps ownership, wakes waiting producers with the failure, and rejects further preparation. Existing failed-retirement quarantine remains in force; it does not free resources that the GPU may still access.

The high-priority display queue and waitable swapchain flag introduced in 0.4.38 are reverted. They had no established pacing benefit in the controlled comparison. Their contribution to the live failure is unproven. The two-group queue, early input backpressure, GPU cadence calculation, and resize flag preservation remain.

## Regression coverage and limits

- Saved 0.4.38 library: healthy 3.5-second dependency fails the startup test.
- Repaired library: the same dependency recovers, displays its frame, retires normally, and produces no D3D12 validation errors.
- A 10.5-second dependency returns a bounded timeout with a healthy device reason and cannot acquire another output group.
- A 4K FSR test starts presentation before initializing two-pass NR, then sustains both and retires them. The old build also passes this test; it covers the startup sequence but does not reproduce the exact live stall.

The installer requires fresh cold-NR, delayed-startup, and timeout-ownership receipts in addition to the existing rendering and installation gates. The initial cause of the live GPU wait remains unresolved. In-game startup stability and FSR smoothness still require the user's combined test.

## Final local validation and deployment

All 26 automated tests passed, followed by native guides at 4K, NR/ReShade at 1080p, HDR, output/provider switching, Enabler cadence/pixels/startup/ownership, Enabler/ReShade, native SR startup contract, real NVIDIA preview DLSS, preview effects/depth, Ada capability gates, installation rollback and final preflight. Evidence: `build/repair-0439-build.log`, `build/repair-0439-validation.log`, and the individual logs/receipts referenced there.

Version 0.4.39 was locally deployed with all 46 installed file hashes verified and all 52 shader files unchanged. Configuration hash remains `38C24369A74CD4CEB9779269CA134E9D0F860E7AAA9B58DCB73DADA3B5838D9E`; there were no settings changes. Addon SHA256: `F25EFE3200842B9EC0D5CC1887E9152889ADA3D014E0814180F82ACA9480085F`. Backup: `deployments/20261101-015603-532`. Deployment receipt: `build/repair-0439-deployment.json`. No game run was initiated by the agent; gameplay acceptance remains pending.
