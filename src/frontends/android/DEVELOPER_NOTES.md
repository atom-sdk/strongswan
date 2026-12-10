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

### 2. Tunnel logs hidden by default, toggleable from Java (debug only)
charon writes to the logcat `"charon"` tag through **two** independent sinks: the
early library/daemon hook `dbg_android()` (`00[...]` bootstrap lines) and the
`android-log` plugin's bus logger `log_()` (the bulk of IKE/tunnel operational logs —
`07[IKE]`, `13[NET]`, `09[ENC]`, peer IPs, traffic selectors, NAT-T, rekeying).

> Note: silencing only `charonservice.c` hides just the `00[...]` bootstrap lines —
> the bulk of tunnel logs flow through the `android-log` plugin, so both sinks must be
> gated for full control.

Both sinks are now gated on **shared runtime globals** (defined in the `android-log`
plugin, referenced by `charonservice.c` — the dependency direction libandroidbridge →
libcharon is respected). Logs are **hidden by default**; Java turns them on only when
needed. No rebuild is required to toggle logging after this one build.

- **`android_logcat_enabled`** (`bool`, default `FALSE`) — master on/off gate checked
  before every `__android_log_print()` in both `dbg_android()` and `log_()`.
- **`android_logcat_level`** (`int`, default `LEVEL_CTRL` = 1) — shared verbosity. The
  plugin's `get_level()` returns it, and `dbg_android()` gates on
  `level <= android_logcat_level`.

Java API on `CharonVpnService` (JNI methods in `charonservice.c`):

| Method | Effect |
|--------|--------|
| `void enableIKELogs()` | Sets `android_logcat_enabled = TRUE`. Logs appear in logcat. |
| `void setIKELogLevel(int level)` | Clamps to `LEVEL_SILENT..LEVEL_PRIVATE` (−1..4), updates `android_logcat_level`, then **re-registers the bus logger** so the new verbosity takes effect for subsequent messages. |

```java
charonVpnService.enableIKELogs();     // show native logs (default: hidden)
charonVpnService.setIKELogLevel(2);   // diag verbosity — shows why handshakes fail
```

Log levels: `-1` silent · `0` audit · **`1` ctrl (default)** · `2` diag · `3` raw ·
`4` private. **Level 4 can expose key material — debug builds only, never production.**

**How the runtime level change propagates (important):** the bus
(`src/libcharon/bus/bus.c`) caches a per-group max level across all loggers, read from
`logger->get_level()` at registration time — it is *not* a live reference. So
`setIKELogLevel()` calls `android_log_logger_set_level()`, which updates the shared
level and then re-invokes `charon->bus->add_logger(charon->bus, &logger->logger)` on
the **same logger pointer**. `add_logger` first unregisters the stale entry (by
pointer) and then re-reads `get_level()` for every group — this is idempotent and is
the exact mechanism strongSwan's own `charon->set_level()` (`daemon.c`, used by the
stroke `loglevel` command) uses. The single logger instance is remembered in a
file-static `singleton` pointer (set in `android_log_logger_create()`, cleared in
`destroy()`).

> **Safety / non-regression:** these changes only affect the logging sinks, which are
> pure side-effects — charon's SA/crypto/protocol logic never depends on whether a log
> line is emitted. Defaults reproduce the "logs hidden" behavior. The globals and JNI
> methods are Android-only (compiled solely into the `android-log` plugin and
> libandroidbridge); no other platform or strongSwan component is touched. The separate
> on-disk file logger (`charon.filelog.android.*`, configured in `set_options()` via
> `ANDROID_DEBUG_LEVEL`) is independent and unchanged.
>
> **Runtime-scope caveat:** the flag and level live in native memory for the lifetime
> of the charon process and reset to hidden / level 1 on each process start. To keep
> logs visible across connections, call `enableIKELogs()` (and `setIKELogLevel()` if
> needed) during service startup.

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
| `app/src/main/jni/libandroidbridge/charonservice.c` | runtime log gate in `dbg_android()` + `enableIKELogs()` / `setIKELogLevel()` / `getTrafficStatistics()` JNI methods |
| `src/libcharon/plugins/android_log/android_log_logger.c` | runtime log gate + shared `android_logcat_enabled`/`android_logcat_level` globals + `android_log_logger_set_level()` (re-registers the bus logger) |
| `src/libcharon/plugins/android_log/android_log_logger.h` | declares `android_log_logger_set_level()` |
| `app/src/main/java/.../logic/CharonVpnService.java` | `enableIKELogs()` / `setIKELogLevel(int)` native methods + traffic-stats native method + `TrafficStats` API |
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
