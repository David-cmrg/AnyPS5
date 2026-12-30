# relinker

## change [Windows executable exports]

- [Windows executable exports](../../../core/relinker/elfpatcher/src/windows/WindowsExportBuilder.cpp) omit absolute ELF symbols, as the guest-module writer does: a PE export RVA cannot represent an arbitrary absolute value. Dynamic lookup of those symbols remains unsupported.

## add Functional

- [Executable exports](../../../core/relinker/relinker/src/pipeline/RelinkerPipeline.cpp) of an executable with `DT_OS_SYMTABSZ` keep a plain name, one without `#` qualifiers, on Linux, where the host loader searches the executable before host libraries. Executables that declare their exports through `DT_HASH` or `DT_GNU_HASH` alone get the `#guest` suffix instead; one with neither, or with `PT_SCE_DYNLIBDATA` and no `DT_OS_SYMTABSZ`, has none of its exports kept. In the hash-only case a symbol with GNU unique binding, which GCC gives inline variables and the statics of inline functions, is reported and left out, so a module cannot import it.
