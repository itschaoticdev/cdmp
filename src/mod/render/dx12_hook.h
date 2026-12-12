#pragma once
// In-game overlay: hooks the real DXGI swap chain (below NVIDIA Streamline /
// DLSS frame generation) and draws an ImGui frame on top of every present.
//
// The hooks patch the vtables of DXGI's swap chain class, found by creating a
// throwaway D3D12 device + swap chain. Nothing in the game's own code is
// patched. Any failure inside the render path disables the overlay instead of
// taking the game down.

#include <cstdint>
#include <string>

namespace cdmp::render {

// Called once per frame between ImGui::NewFrame() and ImGui::Render(), on the
// game's present thread. width/height are the back buffer size.
using DrawFn = void (*)(float width, float height);

bool install(DrawFn draw, bool warp_first = true);
// The probe device was the software (WARP) adapter.
bool used_warp();

struct Status {
    bool installed = false;
    bool disabled = false;          // turned off after an error
    uint64_t presents = 0;          // Present/Present1 calls seen
    uint64_t frames_drawn = 0;
    std::string queue_source;       // how we found the command queue
    std::string last_error;
};
Status status();
// Cheap reads for the freeze watch: Present calls so far, and the id of the thread making them (0 = none yet).
uint64_t presents();
uint32_t present_thread();
// The overlay's D3D12 device's GetDeviceRemovedReason() (S_OK = fine), or 1 when the overlay has no
// device. 12-12: Furkan's game crashed 18-23 s after the overlay went in, 3 times, with no fault:
// logged with the game's [Crash] line, it tells a GPU hang/removal (0x887A0005/6/7) from the rest.
long device_removed_reason();

}  // namespace cdmp::render
