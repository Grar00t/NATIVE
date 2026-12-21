#ifndef NATIVE_ERR_H
#define NATIVE_ERR_H

typedef enum pe_err {
    ERR_OK = 0,
    ERR_TOO_SMALL,
    ERR_BAD_DOS_MAGIC,
    ERR_BAD_PE_SIG,
    ERR_UNSUPPORTED_MACHINE,
    ERR_NOT_PE32PLUS,
    ERR_MISSING_DIRECTORY,
    ERR_BAD_RVA,
    ERR_BAD_SECTION,
    ERR_IMPORT_UNRESOLVED,
    ERR_UNSUPPORTED_RELOC_TYPE,
    ERR_POOL_EXHAUSTED,
    ERR_MISALIGNED,
    ERR_INVALID_ARG,
    ERR_DELTA_OVERFLOW,
    ERR_MISSING_TERMINATOR,
    ERR_MODULE_NOT_FOUND,     /* no provider or built-in table has the DLL */
    ERR_EXPORT_NOT_FOUND,     /* the DLL has no such name or ordinal */
    ERR_FORWARDER_LOOP,       /* export forwarders chain deeper than the limit */
    ERR_TOO_MANY_MODULES,     /* the module set is full */
    ERR_DLL_INIT_FAILED,      /* a DllMain returned FALSE on process attach */
    ERR_BAD_TLS,              /* the TLS directory is malformed */
    ERR_BAD_UNWIND,           /* unwind data or a stack read is out of range */
    ERR_NO_FUNCTION_ENTRY,    /* the address has no .pdata entry */
    ERR_PROTECT_FAILED        /* page-protection backend rejected a range */
} pe_err_t;

#endif /* NATIVE_ERR_H */
