// apklayer's version (meson's project version, cli/meson.build) and the two format numbers an update is checked against (`apklayer --version`).
#pragma once

namespace apklayer {

inline constexpr const char* kVersion = APKLAYER_VERSION;
// Bump when dex2jvm, the instrumentation (DenyInstrument, VerifyInstall) or the converted-class format changes: each install records the number in
// info.properties (converterAbi=), installs with an older one are stale (`apklayer reconvert --all-stale`, the manager after an update).
inline constexpr int kConverterAbi = 17;  // 17: no Redex profiling-call stripping (no per-app code); 16: static Class fields from DEX static_values are initialized; oversize methods (string tables split, compact locals, peepholes) (PR #27); 15: a monitor method's catch-all is narrowed when its handler reads a reference the range leaves unset (WhatsApp); 14: constant copies no path reads are dropped from oversize methods (WhatsApp); 13: large fill-array-data in helper methods, constructor repoint around a forwarder whose parent does real work (WhatsApp); 12: member classes public by their InnerClass flags carry ACC_PUBLIC in the header (Proxy); 11: ByteBuffer.position(int) writes array() bytes back (ApklayerBuffers); 10: Class.getClassLoader/getResource of platform classes (GuestLoaders); 9: the app's system class loader (GuestLoaders); 8: active-ABI environment and child launch routing; 7: shared per-session postprocessing and parent metadata; 6: actual PathClassLoader (no cast adapter); 5: app-facing ART properties (4 was reverted); 3: exits routed to ApklayerExit; 2: direct ByteBuffers with an array (ApklayerBuffers)
// Bump when the layout of the data home (apps, instances, app data) changes, with a migration step in cli/migrate.cpp.
inline constexpr int kDataFormat = 1;

}  // namespace apklayer
