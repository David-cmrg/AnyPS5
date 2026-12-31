# libSceAgcDriver

## add Functional

- [Primitive restart of quad and rectangle lists](../../../core/libs/prx/libSceAgcDriver/Graphics/src/Draw.cpp) (libSceAgcDriver) - with `GE_MULTI_PRIM_IB_RESET_EN`, an all-ones index in an indexed quad list (type 19) or rectangle list (types 7 and 17) drops the primitive it interrupts and starts the next one, as for the other lists. For quads this follows Mesa's radeonsi, which sets the same bit for quad lists of an OpenGL draw with restart; for rectangles it is assumed. Neither is measured on a console. The driver reads the indices on the CPU and leaves out the dropped ones, so an indirect rectangle list with the bit also reads its records there (`IndirectDrawPath::FeatureGap`) and has the limits of that path. Patches (type 9) with the bit are still refused.
