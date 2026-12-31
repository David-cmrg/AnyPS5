# libSceAgcDriver

## change [Covered-centroid raster state]

- [Covered-centroid raster state](../../../core/libs/prx/libSceAgcDriver/Graphics/src/State.cpp) (libSceAgcDriver) - centroid inputs of a multisampled draw are read at Vulkan's centroid, a position of the host's choice inside the pixel and the primitive, so `PA_SC_AA_CONFIG.COVERED_CENTROID_IS_CENTER` (bit 29, [PS5_Mesa GFX10.3 registers](https://github.com/mihawk-99/PS5_Mesa/blob/0b2d6d1a61d9bbf89cf8beb88a696144f67c61f8/src/amd/registers/gfx103.json)) and `PA_SC_CENTROID_PRIORITY` are accepted and not read. [RADV](https://github.com/mihawk-99/PS5_Mesa/blob/0b2d6d1a61d9bbf89cf8beb88a696144f67c61f8/src/amd/vulkan/radv_cmd_buffer.c#L13280) sets the bit for every multisampled draw from GFX10.3 on. The console's position in a fully covered pixel with the bit clear, and the covered sample it takes in a partly covered one, are not measured.

# shader

## add Functional

- [PERSP_CENTROID and LINEAR_CENTROID](../../../core/shader/recompiler/Translation/src/InstructionTranslator.cpp) (recompiler) are interpolated with `InterpolateAtCentroid` in a draw whose samples are not all at the pixel centre, else at the host's default position. An attribute read at the centroid and at another position is interpolated from its vertices. What the console returns in a shader it iterates per sample is not measured; there Vulkan's centroid lies inside the primitive too, but not at a defined sample. Without the device's `sampleRateShading`, and with MoltenVK's barycentric built-ins in a shader the host interpolates completely, the pairs keep the default position, the pixel centre once per pixel, which can lie outside the primitive.
