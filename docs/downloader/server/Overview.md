# Downloaders

## Terminology

**Session**: A session holds multiple urls.

**Host**: A host is a single url like `img4.gelbooru.com`. Note that this does not include the protocol or any other
info. Note that `img4.gelbooru.com` is not the same as `gelbooru.com`.

**Lane**: A lane is a connection to a Host. This could be one or multiple connections. Lanes are also where requests are
scheduled and rate limited.

**Rate Limit**: The number of requests per second that a lane can use.

**Parser**: A parser is a single JS/TS module. It defines one or more %URL classes as well as url parsers.

**%URL Class**: A %URL class is a definition that allows %IDHAN to understand urls.

## %URL Classes

A %URL class is defined as json and exported as `urlClasses` from a module. That module does not need to contain a
parser. Each one is given:

- An ID
- The parser that handles its urls
- A list of hosts and their properties
- Some normalization settings/rules
- A base request limit to apply to all hosts
- %URL patterns to match urls to a generator

For these examples we'll use gelbooru. The simplest form would be

```json
{
  "id": "gelbooru",
  "version": 1,
  "parser": "gelbooru",
  "hosts": [],
  "url_patterns": []
}
```

### Hosts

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

#### Rate Limits

`requestRate` defines the rate that applies to the `gelbooru.com` lane.

Rate limits are a refilling pool, and requests are not spaced out. So if you set 5/s then %IDHAN will make every request
as fast as it can, then wait for the remaining time. This could cause issues with some hosts.

To help with this we also provide a `concurrency` setting. This limits how many requests can be in flight at a time.

- If omitted, the concurrency is assumed to be 1.
- If set to 0, it is disabled completely.

Note that if you define requestRate as explicitly null

```json
"requestRate": null
```

Then IDHAN will not assign any rate limit other than backing off whenever a 429 is hit.
DO NOT DO THIS TO HOSTS THAT ARE NOT YOURS. IDHAN is very capable of throwing a metric fuck ton of requests at a host,
and you'll likely piss someone off by doing this.

#### User Agents

`userAgent` sets the `User-Agent` header for requests to a host. It can be set on the %URL class, which applies to all
of
its hosts, or on a single host, which replaces the class's value for that host.

```json
{
  "host": "www.pixiv.net",
  "userAgent": "Mozilla/5.0 (Windows NT 10.0; Win64; x64; rv:158.0) Gecko/20100101 Firefox/158.0"
}
```

#### Rewriting URLs

Sometimes a domain might change but the service itself is still hosted. In that case all of the old URLs become invalid.
This can be annoying when trying to re-download lost files.

To fix this you can teach a %URL class to rewrite a %URL. In the `hosts` section of the %URL class, define a host as so

```json
{
  "host": "img1.gelbooru.com",
  "pointsTo": "img4.gelbooru.com"
}
```

Doing so will make %IDHAN rewrite any host that is `img1.gelbooru.com` to `img4.gelbooru.com`.

#### Handling Non-standard Errors

Some sites might be poorly made, or made to prevent scraping. For example, some sites return a fake 404 when you scrape
too much.

%IDHAN will automatically respect 429 (Retry-After). However, this still doesn't help when a site provides a fake 404.
This is where the `retry` field can be used.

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

You can specify a number of codes to retry if they've failed. If you do not specify `wait`, then we use the same
exponential backoff that a 429 response uses when no `Retry-After` is provided.

### %URL Patterns

This should be fairly self-explanatory at this point, so I'll just show the json.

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

In this case we are looking for a url that matches

`*/index.php?page=post&s=list&tags=*`

#### Captures

Note that this pattern includes a capture, `:tags`. This takes whatever the value of `tags` is in the query and returns
it. If there is more than one value, it will be treated as an array rather than a single value.

#### Generators

Finally, the most important part is `generator`. This uses the `parser` specified earlier, where we will look for
`<parser>:<generator>`. See [Parser Annotations](#parser-annotations) below.

#### Types

`type` sets what a matched %URL is: `file`, `post`, or `gallery`. Use `file` only when the %URL itself returns the file,
such as `i.pximg.net/img-original/...`. A post page that holds a file is a `post`, and a search or creator listing is a
`gallery`.

%IDHAN stores the type whenever it saves a matched %URL, and the %URL deduplication job applies it to existing %URLs.
A pattern's type replaces whatever type the %URL had before. Omit `type` to leave matched %URLs as they are.

## Parser Annotations {#parser-annotations}

A parser is written as a TypeScript class.
You can find a full list of annotations in `packages/sdk/decorators.ts`.

### Parser

```ts
@parser({
  id: "gelbooru",
  version: 1,
  cookies: [{name: "fringeBenefits", value: "yup"}],
  sensitiveQuery: ["api_key", "user_id"],
})
export default class Gelbooru {
  declare static readonly metadata: ParserMetadata;

  constructor(private readonly site: DomainContext) {
    applyOptions(this, site.options);
  }
}
```

- `id` must not be empty, and `version` must be 1 or higher.
- `cookies` are for any constant cookie, It will always be set before the parser is run.
- `sensitiveQuery` lists query parameters that are secret. These are removed from urls before they are logged.

If two modules define a %URL class with the same ID, the one with the highest `version` is used.

### Generators

A generator is a method that %IDHAN calls when a url matches a %URL pattern. The ID given to `@generator` is the
`generator` name used in the %URL pattern.

```ts
@generator("search", SearchParams)
async search(input: GeneratorInput<SearchParams>, session: Session): Promise<void> {
  const tags = input.params.tags;
  // ...
}
```

The second argument is a parameter class. `input.params` holds the values, and `input.domain` holds the origin of the
url, like `https://gelbooru.com`.

### Parameters

Parameters are done using captures in url pattern.
So `:tags` from the earlier pattern ends up in `tags`.

```ts
class SearchParams {
  @parameter({name: "Tags", type: "string"})
  tags: string = "";
}

class PostParams {
  @parameter({name: "Post ID", type: "integer", minimum: 1})
  id!: number;
}
```

- `name` is the display name.
- `type` is either `string` or `integer`.
- `optional`, `minimum`, `maximum` and `pattern` can be used to restrict the value.
- If the field has an initial value, then that value is used as the default.

### Options

Options are settings that a user can change per parser. They are declared as `accessor` fields on the parser class.

```ts
@option({
  type: "number",
  default: 100,
  minimum: 0,
  integer: true,
  description: "Max pages processed",
})
accessor pageLimit;
```

- `type` can be `boolean`, `number`, `string` or `string[]`.
- `default` and `description` are required.
- `minimum` and `integer` only work with `number`.

The user's values are applied by calling `applyOptions` in the constructor, as shown in the `@parser` example above.
Note that this must only be called once, from the most derived class's constructor.

### Discovery

Sometimes a site can't be identified from its host alone. For example, a self-hosted service might run on any domain.
A discovery hook lets a parser check urls that no %URL pattern matched.

```ts
@discovery("hyshare")
async discover(input: DiscoveryInput, session: Session): Promise<DiscoveryResult | null> {
	// do your logic here
  return {origin: candidate.origin};
}
```

Return an origin to tie it to the given %URL class. %IDHAN will then try the original url again. Return `null` if the
url doesn't belong to this site.
