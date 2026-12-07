# Reproducible native dependency inputs

These are the approved source pins for the current resident candidate, not
automatic network fetches:

| Input | Revision |
| --- | --- |
| Flux Foundry | eedb15cf081ad10570c7ae20da86d9d848deaf67 |
| Jacquard (smgen) | d5296bb0dff255f929968d741efe7b69e44f3f0c |
| Portal | 7ae55b01a82ee6acb0fe97ef1990abd32b1d30e0 |
| Lease (native owner-cell access and frozen IR read authority) | ae70c326c767a299570a26b8e49def6907d7b3a2 |
| CCTZ v2.4 (system IANA calendar) | 981dc6b192121ebbae8431c26069cadbb86b5930 |

Use clean local source exports. The previous native candidate used a local
Portal Python ownership/converter extension. The exact two-file patch it
requires is preserved in `portal-python-boundary.patch` (SHA-256
`9a9d344a1c3782506ed02d777af83802fc452120dfd1dc2fd23c079aa10318c0`).
Apply it to a **private clean copy** at the Portal pin, or verify an upstream
commit contains the equivalent implementation. Do not overwrite the user's
working Portal/FF/Lease trees. Portal converter extensions are not provider
business logic.

The first Linux AArch64 HTTP continuation uses GCC 14.2, CPython 3.13,
libuv 1.50, OpenSSL 3.5, libcurl 8.14.1 with OpenSSL and asynchronous DNS, and
nlohmann/json 3.11.3. libcurl/nlohmann development packages were privately
extracted, not system-installed. All live native wheels, including those without HTTP or IR, require
libuv, nlohmann/json 3.11+ and OpenSSL Crypto development headers/libraries for the mapped journal and snapshot
owner's secure random identity, incremental digest, and file effects.
On a new machine supply equivalent
development dependencies, re-run the build and tests, and record the actual
architecture, compiler and runtime library versions. Do not reuse AArch64
binaries on x86_64. This is not a claim that the new platform has been tested.


Full resident and live builds also require a verified local
`PAL_NATIVE_CCTZ_SOURCE_DIR` export of the CCTZ v2.4 pin
([upstream](https://github.com/google/cctz/tree/981dc6b192121ebbae8431c26069cadbb86b5930)).
Pal builds only its upstream library translation units as a private PIC
static archive with exceptions disabled on GNU/Clang. It does not fetch
sources or build CCTZ tools/tests. The applicable Apache 2.0 license is
included in `licenses/CCTZ-LICENSE.txt` and the distribution metadata.
CCTZ loads the system IANA zoneinfo data (normally
`/usr/share/zoneinfo`, or the process' explicit `TZDIR`); parity with
Python's ZoneInfo assumes the same timezone database. Invalid or
synthetic timezone identifiers refuse instead of silently falling back
to UTC. No CCTZ input is needed for the independent shapes-only profile.
