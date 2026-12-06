/* --bench FILE [component]: a timed decode through the real AIDL store, for the copy cost per frame (docs: tests/vm/codec2-bench.py).
 * FILE is the reorder probe's A264 format with any number of access units ("A264", width, height, count; per unit: size, pts, bytes; LE);
 * up to 12 works in flight, every output dropped at once. Prints the wall time and frames; the component prints its own copy times. */
#pragma once
#include "DecodeProbe.h"
#include <android/binder_manager.h>
#include <vector>
namespace apklayer {
inline int benchProbe(const char *path, const char *component) {
    if (__builtin_available(android 31, *)) {
        ndk::SpAIBinder binder(AServiceManager_waitForService("android.hardware.media.c2.IComponentStore/apklayer"));
        if (!binder.get()) return 1;
    } else return 1;
    std::unique_ptr<FILE, decltype(&fclose)> file(fopen(path, "rb"), fclose);
    uint8_t header[12];
    if (!file || fread(header, 1, 12, file.get()) != 12 || memcmp(header, "A264", 4)) return 1;
    unsigned width = readLE(header + 4, 2), height = readLE(header + 6, 2), count = readLE(header + 8, 4);
    auto client = android::Codec2Client::CreateFromService("apklayer");
    auto listener = std::make_shared<ProbeListener>();
    std::shared_ptr<android::Codec2Client::Component> codec;
    if (!client || client->createComponent(component, listener, &codec) != C2_OK) return 1;
    C2StreamPictureSizeInfo::output size(0u, width, height);
    std::vector<std::unique_ptr<C2SettingResult>> failures;
    if (codec->config({&size}, C2_MAY_BLOCK, &failures) != C2_OK || codec->start() != C2_OK) return 1;
    struct Stop { std::shared_ptr<android::Codec2Client::Component> codec; ~Stop() { codec->stop(); codec->release(); } } stop{codec};
    auto allocator = std::make_shared<android::C2AllocatorBlob>(C2AllocatorStore::PLATFORM_START + 10);
    C2BasicLinearBlockPool pool(allocator);
    auto t0 = std::chrono::steady_clock::now();
    unsigned queued = 0, pictures = 0;
    bool eos = false;
    while (!eos) {
        while (queued < count && queued - pictures < 12) {
            uint8_t packet[12];
            if (fread(packet, 1, 12, file.get()) != 12) return 1;
            unsigned bytes = readLE(packet, 4);
            if (!bytes || bytes > 8 * 1024 * 1024) return 1;
            std::shared_ptr<C2LinearBlock> block;
            if (pool.fetchLinearBlock(bytes, {C2MemoryUsage::CPU_READ, C2MemoryUsage::CPU_WRITE}, &block) != C2_OK) return 1;
            {
                C2WriteView view = block->map().get();
                if (view.error() || fread(view.data(), 1, bytes, file.get()) != bytes) return 1;
            }
            auto work = std::make_unique<C2Work>();
            work->input.ordinal.frameIndex = queued; work->input.ordinal.timestamp = readLE(packet + 4, 8);
            work->input.flags = queued + 1 == count ? C2FrameData::FLAG_END_OF_STREAM : C2FrameData::flags_t(0);
            work->input.buffers.push_back(C2Buffer::CreateLinearBuffer(block->share(0, bytes, C2Fence())));
            work->worklets.emplace_back(new C2Worklet);
            std::list<std::unique_ptr<C2Work>> one;
            one.push_back(std::move(work));
            if (codec->queue(&one) != C2_OK) return 1;
            queued++;
        }
        std::unique_lock lock(listener->mutex);
        if (!listener->ready.wait_for(lock, std::chrono::seconds(2), [&] { return listener->error || !listener->done.empty(); }) || listener->error) {
            fprintf(stderr, "codec2: FAIL bench stalled after %u of %u pictures\n", pictures, count); return 1;
        }
        auto work = std::move(listener->done.front()); listener->done.pop_front(); lock.unlock();
        if (work->result != C2_OK) { fprintf(stderr, "codec2: FAIL bench result %d\n", work->result); return 1; }
        const auto& out = work->worklets.front()->output;
        eos = out.flags & C2FrameData::FLAG_END_OF_STREAM;
        if (!out.buffers.empty()) pictures++;
    }
    long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    fprintf(stderr, "codec2: BENCH %s %ux%u %u pictures in %lld ms\n", component, width, height, pictures, ms);
    return pictures == count ? 0 : 1;
}
}
