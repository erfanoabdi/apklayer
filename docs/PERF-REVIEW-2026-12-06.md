# Performance review, 2026-12-06: apklayer and Berberis (20 read-only reviews)

Read-only: no code changed, nothing built, no app started. Berberis was read on the build server (`~/los24/frameworks/libs/binary_translation`, HEAD 270b5767);
apklayer in this tree and on the owner's NVIDIA PC (instance `default`, idle). **M** = measured, **E** = estimated from code. Checked by hand after the
reviews: the JVM command lines (`--patch-module`, `TieredStopAtLevel=1`, no CDS), the installed `openjdk-25-jre-headless` only, the `Large parcel` counts, the
video pipeline (`codec.c:204-213`).

## Top 10 (impact x reach)
1. **No class data sharing on this install (M).** The deb depends on `openjdk-25-jre-headless`; without jlink `tools/release/jdk-image.sh:14` builds no image,
   `cli/env.cpp:574-579` adds `--patch-module`, which disables even the JDK's default CDS. Every JVM (app, hub, spare, component host): ~0.5-1 s slower cold
   start (E; 20% measured on the X23) and ~30-60 MB more private memory each (E). Fix: depend on `openjdk-25-jdk-headless` or ship the image; make its absence an error in `apklayer status`.
2. **The spare JVM is refused on most launches (M: 5 today).** `cli/spare.cpp:106/164` keys the spare on the whole environment (denylist); the manager sets
   `APKLAYER_RUNTIME_DEBUG=1` (`manager/src/backend.cpp:59`), LANGUAGE differs, and each refusal SIGKILLs the warm spare and starts one with the refused
   environment. Cost ~2.3 s per launch (M earlier: 3.5 s cold vs 1.2 s warm). Fix: allowlist key of what the runtime reads; APKLAYER_RUNTIME_DEBUG into kLaunchEnv.
3. **Every app frame is recomposited by SurfaceFlinger on the GPU (E).** `aosp/hals/graphics/composer/Composer.cpp:139,233-241` forces CLIENT composition;
   on NVIDIA that is Skia GL on ANGLE on Vulkan; `VirtualDisplay.cpp:261` then waits on the CPU for the fence; damage is always the full window
   (`VirtualDisplay.cpp:309`, `display.c:330`). Per frame: a full-window copy (20 MB read+write at 3440x1440), ~1-2 ms SF CPU, +1 frame latency. Fix: pass one
   opaque full-size layer straight to the shell (DEVICE), forward the fence instead of waiting, forward `mSurfaceDamage`.
4. **Berberis: an IC IVAU invalidation cancels every in-flight translation process-wide (E).** `runtime_primitives/translation_cache.cc:772-830`: while any
   thread translates, each flush takes AllLock and `InvalidateEntriesBeingTranslatedUnsafe()` before checking the bitmaps. 5.85 M flushes in Endfield's first
   40 s -> loading re-translates and serializes. Fix: bitmap check first, cancel only entries in range. Counters `inval_fast`, `tc_hold` confirm it.
5. **Berberis: settle and hot-order pull compile on the game thread (E).** `runtime/arm64/translator_x86_64.cc:1055-1059,1515-1518`, `hot_order.h:310-348`:
   ~83k synchronous lite_hot re-emits (~2.5 s) and up to 8 heavy compiles per settle (~4 ms each time), bypassing the background worker (0173). Fix: send pulled
   successors and settles to `bg_gearup::Submit` (or pull with skip_heavy).
6. **Berberis: scalar FP and by-element FMLA go through memory (E).** `BERBERIS_LITE_XMM_SCALAR` off (`lite_translate_region.h:153`), `BERBERIS_LITE_FP_FLAGS`
   off, `BERBERIS_LITE_NEON_EXTRA` off; by-element FMLA/FMUL missing from `simd_map.h:73-110`; FMLS/FRECPS/FRSQRTS drop a region's whole XMM map
   (`lite_translate_region.cc:724-743`). IL2CPP float math pays a store-to-load forward per op (~1.5-2x latency). Fix: A/B the three switches in Endfield; add kFmlaElem/kFmulElem.
