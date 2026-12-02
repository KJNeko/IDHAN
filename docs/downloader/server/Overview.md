# Sessions

A session is created by either the server when making a subscription, or by a client calling POST `/download/session`.
Sessions created by a subscription are view-only and cannot be modified by clients.

# Terminology

**Host**: A host is a single url like `img4.gelbooru.com`, Note that this does not include protocol or any other info.
Also note that in most systems `img4.gelbooru.com` is not the same as `gelbooru.com`.

**Lane**: This is a connection to a Host, This could be one or multiple connections, This is also where requests are
scheduled and rate limited.

**Rate Limit**: This specifies a number of requests per second that can be used by a lane.

**Parser**: A parser is a single JS/TS module that defines one or more %URL classes as well as url parsers.

**%URL Class**: A %URL class is a definition that allows %IDHAN to understand urls.

# Rate Limits/Queues

Each Session has a queue for urls that have yet to be run through a parser, A worker will grab from this queue and
determine if the url can be processed by any of the parsers. If it is not then it's rejected and assigned a failure
state.

Rate limits are how many requests can be made per second, Note that these are not spaced out. Set concurrency to a sane
value if that is an issue.

# %URL Class

A %URL class is usually defined in a parser as json. Each one is given an ID, A list of hosts and their properties, some
normalization settings/rules, a base request limit to apply to all hosts, as well as url patterns to match urls to a
generator.

For these examples we'll use gelbooru

The simplest form would be

```json
{
  "id": "gelbooru",
  "version": 1,
  "hosts": [],
  "url_patterns": []
}
```

We would then define one or multiple hosts that this url class should apply to.

```json
{
  "host": "gelbooru.com",
  "requestRate": {
    "requests": 5,
    "seconds": 1,
    "concurrency": 1
  }
}
```

requestRate defines the rate that applies to the `gelbooru.com` lane, Note that rate limits are a refilling pool, So if
you set 5/s then %IDHAN will make every request as fast as it can, then wait for the remaining time. This could cause
issues with some hosts so we also provide a 'concurrency' setting, This only allows a single request to be in flight at
a time. If omitted then the concurrency is assumed to be 1, If set to 0 then it is disabled completely.

# Rewriting URLs

Sometimes a domain might change but the service itself is still hosted. In that case all of the old URLs become invalid,
This can be annoying when trying to re-download lost files. To fix this there is a way to teach a %URL class to rewrite
a
%URL. In the 'hosts' section of the %URL class define a host as so

```json
{
  host: "img1.gelbooru.com",
  pointsTo: "img4.gelbooru.com"
}
```

Doing so will make %IDHAN rewrite any host that is `img1.gelbooru.com` to `img4.gelbooru.com`

# Handling Non-standard errors

In some cases a sight might be poorly made or malicious to prevent scraping, For example some sites might return a fake
404 when you scrape too much, %IDHAN will automatically respect 429 (Retry-After) however this still doesn't fix when a
site provides a fake 404. This is where the 'retry' field can be used

```json
{
  "host": "img4.gelbooru.com",
  "retry": [
    {
      "code": 404,
      "count": 3,
      "wait": 10
    }
  ]
}
```

You can specify a number of codes to retry if they've failed, Note that if you do not specify 'wait' then we will use
the exponential backoff behavior that a 429 response does if no 'Retry-After' is provided.

# %URL Patterns

This should be fairly self-explanitory at this point so i'll just show the json

```json
{
  "name": "Tag search",
  "generator": "search",
  "patterns": [
    {
      "pathname": "/index.php",
      "query": {
        "page": "post",
        "s": "list",
        "tags": ":tags"
      }
    }
  ]
}
```

In this case we are looking for a url that matches \
`*/index.php?page=post&s=list&tags=*` \
Note that we have a capture included in this pattern. `:tags`, This takes whatever the value of tags is in the query,
and returns it. Note that if there is more than one, that it will be treated as an array rather than a single value.

Finally the most important part `generator`, This uses the `parser` specified earlier where we will look for
`<parser>:<generator>`, See (TODO)

