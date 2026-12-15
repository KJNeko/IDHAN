-- $1: URLs; $2: matching domains; $3: records to map the URLs to.
WITH submitted AS (SELECT DISTINCT pairs.url,
                                   pairs.domain
                   FROM UNNEST($1, $2) AS pairs (url,
                                                 domain)),
     domains AS (
         INSERT INTO url_domains (url_domain)
             SELECT DISTINCT domain
             FROM submitted
             ORDER BY domain
             ON CONFLICT (url_domain)
                 DO SELECT
             RETURNING url_domain_id,
                 url_domain),
     inserted_urls AS (
         INSERT INTO urls (url, url_domain_id)
             SELECT submitted.url,
                    domains.url_domain_id
             FROM submitted
                      JOIN domains ON domains.url_domain = submitted.domain
             ORDER BY submitted.url
             ON CONFLICT (url)
                 DO SELECT
             RETURNING url_id)
INSERT
INTO url_mappings (url_id, record_id)
SELECT url_id,
       records.record_id
FROM inserted_urls
         CROSS JOIN UNNEST($3::integer[]) AS records (record_id)
ON CONFLICT
    DO NOTHING;
