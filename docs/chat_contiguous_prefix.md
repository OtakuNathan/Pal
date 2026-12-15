# Opt-in Chat Completions contiguous committed wire

Apply after the Responses contiguous-prefix patch on Pal main
`4741e8b1110776f6c9edbd903eeee1c5e2dcf7d4`. Build with
`-DPAL_NATIVE_CHAT_CONTIGUOUS_PREFIX=ON` (default OFF). The Responses
option is independent. The follow-up adds no ABI bump beyond the
Responses patch; rebuild the native artifacts with matching headers.

The ordinary Resident Chat HTTP projection reuses the shared packer
for already closed chronological `messages` rows. The leading system
lane stays on its current path. `WireArray` still owns the last
mergeable item's seam, including already encoded content. Neither
packing nor advancing the wire prefix freezes an open closing bracket:
the next same-role user item can append to the existing array, and an
incompatible item causes the normal sealing logic to close it.

Only the implicit/no-explicit-marker path is enabled here (the typical
DeepSeek case). Explicit/hybrid Chat markers, non-resident input,
semantic Compact, and other provider shapes are not newly opted in.
An identical, compatible side-question prefix can use the packed bytes;
an older side snapshot can encode its exact original input without
replacing the resident cache. The scheduler and existing interrupt /
compact / side-question rules are untouched.

## Verification

Build the shapes-only profile, once with both arena options OFF and
once with them ON. Use the current shape runner to verify:

```sh
build-on/native_shape_image_offline_driver --chat-prefix openai_completion \
  build-off/pal_model_openai_completion.so baseline > /tmp/pal-chat-old.wire
build-on/native_shape_image_offline_driver --chat-prefix openai_completion \
  build-on/pal_model_openai_completion.so arena > /tmp/pal-chat-new.wire
cmp /tmp/pal-chat-old.wire /tmp/pal-chat-new.wire
```

The fixture sends a settled user-only tail plus a new user message and
requires their two content blocks to share one wire message. It then
tests a cancelled submitted draft and unchanged retry input, capacity
growth without invalidating prior request bytes, append within capacity,
a stable captured side prefix across a main update, and a replacement
cut with no old history. It captures at the finite HTTP port and reads
through the actual upload cursor. This is not a live DeepSeek test,
a complete Resident interrupt replay, or an end-to-end benchmark.
The Responses differential test can be rerun with `--responses-prefix
openai_response` and the corresponding modules after the shared-packer
refactor.
