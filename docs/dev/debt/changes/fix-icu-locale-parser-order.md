# libSceIcu

## add Functional

- [Separators and leftovers in locale IDs](../../../core/libs/prx/libSceIcu/LocaleCore.cpp) (libSceIcu) - `uloc_getScript`, `uloc_getCountry`, `uloc_getBaseName` and `uloc_canonicalize` read an ID in the order of [ICU 68.2](https://github.com/unicode-org/icu/blob/84e1f26ea77152936e70d53178a816dbfbf69989/icu4c/source/common/uloc.cpp#L1472-L1658): four letters are a script whatever character follows, anything else after them ends the ID, and an empty variant takes the text after `@`, so `no_@a=b` is `no__A=B`. ICU 78.1 drops a trailing separator instead and returns `no` and `no@a=b`, as `uloc_getName` does here; which one a console runs is unmeasured. Closes when: compared with a console.
