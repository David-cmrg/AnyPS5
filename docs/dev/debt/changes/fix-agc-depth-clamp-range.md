# libSceAgcDriver

## change [Viewport depth range remap]

- [Viewport depth range remap](../../../core/libs/prx/libSceAgcDriver/Graphics/src/State.cpp) (libSceAgcDriver) - mesh draws with a viewport depth range outside [0, 1] still throw on devices without `VK_EXT_depth_range_unrestricted`, including combined tessellation and geometry draws. The vertex and tessellation fallback clips `PA_SC_VPORT_ZMIN/ZMAX` to [0, 1], so a negative depth on a float target is stored as 0: Minecraft PPSA17221 requests [-1, 1], which a later test or read at 0 can distinguish. The fallback needs depth clamping and two free components out of the eight combined clip/cull distances, and still clips at the near and far plane in a draw that turns depth clipping off. Console clamp/bias ordering remains unmeasured.

## change [Depth clear draws]

- [Depth clear draws](../../../core/libs/prx/libSceAgcDriver/Graphics/src/State.cpp) (AGC driver) - a draw with `DB_RENDER_CONTROL.DEPTH_CLEAR_ENABLE` is taken to write `DB_DEPTH_CLEAR` to every pixel it covers whatever the depth test, depth bounds and depth bias say: it is drawn with an always-passing depth write and the viewport depth range pinned to the clear value. A depth its pixel shader exports is ignored. The draw is rasterized as submitted, so its coverage is the draw's own. Whether the DB still applies the depth test or HiZ to such a draw is not measured.

## add Functional

- [Depth clamp range](../../../core/libs/prx/libSceAgcDriver/Graphics/src/State.cpp) (libSceAgcDriver) - without depth clipping the console clamps depth to `PA_SC_VPORT_ZMIN/ZMAX`; Vulkan clamps to the depth range of the viewport transform. A draw that exports depth uses the console's range, unless its pixel shader also reads depth, declares a conservative export or tests early. Every other draw whose two ranges differ is clamped to the transform's range, with one message per run; `VK_EXT_depth_clamp_control` could set the range, but no device here offers it to test. With `DB_RENDER_OVERRIDE.DISABLE_VIEWPORT_CLAMP` neither clip nor clamp is set, which needs `VK_EXT_depth_clip_enable`; without it the transform's range clamps. Vulkan leaves depth outside that range undefined without `depthClampZeroOne`, and the driver relies on it being stored as it is. With depth clipping, a clamp range narrower than the transform's is ignored.
