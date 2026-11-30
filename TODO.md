# Downloader review follow-ups

- Preserve every pending URL, its tags, and its original comparison key when restoring a session after parser rules
  change.
- Use a shared dispatch decision for standalone and session downloads. Recognized pages with no executable parser, such
  as X status pages, must skip the tester's direct-file fallback.
- Read typed-array buffer, offset, and length from QuickJS internal slots. Use the original DataView accessors and use
  native typed-array classification in `crypto.getRandomValues`.
- Make the QuickJS runtime deleter safe when `JS_NewRuntime` returns null.
- Handle partial io_uring mapping failures and fall back to synchronous I/O. The linked liburing initialization API can
  handle cleanup.
- Share query normalization between the downloader and server, including the handling of a bare trailing `?`.

# Other shit

- Sort tags before insertion to allow for ON CONFLICT DO SELECT to not run into deadlocks
- Sort other things that need the previous