# IDHAN Web

Run these commands from IDHANWeb with the project's pinned pnpm version.

```sh
pnpm install --frozen-lockfile
VITE_TEST_MEDIA=true pnpm dev
```

Open the Vite URL and select **Connect**. Leave the API key blank if the server has authentication disabled. Otherwise,
enter a key before connecting. The browser keeps the key in memory until reload or sign out.

**Test images** replace thumbnails, similar-record previews and originals with the bundled landscape. Downloads are
disabled. This setting does not isolate the database. Metadata, tags, notes, URLs and logs can still contain sensitive
information. Imports, edits, deletions and subscription actions still affect the connected server. Use a test server for
those checks.

Vite proxies HTTP requests and the events WebSocket to http://127.0.0.1:16609 by default. To choose a different server,
set IDHAN_DEV_TARGET when starting Vite. For example, run the following against a local test instance.

```sh
IDHAN_DEV_TARGET=http://127.0.0.1:16619 VITE_TEST_MEDIA=true pnpm dev
```

Run `pnpm dev` without the test flag to display archive media. Run `pnpm build` to type-check and bundle the app into
`dist/`. Vite reads the test flag at startup or build time.

Serve the built files from the site root alongside the IDHAN API. Forward the paths listed
in [prefixes.ts](src/api/prefixes.ts) to IDHAN, with WebSocket upgrades enabled on /events. The browser uses the page
origin for both connections.

## Library shortcuts

- Enter comma-separated tags, a record number such as `#42`, or a SHA-256 digest in the search box.
- Select a tag in **Tags on page** to toggle it in the search. Counts reflect the current page.
- Click a column heading to sort, then click again to reverse the order. Switch to **Thumbnails** for a grid.
- Select records with the checkboxes to apply tags across the current page.
- Use left and right arrows in the viewer to change records within the page. Escape closes the viewer.
- Select **Load original** to fetch the full file. Original playback and downloads buffer the file in browser memory.

## Preview tag relationships

Open **Tags → Relationships**. Search on the left, then select a tag or press
Enter for the first match. The search and selected tag stay in place when
you switch domain tabs. Counts in the search results cover the entire library.

The middle panel groups direct rules by direction and shows their sources.
Click a related tag to follow it, or **Back** to return. **Next** and **Previous**
page through large lists. Browsing also works on older servers with the direct
relationship API, where individual rule sources are unavailable.

The optional tester on the right starts with the selected tag. Choose **Keep**
to include it alongside the next tag you select. Kept tags follow you across
domains. Change the sets to compare a preview with the domain's applied sets. **Domain only** excludes shared rules.
**Reset to applied sets** restores the
domain's configuration in the tester. These choices never change saved rules.

A preview accepts up to 64 tags and 128 sets. A custom selection can take
several seconds to compile on a large domain. The two-stage tester requires migration
`0002.0016` and the matching server. It shows visible domain tags first, then
the outcome of the selected sets. Reversals across stages are permitted.
Conflicts within a selection show the failing path. Search matches final
visible tags exactly and includes missing files with file metadata by default.
