# Native secret envelope mechanism

The existing deployment secret store and the offline Python control tools
must remain interoperable. The native envelope codec implements the
[Fernet v0x80 format](https://github.com/fernet/spec/blob/master/Spec.md)
using OpenSSL's authenticated MAC, random IV and padded AES-CBC operations.
It validates the complete authenticated token before decrypting; invalid
version/encoding, invalid MAC and invalid ciphertext are distinct from
successful empty plaintext. It never returns secret material on failure.
The key is a unique, move-only owner with best-effort explicit cleansing
of its local buffers; this is not a claim that all callers, third-party
allocators or OS memory are erased.

This is a provider-neutral local storage mechanism. It has no OAuth,
request, model or endpoint knowledge. No live secret record is accessed by
its tests. The real file lock/transaction owner and model-specific access
policy are subsequent integration stages.
