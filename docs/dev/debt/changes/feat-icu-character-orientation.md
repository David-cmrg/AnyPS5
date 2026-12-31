# libSceIcu

## add Functional

- [Character layout orientation](../../../core/libs/prx/libSceIcu/RightToLeft.cpp) (libSceIcu) - `uloc_getCharacterOrientation` is not compared with a console. It takes the first letter of the `layout/characters` string through the lookup of `uloc_getLineOrientation`, so it reports ICU's fallback and default warnings and the bundled ICU 78.1 data decides: `ar_Latn`, `dv` and `en_Arab` have no locale of their own there and get the left-to-right of `root`. With the ICU 68.2 data, `ar_Latn` and `he_Latn` fall back to `ar` and `he` and are right-to-left. A language longer than 11 letters is an illegal argument as in ICU 78.1, where ICU 68.2 falls back to `root`. A null status returns `ULOC_LAYOUT_UNKNOWN`; ICU dereferences it. Closes when: compared with a console.

## remove pMLs993oHk0
