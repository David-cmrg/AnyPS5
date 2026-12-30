# relinker

## add Functional

- A `PT_GNU_EH_FRAME` header with all three encodings omitted (`01 ff ff ff`), as [ps5link](https://github.com/Rufidj/ps5link-sdk) writes into every title, counts as [no header](../../../core/relinker/relinker/src/parsing/ElfReader.cpp), and so does one at address 0 that an fSELF [does not store](../../../core/relinker/relinker/src/parsing/Self/SelfSegmentLayout.cpp). The module information calls then return 0 for its address and size; what a console returns for a header outside every loaded segment is not measured. A header with only some encodings omitted is still refused.
