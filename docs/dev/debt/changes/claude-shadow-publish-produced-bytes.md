# libSceAgcDriver

## add Functional

- [Unit shadow publish range](../../../core/libs/prx/libSceAgcDriver/Graphics/src/UnitShadow.cpp) (libSceAgcDriver) - a publish copies, for each 64 KiB unit, only the byte spans that write-backs retiled into the unit since its last publish. Slab bytes outside those spans (seeded from the import, or left by an earlier retile) are not copied, so after a publish the slab and the import agree only inside the spans. After a store into the unit from elsewhere, its 4 KiB pages without such a store are copied and the retiled bytes on the other pages are dropped, also where the store changed only part of a page. A unit is still dropped whole when the store went through another address of the memory, when the title stores into it while a shader writes to the slab through addresses, and when an unmap or an unwatched page leaves the stored pages unknown.
