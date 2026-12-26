# Bundled parsers and SDK 2

Each executable parser exports its URL classes and a default class decorated with `@parser`.
Discord and Twitter only supply URL policies. Their page patterns keep the host from treating recognized pages as files.

## Writing a readable parser

Start with [HyShare](premade/hyshare/index.ts) for a gallery that follows posts and imports files.
Its [API module](premade/hyshare/api.ts) shows how to build the URL, fetch the response and validate the data.

Give each site operation a named function. Keep its URL, query parameters and response format together.
For example, [Gelbooru](premade/gelbooru/api.ts) requests XML for notes and JSON for posts. Each function
shows that choice directly. Repeating a few query fields is fine when it makes a request easier to understand.

Keep request handling, validation and import logic in each parser. Keep the SDK minimal.
Give intermediate results names when they separate a request, validation, metadata preparation or import.
Keep SDK calls visible in the generator so a reader can follow what gets queued.

## Generator parameters

Define parameters in a data-only class in `routes.ts`. Decorate every public field with `@parameter`.
The SDK constructs the class to collect validation rules and defaults for the host. A generator with
no parameters uses an empty class, as in [MEGA](premade/mega/routes.ts).

```ts
export class PostParams {
	@parameter({name: "Post ID", type: "integer", minimum: 1})
	id!: number;
}
```

Pass the class to `@generator` and use it directly as the input type in `index.ts`.

```ts
@generator("post", PostParams)
async
post(input
:
GeneratorInput<PostParams>, session
:
Session
):
Promise < void > {
	const id = input.params.id;
	// Fetch and import the post.
}
```

For a field that may be absent, use `optional: true` and a declaration such as `tags?: string`.
An initializer such as `locale = "en"` supplies a default. The host validates patterns and integer
bounds before calling the generator. Use `BoundURLClass<"search" | "post">` to check route names.

## Migrating a parser

- Replace parameter objects with decorated classes. Validate remote responses separately.
- Declare each option default in `@option` and use an accessor such as `accessor followSource!: boolean`.
  Call `applyOptions(this, site.options)` once after initialization when a parser has configurable options.
- Use `fetch` and check `response.ok`. Consume the body or cancel it on failure. Keep site-specific response
  decoding in `api.ts`. Use `session.delay` for timed retries and `session.urlInfo` for URL state.
- Call `queueFollow(url)` for routing. Supply `{url, tags}` when forwarding tags.
  Use `session.import({url, referer}, metadata)` for host downloads. Set `postUrl` to the source post.
  Staged imports remain available when bytes need processing before import.

## Caching lookups

Cache data that a parser can fetch again. Losing a cache entry should cost an extra lookup.
If losing a value changes which posts the next run processes, keep it in `session.subscription.checkpoint`.

Use `session.kv` for lookups shared across the parser's sessions. [Gelbooru](premade/gelbooru/tags.ts)
caches tag types by site and tag name so different subscriptions and manual downloads can reuse them.
This in-memory cache defaults to a one-day lifetime. Each hit restarts the entry's lifetime.

## Unavailable items

When the site confirms an item is gone, throw `session.unavailable(reason)` from its parser.
The host records the reason on that item. It counts as finished, allows subscription progress to
advance and can be retried manually. A failed sibling will not cause another automatic attempt.

```ts
if (error instanceof PixivHttpError && (error.status === 404 || error.status === 410)) {
	throw session.unavailable(`Pixiv artwork ${id} no longer exists`);
}
throw error;
```

Check any fallback lookup first. Let authentication failures, rate limits and temporary errors propagate.
Use `session.subscription.dead(reason)` only when the subscription itself should stop checking.

## Subscription progress

A URL import resolves when the host accepts it. Collect submission errors in the import loop so each sibling gets a
turn.
Use `status()` when a parser needs a download result or needs to limit outstanding work.
The server records each child outcome independently.

Only the root generator receives `session.subscription`. It owns the checkpoint, the previous
successful run's start time (`last_run`) and the `dead(reason)` signal. Manual downloads and all
descendants have no subscription context, even when a followed URL uses the same parser.

For example, a Gelbooru search can follow a Pixiv artwork that imports two images. Only the
Gelbooru search sees `session.subscription`. Both images still count toward the run's outcome.

Initial and forced syncs start with an empty checkpoint. Incremental checks read the last saved
JSON object. The snapshot in `subscription.checkpoint` stays fixed for this invocation.

```ts
if (session.subscription) {
	await session.subscription.setCheckpoint({newestPostId: String(newest)});
}
```

Each call replaces the stored object immediately. Before saving, await the status of direct imports
and keep the previous checkpoint if any failed or were canceled. Followed URLs run independently.
A later parser or download failure leaves the write intact. Pass `{}` to clear progress.
Changing subscription parameters also clears progress.

Migration `0002.0040.sql` copies existing e621, Gelbooru and Pixiv progress into the new object.
Deploy the matching server and migration with these parsers.
