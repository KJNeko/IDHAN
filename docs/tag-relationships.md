# How tag relationships work

A record tagged `ahri` can also appear under `copyright:league of legends`. The record keeps the **stored tags** you
assigned. The **active tags** are what you see after the domain rules and
then the domain's applied relationship sets run.

## Managing relationship sets

Each domain finishes its own aliases, parents and suppressions first. Its
visible tags become independent inputs to the merged sets. For example, if
a domain adds a parent, suppressing the child in a set leaves that parent
intact. A set can also reverse a domain alias. When two sets reverse each
other's aliases, the higher-scoring alias wins in that selection.

Use the native API with your usual authentication header. The IDs below
are examples. Use the IDs returned by your server.

| Request                                        | JSON body or result                                          |
|------------------------------------------------|--------------------------------------------------------------|
| `GET /tags/relationships/sets`                 | Lists all sets                                               |
| `GET /tags/relationships/sets?tag_domain_id=7` | Marks the domain's saved selection with `applied`            |
| `POST /tags/relationships/sets/create`         | `{"name":"Ratings"}` returns `set_id` and `name`             |
| `POST /tags/relationships/sets/2/rename`       | `{"name":"Shared ratings"}`                                  |
| `POST /tags/domain/7/sets/add`                 | `{"set_ids":[2,3]}` keeps any other sets already applied     |
| `POST /tags/domain/7/sets/remove`              | `{"set_ids":[2]}` detaches the set and preserves its rules   |
| `DELETE /tags/relationships/sets/2/delete`     | Deletes the set and its rules once detached from all domains |

Adding and removing accepts 1–128 IDs per request. Repeating an assignment
or removal is harmless. The server checks the whole batch and publishes
the result before success. An unknown ID returns 404. A duplicate set name
or deletion of an applied set returns 409. A rejected batch leaves the
previous selection intact.

### Scoring shared rules

PostgreSQL stores one integer `score` per relationship set in
`tag_relationship_sets`. It defaults to zero. All rules in a set inherit
that score. Changing it recompiles affected selections without rewriting
the source rules or AGE edges.

Each selection considers rules from highest to lowest score. Identical rules
use the highest score among their sources. Ties go to aliases first, then
parents, then suppressions, with lower source and destination IDs first.
An alias needs a free source and cannot collapse a dependency path into a
cycle. Parent and suppression rules share one cycle check after following
accepted aliases.

For example, if three sets with scores 1, 2 and 3 respectively supply
A → B, B → C and C → A, the
compiled graph keeps B → C → A. Removing C → A lets A → B take effect again.
Direct rule inspection and the source AGE graphs retain all proposals.
Previews and active tags use the compiled selection. Domain-local rules
keep their existing validation.

## Editing rules

Use exactly one query parameter on each rule edit. Use `?tag_domain_id=7`
for a domain correction or `?set_id=2` to edit a shared set for **every
domain using it**. Send a JSON array and use `remove` in place of `create`
to remove those exact pairs.

| Request                               | Example body                        | Effect                                                       |
|---------------------------------------|-------------------------------------|--------------------------------------------------------------|
| `POST /tags/alias/create?set_id=2`    | `[{"aliased_id":10,"alias_id":11}]` | 10 resolves to 11, replacing any previous target in this set |
| `POST /tags/parents/create?set_id=2`  | `[{"child_id":11,"parent_id":12}]`  | 11 adds 12                                                   |
| `POST /tags/siblings/create?set_id=2` | `[{"older_id":11,"younger_id":13}]` | 11 suppresses 13                                             |

Read one set's direct rules with `GET /tags/relationships/sets/2/tags/11`.
`GET /tags/7/11/relationships` includes the domain and applied sets by
default. Add `?domain_only=true` to see only local rules. To try a selection
without saving it, use `GET /tags/relationships/preview?tag_domain_id=7&tag_ids=11&set_ids=2&set_ids=3`.
Omit `set_ids` from a preview to test only the domain.

## Reading the diagrams

| Line                     | Meaning                                                                                                   |
|--------------------------|-----------------------------------------------------------------------------------------------------------|
| Blue arrow               | An **alias** leads to the preferred spelling. Follow the chain to its last tag, called the **ideal tag**. |
| Green arrow              | A **child** implies its **parent**. The child stays active and adds the parent.                           |
| Red line ending in a bar | An **older sibling** suppresses the younger tag at the bar when both would appear.                        |

Dotted lines show where a rule was originally defined. Solid green and red lines show the
same rule after both ends follow their aliases. Each rule applies once.

## Two characters, one copyright

![Ahri and Jinx each imply their species and share the League of Legends copyright, which adds the game medium and company.](images/tag-characters.svg)

Start with a record tagged `ahri` and `jinx`.

1. **Follow the aliases.** `ahri` leads to `character:ahri_(league_of_legends)` and then to
   `character:ahri (league of legends)`. Jinx follows the same pattern. In this example,
   explicit alias rules replace underscores with spaces.
2. **Add the parents.** Ahri adds `species:vastaya` and Jinx adds `species:human`. Both characters
   imply `copyright:league_of_legends`, which resolves to `copyright:league of legends`.
   The copyright appears only once.
3. **Follow the next generation.** The copyright adds `media:video game` and `company:riot games`.

Remove `ahri` and her character and species tags disappear. Jinx still supplies the copyright,
so the game and company tags remain. Assigning the copyright alone never adds either character.

An alias chain works the same way wherever a rule starts. If you define a parent on the
intermediate underscored Ahri tag, that parent also applies to records tagged directly with
the spaced version.

## When ratings disagree

![An inherited explicit rating suppresses questionable and safe ratings after their aliases resolve.](images/tag-ratings.svg)

Here the rating order is `rating:explicit` > `rating:questionable` > `rating:safe`.
An inherited rating has the same priority as one you assign directly.

| Stored tags            | Active tags                | Why                                                                    |
|------------------------|----------------------------|------------------------------------------------------------------------|
| `safe`                 | `rating:safe`              | No higher rating is present.                                           |
| `questionable`, `safe` | `rating:questionable`      | The higher rating suppresses the lower one.                            |
| `pussy`, `safe`        | `pussy`, `rating:explicit` | The inherited rating suppresses safe even when questionable is absent. |

Suppression leaves the stored tags intact. Remove `pussy` from the last example and
`rating:safe` becomes active again. While a tag is suppressed, it cannot pass on its own parents.
