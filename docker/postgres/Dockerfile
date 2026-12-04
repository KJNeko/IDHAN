ARG POSTGRES_MAJOR=19
FROM pgautoupgrade/pgautoupgrade:${POSTGRES_MAJOR}-trixie

ARG POSTGRES_MAJOR
ARG SOURCE_POSTGRES_MAJOR=18
ENV IDHAN_SOURCE_POSTGRES_MAJOR=${SOURCE_POSTGRES_MAJOR}
ENV IDHAN_POSTGRES_MAJOR=${POSTGRES_MAJOR}

RUN apt-get update \
    && apt-get install -y --no-install-recommends \
        "postgresql-${SOURCE_POSTGRES_MAJOR}-pgvector" "postgresql-${POSTGRES_MAJOR}-pgvector" \
    && rm -rf /var/lib/apt/lists/* \
    && ln -s "/usr/lib/postgresql/${SOURCE_POSTGRES_MAJOR}/lib/vector.so" \
        "$("/usr/local-pg${SOURCE_POSTGRES_MAJOR}/bin/pg_config" --pkglibdir)/vector.so"

COPY --chmod=755 upgrade.sh /usr/local/bin/idhan-postgres-upgrade
ENTRYPOINT ["/usr/local/bin/idhan-postgres-upgrade"]
CMD []
