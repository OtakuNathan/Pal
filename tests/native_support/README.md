# Native comparison fixtures

The optional demo and independent Python reference use the same immutable
[corpus packages](corpus/packages/) and [evidence contracts](contracts/).
The Python effect adapter is in [edge](edge/) and the independent child
is in [reference](reference/). These fixtures stay outside the installed
package and the resident's import path.

For the original Python host, use a clean separate checkout of `legacy`
at `27874658`. Set `PAL_NATIVE_LEGACY_ORACLE_ROOT` for the reference-child
test or `PAL_NATIVE_CATALOGUE_LEGACY_ROOT` for catalogue comparisons.
The [native build guide](../../src/README.md) covers the optional demo.
