#pragma once

// The course surfaces' classes for the wheel effects (TyreSmoke, VolumetricSpray): the Env0 class records at
// 0x4D0 + 0x44 x class.

namespace gt3r::race {

// Surface index -> class: 0, 1, 7..11 tarmac (0); 2 grass; 3 gravel; 4 sand; 5 dirt; 6, 12+ wet (5).
inline int surface_class(int s) {
    if (s == 2) return 1;
    if (s == 3) return 2;
    if (s == 4) return 3;
    if (s == 5) return 4;
    if (s == 6 || s >= 12) return 5;
    return 0;
}

} // namespace gt3r::race
