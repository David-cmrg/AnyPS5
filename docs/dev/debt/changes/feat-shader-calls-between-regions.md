# shader

## change Static scalar call link pairs

- [Static scalar call link pairs](../../../core/shader/recompiler/ControlFlow/src/GraphBuilder.cpp) each serve one call, or several calls whose regions are disjoint, each call closed by the first return reading the pair after its target. Regions must nest or be disjoint. Control may leave a region by a jump or by a call into another region, which must leave the link pairs of every call still open alone; only its own call may enter it. Recursion, other shared links, escaping link values (including overlapping tuples and resource descriptors), invalid targets, interleaved regions, other branches or fall-through into a region, relative SGPR reads and dynamic `s_setpc_b64` in a program with calls throw. The analysis checks all decoded instructions, including unreachable code. Arbitrary indirect calls and general call frames are not implemented.
