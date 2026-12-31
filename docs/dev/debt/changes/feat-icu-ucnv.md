# libSceIcu

## add Functional

- [Converters](../../../core/libs/prx/libSceIcu/Converter.cpp) are unverified on a console and use the alias and conversion tables of the bundled ICU 78.1 data, not the console's, so names and mappings can differ from ICU 68. `ucnv_getCCSID` returns what ICU returns with success, such as 0 for UTF-7 and GBK. A name without a converter gives a null result with `U_FILE_ACCESS_ERROR`, as in ICU. The exports throw for a null (default) name and for a non-ASCII `ucnv_openU` name. Behaviour is ICU 78.1's: `UBool` results are 0 or 1. The callback getters and the `ucnv_cb*` writers except `ucnv_cbFromUWriteSub` throw. The source and target ranges go to ICU unchecked. Closes when: compared with the console and the default converter is known.

## remove | `ucnv_close` | `JTIHqYZFMQE` |

## remove | `ucnv_convertEx` | `lPKKDtEmEgM` |

## remove | `ucnv_fromUnicode` | `6ZIjQAWKeRs` |

## remove | `ucnv_getName` | `7pCOClUrUmM` |

## remove | `ucnv_open` | `AKenFQbXGE0` |

## remove | `ucnv_reset` | `5O8bmW45o0U` |

## remove | `ucnv_setFallback` | `iEe61PaW1pg` |

## remove | `ucnv_setSubstChars` | `Ku0Rs703XaI` |

## remove | `ucnv_toUChars` | `LvSzmTZ0Mss` |

## remove | `ucnv_toUnicode` | `O1eMKYxVlTs` |
