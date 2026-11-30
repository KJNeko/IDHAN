DO
$$
    BEGIN
        IF to_regclass('downloader_domain_secrets') IS NOT NULL THEN
            INSERT INTO downloader_secrets (hostname, secrets)
            SELECT domain, secrets
            FROM downloader_domain_secrets
            ON CONFLICT (hostname) DO NOTHING;
        END IF;
    END;
$$;
