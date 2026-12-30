# relinker

## change values below RSP reached through any other register are not seen

- In a red-zone leaf without a frame pointer, `--frame-red-zone` lowers RSP after the prologue by the deepest displacement below RSP, rounded up to 16, and moves every RSP operand by the same amount ([framer](../../../core/relinker/codegen/src/x86/RedZoneFramer.cpp)). A leaf that takes the address of a slot below RSP, or uses an RSP operand with an index register, is lowered by the whole 128 bytes, since a pointer or an index can reach deeper than any displacement. Leaves with a frame pointer are lowered by 128 bytes. A leaf that sets its frame pointer after other instructions, as GCC schedules it, is relocated or guarded instead of framed in place; values below RSP reached through any other register are not seen. Inside a moved frame the CFA rules of the guest's unwind tables are off by the shift.
