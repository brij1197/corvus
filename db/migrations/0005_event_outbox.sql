-- Events waiting to be published to Redis. Rows are written in the
-- same transaction as the change they describe and deleted once published.
--
-- client_id has no foreign key: an event must survive its client's deletion.
-- The checks reject events the relay couldn't encode, so one bad row can't
-- block the rows behind it.
CREATE TABLE event_outbox (
    sequence BIGINT GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    id UUID NOT NULL DEFAULT gen_random_uuid(),
    stream TEXT NOT NULL CHECK (stream <> ''),
    type TEXT NOT NULL CHECK (type <> ''),
    version INTEGER NOT NULL CHECK (version > 0),
    occurred_at TIMESTAMPTZ NOT NULL DEFAULT now(),
    client_id UUID NOT NULL,
    correlation_id TEXT NOT NULL CHECK (correlation_id <> ''),
    actor TEXT NOT NULL,
    payload JSONB NOT NULL CHECK (jsonb_typeof(payload) = 'object')
);