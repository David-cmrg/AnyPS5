# libSceAgcDriver

## change [Stencil planes in guest memory]

- [Stencil planes in guest memory](../../../core/libs/prx/libSceAgcDriver/Graphics/src/DepthSurface.cpp) (libSceAgcDriver): the stencil plane of a single-sample surface with the 64 KiB Z swizzle is stored and reloaded as a whole plane, not in units. Binding the surface for a draw marks it drawn whether or not the draw writes stencil; a read that overlaps it stores it; a guest write collected when the surface is next bound or its stencil sampled reloads it unless a stencil clear is pending. Its layout is the depth plane's swizzle at one byte per texel, or `DB_STENCIL_INFO.SW_MODE` on a surface without a depth plane; beside a depth plane that field is ignored. The layout is not measured. PPSA05684 moves stencil between depth targets with buffer copies every frame.
