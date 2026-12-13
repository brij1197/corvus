-- Read-only role for Grafana's TimescaleDB datasource.
--
-- Grafana runs whatever SQL a logged-in user types in Explore, so it must
-- never connect as the owner of the database. This role can read audit_log
-- and nothing else: no other tables, no writes, no superuser features such
-- as COPY ... TO PROGRAM.
--
-- The role is created without a login here, because a migration has no safe
-- place to keep a password. Each environment gives it one separately: in the
-- compose stack the grafana-db-user service does it (db/roles/grafana_reader.sql).
-- Either can run first; both are idempotent.

DO $$
BEGIN
    IF NOT EXISTS (SELECT FROM pg_roles WHERE rolname = 'grafana_reader') THEN
        CREATE ROLE grafana_reader NOLOGIN;
    END IF;
END
$$;

-- TimescaleDB applies grants on a hypertable to its chunks, current and future.
GRANT USAGE ON SCHEMA public TO grafana_reader;
GRANT SELECT ON audit_log TO grafana_reader;

-- Defence in depth: even if a later grant is too broad, sessions stay
-- read-only, and a runaway dashboard query can't hold a connection for long.
ALTER ROLE grafana_reader SET default_transaction_read_only = on;
ALTER ROLE grafana_reader SET statement_timeout = '30s';
