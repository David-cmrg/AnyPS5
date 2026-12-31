# libSceAgcDriver

## change [10_11_11 unorm blending]

- [10_11_11 unorm blending](../../../core/libs/prx/libSceAgcDriver/Graphics/src/State.cpp) (libSceAgcDriver) - console clamp and rounding unverified: source color and alpha clamp to [0, 1], NaN to 0; the pixel-interlock merge blends in fp32 and packs the result once, nearest-even, or truncating as an unblended export does when `CB_COLOR_INFO.ROUND_MODE` is set. That the blender's result follows `ROUND_MODE` is assumed: only unblended exports were measured. A truncating target's stored value is loaded as the float above it, so a blend that keeps the value does not lose a step. BLEND_CLAMP is required.

## change [Color logic operations]

- [Color logic operations](../../../core/libs/prx/libSceAgcDriver/Graphics/src/State.cpp) (libSceAgcDriver): `CB_COLOR_CONTROL.ROP3` accepts the 28 codes of the source and destination form (`pqrspqrs`) or the brush and destination form (`pqpqrsrs`, the brush is the shader color), as the R6xx 3D register reference describes the field and Mesa's `gfx10.json` `ROP3` enum lists. A code that combines source and brush, which the console emulates in software, throws. So does an operation other than COPY on a float, signed normalized, sRGB, 5_6_5 or 1_5_5_5 target, together with blending, or on a write that skips channels of a packed 4_4_4_4, 10_10_10_2, 10_11_11 or 11_11_10 target.
