# Raphael official GPU A/B baseline

This branch preserves kernel and other build code from source ancestor
`054b31f3eb65ebb7fb0956a2a7866e567f718822`. It has no patch 0303, retained
surface index, official latch headers, or candidate-only GPU test.

The workflow and provenance helper come from candidate metadata commit
`619f757c3f685045dfa58ab105a75ff71cfcf102`. The workflow omits only the
candidate-only `test-official-gpu.py` invocation. The helper records the four
GPU sources present in this baseline and adds `baseline_source_ancestor`.
`source_commit` continues to identify the actual checked-out build commit;
it is never replaced with the older ancestor.

Build settings match that metadata revision: darwin-xnu-build
`663906528d1cd5ea8fde7de6f16de73db9511549`, macOS source release 15.3,
DEVELOPMENT/SWEET, macos-15-intel runner, Xcode 16.2 selection, and ath10k
`arm64-apple-macos15.2`. The selected Xcode fallback, actual SDK/compiler,
staged build script, input hashes, object hashes, kernel digest and observed
UUID are recorded by the same provenance flow. Before hardware A/B, compare
actual toolchain records from both successful builds; equal selectors alone
do not establish equal runner contents. UUID is diagnostic metadata, not a
kernel-byte identity.

Local selected-file patch replay verifies application of the four GPU source
histories; it does not compile or link XNU. This preparation does not report a
successful kernel build, device boot, or FPS result.
