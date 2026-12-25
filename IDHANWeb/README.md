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
- The library opens in **Thumbnails** with a blank search box and waits for a search. Submit an empty search to browse
  all records.
- Use the **Size** slider beside **Thumbnails** to change the displayed tile size from 100px to 512px.
  The gallery requests the smallest configured thumbnail that covers the tile, or the largest available size.
  With the default configuration a 140px tile uses a 256px thumbnail.
- Scroll anywhere in the results once the search returns. Thumbnails load near the viewport.
  The gallery requests IDs first, then fetches metadata for all results in background batches, prioritizing visible
  records.
  Switch to **Details** for sortable columns.
- Select a tag in **Result tags** to toggle it in the search. Counts update as metadata arrives and cover all matches
  when loading finishes.
- Use checkboxes or **Select loaded** to tag records together. New results stay unselected.
- Use the left and right arrows in the viewer to move through results. Escape closes the viewer.
- In the viewer’s **Details** tab, select an **Archive ID** to open the containing archive’s record.
- Images and animations open at full resolution. For video and audio, select **Load original** to play the file.
  The browser buffers originals and downloads in memory.

## Jobs

Open **Jobs** to monitor server jobs. The list refreshes every three seconds while the tab is open.
Expand **Details** for progress and results. **Clear finished** requests removal of completed and failed
results for everyone on the server. Running jobs continue.

Choose a job and select **Queue job**. Thumbnail generation uses the selected cache size across the archive.
For a metadata rescan, enter record IDs separated by commas or spaces, or choose **Rescan all metadata**.
**Deduplicate URLs** normalizes URLs and merges duplicates across the archive.

### Vacuum and analyze the database

Choose **Vacuum and analyze database** and select **Queue job** to run PostgreSQL
`VACUUM (ANALYZE)` on the tables, partitions and materialized views in the configured IDHAN schema.
This refreshes planner statistics and the visibility map. It can cause substantial disk activity on
large archives, so choose a quiet period. It leaves autovacuum enabled and never runs `VACUUM FULL`.

The API accepts `POST /jobs/database/vacuum` with no body. Poll `GET /jobs/{job_id}/status` for
the current table and completion counts. A second request while the job is running returns HTTP 409.
If a table fails, the job continues with the others and reports failures under **Details**.

### Pre-generate gallery thumbnails through the API

Send an authenticated `POST /jobs/thumbnails/generate` to fill missing 256px thumbnails across the archive.
The job runs independently of the current library search. To fill a different configured cache size, use
`POST /jobs/thumbnails/generate?size=512`. The server returns HTTP 400 for invalid or unconfigured sizes and
HTTP 409 if cache writes are disabled or another thumbnail job is active.

Use the returned `job_id` with `GET /jobs/{job_id}/status`. The `progress` object reports processed, generated,
already cached, skipped and failed counts. Skipped records include unsupported formats and previews the module
marks as uncacheable. Read `response` on completion for final counts and the last error, if any.

## Manage tag relationships

Open **Tags → Domains** to edit relationships local to a tag domain, or **Tags → Sets** to edit a shared
relationship set. Switching tabs, owners or relationship types clears the draft.

| Mode     | Left list                                             | Single tag on the right               |
|----------|-------------------------------------------------------|---------------------------------------|
| Aliases  | Alternate spellings such as `cat_ears` and `cat-ears` | Final tag such as `cat ears`          |
| Parents  | Parents to add                                        | Child that inherits those parents     |
| Children | Children to update                                    | Parent they inherit                   |
| Siblings | Tags to suppress                                      | Tag that suppresses them when present |

Click search results on the left to toggle them. Enter adds the first unselected result and selects the search
text for your next query. The list stays in place across searches. Click a selected tag to remove it.

In **Domains**, both searches find tags stored or displayed in the selected domain, including alias sources and
destinations.
Each result shows the larger of the two counts. **Include tags unused in this domain** also finds tags with
zero stored and displayed records. It starts enabled on the right.

Choose one tag on the right to see its direct relationships in the chosen domain or set. Click a related tag to make it
the new
destination or use **Back** to return. **Change** lets you search for another destination.

**Add relationships** saves all new pairs in one request and keeps the right-hand tag selected. Existing links
are skipped. If an alias already points elsewhere, remove it from the list before retrying. The **Domains** tab excludes
links inherited
from shared sets.

### Shared sets

In **Sets**, choose an existing set or select **New set**. Both searches cover all domains and include unused
tags by default. Use **Remove** beside a direct relationship to delete that link. Changes affect every domain
using the set.

Check the domains that should use the set and clear those that should stop using it. Select **Apply** to
save changed assignments. If a change fails, its checkbox stays pending so you can retry. Clear all domains
and apply before deleting a set.