7. **Berberis: common LL/SC shapes miss the fused path, STLR always fenced (M counts, E cost).** In arm64 libhwui 34% of exclusive loads are `ldxr;subs;stlxr`
   (refcount release, `MatchLlscIdiom` lite_atomics.h:309) or `ldaxr;cbnz;stxr` (try-lock, `MatchCasIdiom` :360) -> ~30-instruction emulation with two locked ops.
   Every STLR pays LOCK NOT (`int_carry_excl.inc:698-708`). Monitor table indexes only addr bits 4..13 (`exclusive_epoch.h:51`). Fix: fuse both shapes; defer the STLR fence to the next load; hash higher bits.
8. **Video decode copies three times on the CPU (E).** `bridge/hals/media/codec.c:204-213` forces `videoconvert ! appsink format=I420`; `GraphicOutput.h:44-70`
   re-interleaves to NV12 byte by byte with a vector per frame. Hardware NV12 -> I420 -> NV12: ~3-5 ms/frame 1080p, 12-20 ms 4K. HEVC/AV1 never use hardware
   (`HostDecoder.h:12-16`), VP9 forced to software and one frame at a time (`HostDecoder.cpp:93-101`). Fix: accept NV12 caps; then dmabuf passthrough; register hevc/av1; async VP9.
9. **Package info deep-copied through a Parcel on every getPackageInfo (M).** `ShadowHostPackageManager.java:197/211` -> Robolectric `newPackageInfo`; logs: Endfield 446,
   PGR 357 `Large parcel` copies per session, GMS 516 KB per copy in gms.ui. Hub: GET_PACKAGE for all packages on every process start (`HubDirectory.java:517`,
   gms reply 795 KB, M), `HubPackages.get` synchronized with 4 stats per call and parses under the lock (`HubPackages.java:27-48`). Fix: cache per (package, flags, stamp); lazy client registration; parse outside the lock.
10. **All JVMs are C1-only (E, never measured).** `cli/env.cpp:543` `-XX:TieredStopAtLevel=1`: long-running Java-heavy apps never get C2 (est. 1.5-3x slower hot Java
    code). Fix: A/B frame time with full tiering for window apps; keep C1 for hub, hosts, spares.

## Next tier
- Userspace binder: one loop thread per context for all processes, 4 hops per call (26 us vs ~4 us kernel, M earlier); 60 us spin after every wakeup on both sides
  (`bridge/binderd/main.cpp:39,199`, `bridge/native/binder_route.c:31,296-316`; >=45% of binderd CPU, E). Fix: adaptive spin, skip after BC_REPLY; shard per proc.
