CREATE VIEW record_modified_times AS
SELECT fi.record_id,
       LEAST(fi.file_mtime, url_time.source_time) AS modified_time
FROM file_info fi
         LEFT JOIN LATERAL (SELECT MIN(ut.source_time) AS source_time
                            FROM url_mappings um
                                     JOIN url_times ut USING (url_id)
                            WHERE um.record_id = fi.record_id) url_time ON true;
