# shader

## add Functional

- [Lanes written on some paths](../../../core/shader/recompiler/Optimization/src/ReadLaneEliminator.cpp) (shader recompiler) - not verified for the guest compiler: when only some of the paths to a `v_readlane_b32` run a `v_writelane_b32` of that lane, and these store one scalar, the read becomes that scalar on every path, so that a descriptor spilled this way can still be traced. On the other paths the console reads what the register held before: its first contents, or the result of an ordinary write that ran before the branch. A relative write with a computed index between such a write and the read is not checked at run time. An ordinary write that can run between one of these `v_writelane_b32` and the read ends the replacement.