- Mapper maps and unmaps the whole buffer on every CPU lock (`aosp/hals/graphics/mapper/Mapper.cpp:163-199`, `graphics.c:436-456`): keep the mapping per buffer.
- Shell FSR filter waits for the GPU on the shell's only thread (`bridge/shell/sharpen.c:399-417,798`): stalls input and all windows when render scale != 100.
- Hidden windows keep rendering (xdg_wm_base bound at v4, no "suspended", `bridge/shell/registry.c:169`).
- Java Choreographer runs on a fixed timer, not the compositor's frame callbacks (`HostConfiguration.java:124`, `AppHost.java:323-335`): phase drift, doubled/skipped frames.
- `LoopWake.java:142` sleeps up to 8 ms after a native-looper fd fires; 8 ms idle polls in `ComponentHost.java:125` (125 wakeups/s for WebView/Chromium hosts).
- Pointer motion not coalesced (shell `pointer.c:81-92` and `HostInput.java:101,130,336`).
- `HostPalette.build` 79-94 ms per process at start (M, 61 times in the logs, `HostPalette.java:76`): build once in the hub.
- HWUI preload and window creation only after Application.onCreate (`AppHost.java:96-200`, 10 ms sleep polls up to 1.5 s at :179).
- `HubProviders.notifyChange` (:68) synchronous fan-out to every process; `RemoteProvider.enforce` up to 4 hub calls per cross-app query, uncached.
- Notification channels read/write their file on every call, CREATE always rewrites, large icon re-encoded per update (`HubNotificationChannels.java:25-124`).
- One queue for all broadcasts (ordered receiver 10 s / cold start 20 s blocks the rest), one thread for all service-bind deliveries.
- Audio threads at normal priority with no short slice (`cli/util.cpp:302` only for display), 5 ms FastMixer period; PipeWire ring at 1024-frame cycles (set `node.latency`); media/codec2 restarted 28 times (lazy exit with no grace period, `cli/stack.cpp:622`).
- bionic: `pthread_cond_signal` broadcasts by default (patch 0015/0088; `APKLAYER_COND_SIGNAL=1` off); property lookup is a linear scan (~1.1 us, M, `bridge/native/properties.c:102`); `ShadowHostSystemProperties` reflects per call; `FindClass`/`GetMethodID` upcall into Java per call; dlsym misses uncached and hits take a global lock.
- Memory (M): gms.ui 717 MB PSS (196 MB WebView/PartitionAlloc while idle), gms 637, hub 301, spare 216; no `-Xmx` (8 GB reservation); allocator service loads the full NVIDIA GL stack (46 MB); per-JVM `ip monitor`/`udevadm monitor`, two bluez.py (37 MB).
- Berberis, smaller: settled regions never promoted in the dense table (`translation_cache.cc:~312`, 60% first-probe miss); dense table at load 0.61 vs 0.5; gettid syscall per host->guest call (`run_guest_call.cc:36`, ~295 ns M); a vfork/posix_spawn child disables the lock-free thread lookup for good (`guest_thread_clone.cc`); Vulkan struct arrays new[]/copied per call though layout-identical (gen_vulkan.go); `ConvertVAList` vector + global mutex per JNI CallXMethodV; free quarantine is one global ring (`free_quarantine.cc:353-447`); epoll converts maxevents not res (`epoll_emulation.cc:81`); ALOGD every 10k interpreter dispatches (`translator_x86_64.cc:1400-1410`); fence handling missing in the heavy tier; quadratic proxy symbol interception at load (`proxy_library_builder.cc:344`).
- Berberis start-up: first translations dominate (M: Endfield trans_ms 3007 at 10 s, 6409 at 18 s; PGR 1195, one region 45 ms); persistent reloc cache off (owner's call); libil2cpp's 2.4 M RELATIVE relocations processed by the translated linker (E 50-200 ms); dlopen timings not logged (do first).

## Open questions now answerable
- PERF-FINDINGS open item 2 (second hot page): most likely the shared RET/host_ret outline stubs of 0170 at the start of the hot pool (`lite_translator.cc:1388-1510`); confirm with a `BERBERIS_TELEMETRY=detail` perf map.
- Open item 4 (p99 743 ms, trans_ms=0): trans_ms was opt-in in that build, and synthetic 60 Hz ticks count idle gaps; build 20 measured p99 25 ms. Close it after one `frames=` vs SurfaceFlinger check.
- Open item 3 (NativeThread 3.2x): the comparison was capped at 30 fps (spinning workers gain samples); candidates are the two-lock fused atomics and spin loops without PAUSE (`yield_pause` off). Re-profile uncapped.

## Looks fine (do not re-review)
Shell zero-copy dmabuf import per buffer; idle shell 0 wakeups; vsync timeline pauses when idle; Vulkan WSI fences without CPU waits; binderd single payload
copy and SCM_RIGHTS; audio formats match (48 kHz F32), standby works, idle audioserver ~0.5 wakeups/s; idle instance CPU low (SF 0.6%); Berberis GL/EGL
non-struct calls ~15-25 ns, LSE atomics map 1:1, heavy gear-up in background, JNIEnv cache (0270), clock_gettime via vDSO, LD1/ST1 contiguous and vector FMLA inline.
