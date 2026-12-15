-- Recompute the stored generated column and its search index only for stale rows.
UPDATE tags t
SET subtag_text = t.subtag_text
FROM tag_namespaces n
WHERE n.namespace_id = t.namespace_id
  AND t.tag_text IS DISTINCT FROM concat_tag(n.namespace_text, t.subtag_text);
