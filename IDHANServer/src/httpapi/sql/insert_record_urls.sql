-- $1: URLs; $2: matching domains; $3: records to map the URLs to.
-- Filter existing keys before each insert so repeated imports do not consume serial IDs.
WITH submitted AS (SELECT DISTINCT url, domain
                   FROM unnest($1, $2) AS pairs(url, domain)),
     requested_domains AS (SELECT DISTINCT domain AS url_domain
                           FROM submitted),
     existing_domains AS (SELECT url_domain_id, url_domain
                          FROM url_domains
                                   JOIN requested_domains USING (url_domain)),
     saved_domains AS (
         INSERT INTO url_domains (url_domain)
             SELECT url_domain
             FROM requested_domains
             WHERE NOT EXISTS (SELECT 1 FROM existing_domains e WHERE e.url_domain = requested_domains.url_domain)
             ORDER BY url_domain
             ON CONFLICT (url_domain) DO SELECT
             RETURNING url_domain_id, url_domain),
     domains AS (SELECT url_domain_id, url_domain
                 FROM existing_domains
                 UNION ALL
                 SELECT url_domain_id, url_domain
                 FROM saved_domains),
     existing_urls AS (SELECT url_id, url
                       FROM urls
                                JOIN submitted USING (url)),
     saved_urls AS (
         INSERT INTO urls (url, url_domain_id)
             SELECT s.url, d.url_domain_id
             FROM submitted s
                      JOIN domains d ON d.url_domain = s.domain
             WHERE NOT EXISTS (SELECT 1 FROM existing_urls e WHERE e.url = s.url)
             ORDER BY s.url
             ON CONFLICT (url) DO SELECT
             RETURNING url_id),
     resolved AS (SELECT url_id
                  FROM existing_urls
                  UNION ALL
                  SELECT url_id
                  FROM saved_urls)
INSERT
INTO url_mappings (url_id, record_id)
SELECT url_id, records.record_id
FROM resolved
         CROSS JOIN unnest($3::integer[]) AS records(record_id)
ON CONFLICT DO NOTHING;
