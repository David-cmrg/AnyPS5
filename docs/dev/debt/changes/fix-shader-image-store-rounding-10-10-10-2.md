# shader

## add Functional

- [Normalized image stores](../../../core/shader/recompiler/SpirvBackend/src/SpirvImageEmitter.cpp) round to nearest even in the shader and store NaN as 0 for `10_10_10_2_UNORM` and for `8_SRGB`, `8_8_SRGB` and `8_8_8_8_SRGB`, which are stored through their UNORM twins, as they do for formats whose channels share one width. The rule is taken from `2_10_10_10_UNORM`, the same widths in the other order, as measured on RDNA2 (gfx1036, see Unsigned packed32 images); these four codes are not measured, nor is the PS5's gfx1013. A store through an image table is not rounded in the shader, since its module does not read the entry's format, so the device picks the code of a value between two levels and what a NaN stores.
