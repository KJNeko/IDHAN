# How tag relationships work

A record tagged `ahri` can also appear under `copyright:league of legends`. The record keeps the **stored tags** you
assigned. The **active tags** are what you see after the rules in that tag
domain apply. The examples below illustrate the proposed behavior using sample rules.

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
