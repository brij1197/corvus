-- Gives the grafana_reader role (see migration 0004) a login and password.
-- Run by the grafana-db-user service in docker-compose.yml on every start, so
-- changing GRAFANA_DB_PASSWORD takes effect without wiping the volume.
--
--   psql -v ON_ERROR_STOP=1 -v password="$GRAFANA_DB_PASSWORD" -f grafana_reader.sql

\set ON_ERROR_STOP 1

\if :{?password}
    SELECT length(:'password') >= 8 AS password_ok \gset
\else
    \set password_ok false
\endif

\if :password_ok
\else
    DO $$ BEGIN RAISE EXCEPTION 'grafana_reader.sql needs -v password=... (8 characters or more)'; END $$;
\endif

SELECT format('CREATE ROLE grafana_reader LOGIN PASSWORD %L', :'password')
WHERE NOT EXISTS (SELECT FROM pg_roles WHERE rolname = 'grafana_reader')
\gexec

-- Also covers a role that migration 0004 created first, without a login.
SELECT format(
    'ALTER ROLE grafana_reader LOGIN NOSUPERUSER NOCREATEDB NOCREATEROLE PASSWORD %L',
    :'password'
)
\gexec
