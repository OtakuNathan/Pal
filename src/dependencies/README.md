# Reproducible native dependency inputs

These are the approved source pins for the current resident candidate, not
automatic network fetches:

| Input | Revision |
| --- | --- |
| Flux Foundry | 08300b3fc7240a810651549ecfa4fa898b99f027 |
| Jacquard (smgen) | 1a5176486bb1bb6396ec03733e823d937f370933 |
| Portal | 18a6752d07e89c9ef96e1b1076dff4e148371c1f |
| Lease (native owner-cell access and frozen IR read authority) | f99738a73fdfef0fcd3684b6e63e746273283345 |
| CCTZ v2.4 (system IANA calendar) | 981dc6b192121ebbae8431c26069cadbb86b5930 |

Use clean local source exports. The Portal pin now carries the Python
ownership/converter boundary upstream: strict `bool` conversion, the raw
`PyObject*` result that transfers one new reference, and the typed RPC/wire
integer codec. Earlier candidates applied that boundary as a private two-file
patch to Portal 7ae55b01; Portal 63c17a7 contains the equivalent implementation
and the local patch copy has been removed. Do not overwrite the user's working
Portal/FF/Jacquard/Lease trees.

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


Native history-payload and independent owner builds require PCRE2-8
development headers/library for the detached archive text masker.
The tested local version is 10.46; Debian supplies `libpcre2-dev` and
Homebrew supplies `pcre2`. CMake accepts explicit
`PAL_NATIVE_PCRE2_INCLUDE_DIR` and `PAL_NATIVE_PCRE2_LIBRARY` paths;
the native wheel builder forwards these overrides. The library is
system-provided, not vendored or downloaded. Minimal live builds
without native history payload, and shapes-only builds, do not require
it. The build-time generator uses the selected Python >=3.11
interpreter to emit exact whitespace, alphanumeric and decimal
character-class ranges for the portable redaction oracle; it requires
only Python's standard library. Native masking does not initialize
Python at runtime.
