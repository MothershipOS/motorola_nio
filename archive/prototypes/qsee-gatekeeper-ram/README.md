# Gatekeeper and fingerprint authorization test

This diagnostic runs once per boot against the nio's signed Keymaster and FPC apps. It tests enrollment and verification of a random disposable credential. With the FPC challenge and app ID supplied, it also tests whether the FPC app accepts the resulting signed token. The GPFS files live in memory, and the module never forwards the RPMB callback to UFS.

Build as an external module against the host's matching arm64 kernel tree and config. Use a fresh development boot with no other clients accessing QSEE. Load the fingerprint module with the documented Keymaster settings, run `fptool info`, and then run `fptool challenge`.

Set `fp_challenge` to the challenge value (with a `0x` prefix) and `fingerprint_app_id` to the app ID reported by `fptool`. Load `nio_storage_path.ko` with those parameters, then unload it. The kernel log should report status 0 for both Gatekeeper operations and for FPC enrollment authorization. The diagnostic reports statuses only and clears credential and token buffers.

A test boot must be fresh because the app can cache filesystem state after the diagnostic discards its RAM files. This module is outside the host build. A production listener must serialize requests with the SCM driver and persist the TA's opaque files.
