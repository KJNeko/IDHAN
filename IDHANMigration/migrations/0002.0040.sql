ALTER TABLE subscriptions
    ADD COLUMN checkpoint jsonb NOT NULL DEFAULT '{}'::jsonb
        CHECK (jsonb_typeof(checkpoint) = 'object');

-- Preserve progress written by the bundled parsers before checkpoints were separate from KV.
UPDATE subscriptions AS s
SET checkpoint = jsonb_build_object(v.key, v.value)
FROM subscription_values AS v,
     subscription_groups AS g
WHERE v.subscription_id = s.subscription_id
  AND g.subscription_group_id = s.subscription_group_id
  AND v.expires_at IS NULL
  AND ((g.generator IN ('e621:search', 'gelbooru:search') AND v.key = 'newestPostId')
    OR (g.generator = 'pixiv:user' AND v.key = 'seenArtworkIds'));
