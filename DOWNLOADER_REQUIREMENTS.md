# Downloader requirements

- A `Session` starts processing when added. It owns one or more root URLs and a queue of URLs to process.
- `session.queueFollow(url)` adds work to the current session. A duplicate returns `already_explored` and keeps the
  original entry and its request data.
- Normalize every URL on entry, before matching or any other use. This includes roots, follows, redirects, and restored
  URLs.
- Normalization sorts query parameters by name by default and preserves the order of repeated names. Keep ephemeral
  parameters in the normalized URL by default.
- Use the normalized URL for matching and dispatch. Store it unchanged in the database, including any ephemeral
  parameters it contains.
- Keep original request data when fetching requires it, such as a signed query.
- Use a separate comparison key for session deduplication and database identity lookup. Omit parameters marked ephemeral
  from the key.
- For a matched URL class, keep only query parameters declared for the matching route in the comparison key. For
  Gelbooru, ignore `tags` on post URLs and keep it on tag searches.
- With no matching URL class, apply only basic normalization. Keep all query parameters and the fragment for storage and
  comparison.
- Let parser URL classes define normalization, comparison, matching, and dispatch rules.
- Preserve fragments in comparison keys by default. MEGA links with different keys are distinct URLs.
- The downloader owns worker admission and shutdown across sessions.
- Compile every parser at application startup and keep the compiled code in memory.
- Create a unique instance of each parser per session. Reuse it for that session's URLs.
- Run one JavaScript task at a time per QuickJS runtime. When a task awaits, the same parser instance can run other
  ready tasks, including the child it awaits.
- Honor the saved parser. Otherwise, match or discover one.
- Queue URLs even when no parser is known yet. If processing yields no import because the URL is unsupported, return a
  no-import outcome.
- Keep entries pending if their saved parser or route is unavailable. Report why.
- `session.queueFollow(url)` queues the child immediately, including when the caller skips the await.
- `await session.queueFollow(url)` suspends the parent until the child finishes, then returns its outcome and imports.
  Allocate completion wait state only when awaited.
- Await known same-site follows when the parent needs the result, such as a Gelbooru search following a Gelbooru post.
  Queue other follows without awaiting them.
- Track completion per URL task so each task can finish while unrelated work is pending.
- Include each committed import's record ID and whether it was new or already present. Keep committed imports in the
  result if the child later fails.
- Each result covers the child invocation. Further follows return their own results.
- Keep one application-wide `Host` per hostname. It owns the rate limits and settings shared by all downloader
  instances, sessions, and parsers.
- Buffer bodies independently of parser reads. Start at 128 KiB and double capacity as needed. Spill at 16 MiB.
- Shrink completed in-memory bodies to fit the received bytes.
- Reserve spool space in 64 MiB extents and write up to 1 MiB per operation.
- Keep the full body from byte zero. `response.blob()` exposes the completed file for import without another request.
- `img4.gelbooru.com` and `gelbooru.com` are separate hosts. Each can allow one request per second independently.
- Drain pending follow submissions before saving the queue. Preserve accepted follows if the parent fails.
- Report parser failures. Automatic retries are out of scope.
- On shutdown, stop external submissions and ordinary queue claims together.
- Drain running parsers and their native work. Resume queued children as soon as a parser awaits them. Leave other
  follows pending and report running invocations.
- During shutdown, defer requests waiting on a host cooldown and save their unfinished invocations for replay.
- Commit server session changes, URL submissions, and record associations to PostgreSQL during operation. Keep the
  normalized URL, original request URL, comparison key, inherited tags, and selected parser, URL class, and site origin.
- Restore pending work in queue order and requeue interrupted invocations before starting workers. Completed URLs stay
  in
  the history for deduplication. Replayed invocations start from the beginning of the URL and retain saved imports.
- Save host cooldown deadlines, backoff, and recent request starts on orderly shutdown. Restore host limits before
  starting workers and count time spent offline toward cooldowns. Report save failures.
- QuickJS checkpoints and snapshots are out of scope.
- Integration checks. An awaited follow chain completes in a shared parser instance. Shutdown drains awaited children
  and restores other follows with their tags.

```js
const result = await session.queueFollow(url);
```
