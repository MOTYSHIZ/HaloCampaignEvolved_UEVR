// TransientHeapHold -- keep the engine's transient GPU memory while the Aim Frame renders one view.
//
// WHY. UE's D3D12 RHI allocates the per-frame (transient) render targets out of large backing heaps, and
// frees a heap after 16 frames unused (RHI.TransientAllocator.GarbageCollectLatency). One rendered view
// needs less of that memory than two, so a heap goes unused while the Aim Frame is up, is freed, and the
// first two-view frame afterwards creates a new one -- an ID3D12Device::CreateHeap of 128 MB or more on
// the render thread. Measured on the Meta XR Simulator (2026-12-01): about 25 ms of render-thread time on
// that frame, seen by stack sampling as FRDGBuilder::Execute -> the transient allocator -> CreateHeap
// ("TransientResourceAllocator Backing Heap"). With the latency raised at startup the hitch was gone.
//
// HOW. The console variable is read only once, when the heap cache is created at game start, long before
// injection, so setting it later does nothing. The plugin raises the cache's own copy instead, and only
// while one view is being rendered (plus a short tail after two resume), so normal play keeps the
// engine's memory behaviour:
//   1. Find the cache's vtable WITHOUT a constant: the UTF-16 debug name above -> the one instruction that
//      references it -> the function holding it (FD3D12TransientHeapCache::CreateHeap, with the heap's
//      constructor inlined) -> the one 8-byte slot in read-only data that points at that function. The
//      slot before it is GarbageCollect, called once a frame on the heap cache.
//   2. Swap that slot for one frame to learn the cache object's address, then put it back.
//   3. Check the object before writing anything: its vtable must be the one found, and its settings block
//      must hold plausible values (a power-of-two heap size, 64 KB alignment, small cache sizes). Any
//      mismatch: nothing is written, the hitch stays, and the log says why.
// Runs on whichever store build is loaded; on one whose layout differs it fails closed as above.

#pragma once

namespace halo {

// Start finding the heap cache (a background thread, once per session). Cheap to call every tick.
void transient_heap_hold_prepare();

// Game thread, every tick. `hold` = the engine is being asked for one view. While true, unused transient
// heaps are kept; once false, the engine's own latency comes back after a short tail.
void transient_heap_hold_tick(bool hold);

// Plugin shutdown: put the vtable slot back if it is still swapped.
void transient_heap_hold_shutdown();

}   // namespace halo
