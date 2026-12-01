// SwitchTiming -- DEV-ONLY per-frame timing around a change in the number of rendered views.
//
// WHY. Going from one rendered view back to two (the Aim Frame closing) costs a long frame, and a
// frame interval alone cannot say WHO paid it: the game thread, the render thread or the GPU. Each
// presented frame gets one row: the present interval, the game thread's tick time, the render
// thread's interval (slate draw to slate draw), and the GPU's completion of that frame (a fence
// signalled on the game's queue at present). The rows from a few frames before each switch to a
// dozen after it are logged as one block.
//
// Compiled out of player builds: every function below is an empty stub there.

#pragma once

struct ID3D12Device;
struct ID3D12CommandQueue;

namespace halo {

// Register the render-thread slate callback. CALL ONCE FROM on_initialize (see cutscene_dump_register).
void switch_timing_register();

// Game thread, from the stereo view callback (so twice a frame, once per eye): the kind (1 one view, 0 two)
// the engine was just set up to render. A change arms the stack sampler (see SwitchTiming.cpp).
void switch_timing_note_setup(int kind);

// Game thread: around the engine tick.
void switch_timing_tick_begin();
void switch_timing_tick_end();

// Submit thread, once per presented frame (from inside xrEndFrame). `kind` is 1 for a frame drawn as one
// view, 0 for two; a change of kind is a switch. `frame` is the engine frame number being presented.
void switch_timing_present(ID3D12Device* device, ID3D12CommandQueue* queue, int kind, unsigned frame);

}   // namespace halo
