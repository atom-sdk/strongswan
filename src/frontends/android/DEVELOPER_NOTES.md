# Developer Notes — strongSwan Android (16KB + Log/Traffic customizations)

Branch: `build-16KB-hide-logs-expose-tunnel-trafic`

| | |
|---|---|
| **Date** | 2026-12-04 |
| **strongSwan version** | 6.1.0 |
| **Base upstream commit** | `e757355501` — *swanctl: Reject configuration loading errors* (upstream `master`, post-6.2.0 NEWS) |

> **Sync history:** originally built 2026-08-25 on strongSwan 6.0.7 (base `2265fcd1b`).
> On 2026-12-04 the single customization commit was **rebased onto upstream `master`**
> (258 new commits, now strongSwan 6.1.0 / Android app `versionName` 2.6.3) with no
> conflicts.

This note records the customizations made to the stock strongSwan Android app on top
of upstream `master`, the build toolchain used, and how to reproduce the build.

---

## Changelog

### 1. 16 KB page-size support
- **`app/build.gradle`** — bumped `ndkVersion` from `27.3.13750724` to
  **`28.2.13676358`**. NDK r28 emits 16 KB-aligned load segments by default, so
  64-bit native libraries (`arm64-v8a`, `x86_64`) are built with `LOAD` alignment
  `0x4000` (16 384). 32-bit ABIs remain 4 KB (`0x1000`), which is correct.
- Upstream now sets `compileSdk = 37`, `targetSdk = 36`, `minSdk = 23`;
  `app/src/main/jni/Application.mk` already sets
  `APP_SUPPORT_FLEXIBLE_PAGE_SIZES := true`.
- **OpenSSL** rebuilt as static `libcrypto.a` from **OpenSSL 3.5.1** for all four
  ABIs (via `openssl/build.sh`) into `app/src/main/jni/openssl/`.

Verified: all 16 64-bit `.so` files report `LOAD align = 0x4000`; `zipalign -c -P 16`
on the APK passes; app runs on a 16 KB-page emulator (`getconf PAGE_SIZE` = 16384)
with every strongSwan native library loaded and no crashes.

### 2. Hide tunnel logs (no charon output to Android logcat)
Both native log sinks that write to the logcat `"charon"` tag were silenced:
- **`app/src/main/jni/libandroidbridge/charonservice.c`** — `dbg_android()`:
  commented out the `__android_log_print(...)` call. This suppresses the early
  `00[...]` library/daemon bootstrap messages.
- **`src/libcharon/plugins/android_log/android_log_logger.c`** — `log_()`:
  commented out both `__android_log_print(...)` calls (loop control preserved).
  This suppresses the actual IKE/tunnel operational logs
  (`07[IKE]`, `13[NET]`, `09[ENC]`, peer IPs, traffic selectors, NAT-T, rekeying).

> Note: silencing only `charonservice.c` (as an initial attempt did) hides just the
> `00[...]` bootstrap lines — the bulk of tunnel logs flow through the `android-log`
> plugin, hence the second change is required for full suppression.

### 3. Expose IPsec tunnel traffic counters to Java (JNI bridge)
- **`app/src/main/jni/libandroidbridge/charonservice.c`** — new JNI method
  `getTrafficStatistics()`. It enumerates active IKE_SAs via
  `charon->controller->create_ike_sa_enumerator(FALSE)`, walks each `child_sa`,
  and aggregates `child_sa->get_usestats()` for inbound (received) and outbound
  (transmitted) SAs. Returns `long[]{rxBytes, txBytes, rxPackets, txPackets}`.
  `wait=FALSE` avoids blocking the calling thread; the enumerator locks the
  IKE_SA manager only until it is destroyed (immediately after the loop).
- **`app/src/main/java/org/strongswan/android/logic/CharonVpnService.java`**:
  - `public native long[] getTrafficStatistics();`
  - `public static class TrafficStats` — immutable holder with
    `getRxBytes()/getTxBytes()/getRxPackets()/getTxPackets()`.
  - `public TrafficStats getTunnelTraffic()` — typed convenience wrapper
    (returns all-zeros when no tunnel is up or on error).

Counters are cumulative per SA (as tracked by userland `libipsec`) and reset when
the tunnel is re-established. `inbound=TRUE` → received/decrypted;
`inbound=FALSE` → transmitted/encrypted.

Verified: exported symbol
`Java_org_strongswan_android_logic_CharonVpnService_getTrafficStatistics`
present in `libandroidbridge.so`.

### 4. Comma-separated (multiple) IKE/ESP proposals from the profile
- **`app/src/main/jni/libandroidbridge/backend/android_service.c`** — the single
  `parse_proposal()` helper (which parsed **one** proposal from
  `connection.ike_proposal` / `connection.esp_proposal`) was replaced with
  `add_string_proposals()`, which splits the setting on `,` (via
  `enumerator_create_token`) and adds **each** entry as a separate proposal to the
  `ike_cfg` / `child_cfg`. Invalid entries are skipped; if none are valid the
  built-in default proposals are used (unchanged fallback behavior).

