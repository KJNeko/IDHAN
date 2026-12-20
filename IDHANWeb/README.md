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
- The library opens in **Thumbnails** with `rating:safe`. Edit the search or choose **Clear tags** to browse beyond it.
- Use the **Size** slider beside **Thumbnails** to change the displayed tile size from 100px to 512px.
  The gallery requests the smallest configured thumbnail that covers the tile, or the largest available size.
  With the default configuration a 140px tile uses a 256px thumbnail.
- Scroll anywhere in the results once the search returns. Thumbnails and metadata load near the viewport.
  Switch to **Details** for sortable columns.
- Select a tag in **Result tags** to toggle it in the search. Counts reflect loaded records.
- Use checkboxes or **Select loaded** to tag records together. New results stay unselected.
- Use the left and right arrows in the viewer to move through results. Escape closes the viewer.
- In the viewer’s **Details** tab, select an **Archive ID** to open the containing archive’s record.
- Select **Load original** to fetch the full file. Original playback and downloads buffer the file in browser memory.

## Jobs

Open **Jobs** to monitor server jobs. The list refreshes every three seconds while the tab is open.
Expand **Details** for progress and results. **Clear finished** requests removal of completed and failed
results for everyone on the server. Running jobs continue.

Choose a job and select **Queue job**. Thumbnail generation uses the selected cache size across the archive.
For a metadata rescan, enter record IDs separated by commas or spaces, or choose **Rescan all metadata**.
**Deduplicate URLs** normalizes URLs and merges duplicates across the archive.

### Pre-generate gallery thumbnails through the API

Send an authenticated `POST /jobs/thumbnails/generate` to fill missing 256px thumbnails across the archive.
The job runs independently of the current library search. To fill a different configured cache size, use
`POST /jobs/thumbnails/generate?size=512`. The server returns HTTP 400 for invalid or unconfigured sizes and
HTTP 409 if cache writes are disabled or another thumbnail job is active.

Use the returned `job_id` with `GET /jobs/{job_id}/status`. The `progress` object reports processed, generated,
already cached, skipped and failed counts. Skipped records include unsupported formats and previews the module
marks as uncacheable. Read `response` on completion for final counts and the last error, if any.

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