Why: lets a single profile offer a post-quantum proposal **and** a classical one in
one `IKE_SA_INIT`, so the gateway selects what it supports — ML-KEM on PQ-capable
servers, classical on legacy ones — without the SDK needing per-server capability
knowledge. This is the RFC 9370 backward-compatibility pattern (equivalent to
swanctl's `proposals = pq, classical`). Example profile values:

```
ike_proposal = aes256gcm16-prfsha384-ecp384-ke1_mlkem768, aes256gcm16-prfsha384-ecp384
esp_proposal = aes256gcm16-ecp384-ke1_mlkem768, aes256gcm16-ecp384
```

> Keep the **primary** KE identical across the comma-separated proposals (here
> `ecp384`); the initiator sends one KE payload for its guessed primary group in
> `IKE_SA_INIT`, so a shared primary avoids an `INVALID_KE_PAYLOAD` retry whichever
> proposal the responder picks. List the PQ proposal first. A proposal carrying
> `ke1_*` additional-KE transforms is rejected wholesale by a pre-RFC-9370 responder,
> which is exactly why the second, clean classical proposal is required (a single
> `…-ke1_mlkem768-ke1_none` proposal is **not** sufficient against such servers).

Verified on device (SM-G975F, Android 12): a two-proposal string connects to a
PQ gateway via `…/ECP_384/KE1_ML_KEM_768` **and** to a non-PQ gateway via the
classical proposal — one profile, no per-server logic.

**Deployment notes (learned from testing):**
- Prefer a **single** `ke1_mlkem768` (NIST L3). `ke2_mlkem1024` enlarges the
  `IKE_INTERMEDIATE` enough to fragment, which is dropped on low-MTU (mobile/WiFi)
  paths — and once a PQ proposal is selected there is no fallback. ML-KEM-768 stays
  in one ~1249-byte packet.
- The ~140-entry system-CA `CERTREQ` bloats `IKE_AUTH` to ~2.9 KB and fragments it,
  failing on the same low-MTU paths. Suppress it from the Java profile:
  `VpnProfile.setFlags(flags | FLAGS_SUPPRESS_CERT_REQS)` →
  `CharonVpnService` sets `connection.certreq=false`. With both of the above the
  entire handshake stays in small single packets across networks.

---

## Files changed (vs. upstream `master`)

| File | Change |
|------|--------|
| `app/build.gradle` | NDK → 28.2.13676358 |
| `app/src/main/jni/libandroidbridge/charonservice.c` | hide bootstrap logs + `getTrafficStatistics` JNI method |
| `src/libcharon/plugins/android_log/android_log_logger.c` | hide IKE/tunnel logs |
| `app/src/main/java/.../logic/CharonVpnService.java` | traffic-stats native method + `TrafficStats` API |
| `app/src/main/jni/libandroidbridge/backend/android_service.c` | comma-separated multi-proposal support for IKE/ESP |

---

## Build toolchain

| Component | Version |
|-----------|---------|
| Android NDK | 28.2.13676358 |
| compileSdk | 37 (requires `platforms;android-37.0`, installable only via modern cmdline-tools ≥ v16) |
| targetSdk | 36 |
| minSdk | 23 |
| OpenSSL (static libcrypto) | 3.5.1 |
| Android Gradle Plugin | 9.4.1 (requires JDK 17+) |
| Gradle | 9.8.0 |

## Reproducing the build

```sh
# 1. Prepare strongSwan sources (generates required files, then cleans host build)
./autogen.sh && ./configure && make && make distclean

# 2. Build static OpenSSL libcrypto for all ABIs into app/src/main/jni/openssl/
NO_DOCKER=1 \
  ANDROID_NDK_ROOT=/path/to/Android/Sdk/ndk/28.2.13676358 \
  OPENSSL_SRC=/path/to/openssl-3.5.1 \
  src/frontends/android/openssl/build.sh

# 3. Build the APK (from src/frontends/android/)
./gradlew assembleDebug      # or assembleRelease (produces app-release-unsigned.apk)
```

### Gotchas after an upstream sync (important)

Several build inputs are **generated** files that are `.gitignore`d, so they are *not*
carried by the rebase and can be left stale from a previous build. Step 1 above
(`./configure && make`) regenerates them. If you skip the host build, regenerate them
manually or you will hit confusing failures:

- **`src/libstrongswan/asn1/oid.{c,h}`** — generated from `oid.txt` by `oid.pl`.
  6.1.0 added new post-quantum OIDs (`OID_MLDSA87_*`). A stale `oid.h` causes
  `error: use of undeclared identifier 'OID_MLDSA87_…'` in `hasher.c`.
  Regenerate: `cd src/libstrongswan/asn1 && perl oid.pl`.
- **`Android.common.mk`** — generated from `Android.common.mk.in`; `@PACKAGE_VERSION@`
  is substituted by `./configure`. The `strongswan_VERSION` it defines is baked into
  every `.so` via `-DVERSION`. A stale file silently embeds the *old* version
  (e.g. `6.0.7`) in the libraries even though the sources are 6.1.0. Verify with
  `strings lib/arm64-v8a/libstrongswan.so | grep -E '^6\.'`.

### SDK platform 37

AGP 9.4.1 maps `compileSdk = 37` to `platforms;android-37.0`. The legacy
`tools/bin/sdkmanager` cannot install it (its repo stops at android-36, and it also
breaks on JDK 11+). Install it with a current cmdline-tools release:

```sh
sdkmanager "platforms;android-37.0"
```

## Verifying 16 KB alignment

```sh
# ELF LOAD alignment must be 0x4000 for 64-bit ABIs
llvm-readelf -l lib/arm64-v8a/libcharon.so | awk '/LOAD/{print $NF; exit}'   # -> 0x4000

# APK-level page alignment
zipalign -c -v -P 16 4 app-release-unsigned.apk   # -> Verification successful
```
