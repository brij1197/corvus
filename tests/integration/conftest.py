"""
Shared fixtures for Corvus integration tests.

Requires:
  CORVUS_TEST_PRIVATE_KEY  - RSA private key PEM (for signing test JWTs)
  CORVUS_TEST_PUBLIC_KEY   - RSA public key PEM  (informational, not used here)
  CORVUS_BASE_URL          - defaults to http://localhost:8080
  CORVUS_REDIS_HOST        - defaults to localhost
  CORVUS_REDIS_PORT        - defaults to 6379
  CORVUS_EVENTS_REDIS_HOST - defaults to localhost
  CORVUS_EVENTS_REDIS_PORT - defaults to 6381
  CORVUS_DB_HOST           - defaults to localhost
  CORVUS_DB_PORT           - defaults to 5433 (host-exposed Postgres)
  CORVUS_DB_NAME           - defaults to corvus
  CORVUS_DB_USER           - defaults to corvus
  CORVUS_DB_PASSWORD       - defaults to corvus_dev
  CORVUS_REQUIRE_DEPS      - if set, missing Postgres/Redis fails instead of
                             skipping
"""

import os
import time
import hashlib
import pytest
import httpx
import redis as redis_client
import psycopg2

from datetime import datetime, timedelta, timezone

try:
    import jwt as pyjwt
except ImportError:
    pyjwt = None

REQUIRE_DEPS = bool(os.environ.get("CORVUS_REQUIRE_DEPS"))

BASE_URL = os.environ.get("CORVUS_BASE_URL", "http://localhost:8080")
REDIS_HOST = os.environ.get("CORVUS_REDIS_HOST", "localhost")
REDIS_PORT = int(os.environ.get("CORVUS_REDIS_PORT", "6380"))
EVENTS_REDIS_HOST = os.environ.get("CORVUS_EVENTS_REDIS_HOST", "localhost")
EVENTS_REDIS_PORT = int(os.environ.get("CORVUS_EVENTS_REDIS_PORT", "6381"))
PRIVATE_KEY = os.environ.get("CORVUS_TEST_PRIVATE_KEY", "")

DB_HOST = os.environ.get("CORVUS_DB_HOST", "localhost")
DB_PORT = int(os.environ.get("CORVUS_DB_PORT", "5433"))
DB_NAME = os.environ.get("CORVUS_DB_NAME", "corvus")
DB_USER = os.environ.get("CORVUS_DB_USER", "corvus")
DB_PASSWORD = os.environ.get("CORVUS_DB_PASSWORD", "corvus_dev")


def make_jwt(
    subject: str = "test-user",
    issuer: str = "corvus-test",
    expires_in: int = 300,
    private_key: str | None = None,
    algorithm: str = "RS256",
    client_id: str | None = None,
    scope: str | None = None,
) -> str:
    """Sign a JWT with the test private key.

    Only a token carrying ``client_id`` authenticates on its own; ``scope``
    is space-separated, OAuth2 style ("read write").
    """
    if pyjwt is None:
        raise RuntimeError("PyJWT not installed")

    key = private_key or PRIVATE_KEY
    if not key:
        raise RuntimeError("CORVUS_TEST_PRIVATE_KEY is not set")

    now = datetime.now(tz=timezone.utc)
    payload = {
        "sub": subject,
        "iss": issuer,
        "iat": now,
        "exp": now + timedelta(seconds=expires_in),
    }
    if client_id is not None:
        payload["client_id"] = client_id
    if scope is not None:
        payload["scope"] = scope
    return pyjwt.encode(payload, key, algorithm=algorithm)


def make_expired_jwt() -> str:
    """Return a JWT that expired 1 minute ago."""
    return make_jwt(expires_in=-60)


def sha256_hex(value: str) -> str:
    return hashlib.sha256(value.encode()).hexdigest()


def redis_key(api_key: str) -> str:
    return f"corvus:apikeys:{sha256_hex(api_key)}"


def unavailable(what: str, detail: str):
    message = f"{what} unavailable: {detail}"
    if REQUIRE_DEPS:
        pytest.fail(message, pytrace=False)
    pytest.skip(message)


@pytest.fixture(scope="session")
def base_url() -> str:
    return BASE_URL


@pytest.fixture(scope="session")
def client() -> httpx.Client:
    with httpx.Client(base_url=BASE_URL, timeout=10.0) as client:
        yield client


class PatientClient(httpx.Client):
    max_attempts = 6

    def request(self, *args, **kwargs):
        for attempt in range(self.max_attempts):
            response = super().request(*args, **kwargs)
            if response.status_code != 429:
                return response
            time.sleep(1 + attempt)
        return response


@pytest.fixture(scope="session")
def api() -> PatientClient:
    """Use for tests about resource behaviour, not about rate limiting."""
    with PatientClient(base_url=BASE_URL, timeout=10.0) as c:
        yield c


@pytest.fixture(scope="session")
def redis() -> redis_client.Redis:
    r = redis_client.Redis(host=REDIS_HOST, port=REDIS_PORT, decode_responses=True)
    try:
        r.ping()
    except Exception as e:
        unavailable("Redis", f"{REDIS_HOST}:{REDIS_PORT} - {e}")
    return r


@pytest.fixture(scope="session")
def events_redis() -> redis_client.Redis:
    """The Redis that holds event streams, not the cache."""
    r = redis_client.Redis(
        host=EVENTS_REDIS_HOST, port=EVENTS_REDIS_PORT, decode_responses=True
    )
    try:
        r.ping()
    except Exception as e:
        unavailable("Events Redis", f"{EVENTS_REDIS_HOST}:{EVENTS_REDIS_PORT} - {e}")
    return r


@pytest.fixture(scope="session")
def pg_conn():
    """Session-scoped PostgreSQL connection for integration tests."""

    try:
        conn = psycopg2.connect(
            host=DB_HOST,
            port=DB_PORT,
            dbname=DB_NAME,
            user=DB_USER,
            password=DB_PASSWORD,
            connect_timeout=5,
        )
        conn.autocommit = True
    except Exception as e:
        unavailable("Postgres", f"{DB_HOST}:{DB_PORT} - {e}")
        return
    yield conn
    conn.close()


@pytest.fixture
def pg_cursor(pg_conn):
    """ "Fresh cursor per test. Cleaned up on teardown."""
    cur = pg_conn.cursor()
    yield cur
    cur.close()


@pytest.fixture(scope="session")
def valid_jwt() -> str:
    return make_jwt()


@pytest.fixture(scope="session")
def expired_jwt() -> str:
    return make_expired_jwt()


class Tenant:
    """A real client row plus credentials that authenticate as it."""

    def __init__(self, client_id: str, api_key: str, jwt: str):
        self.client_id = client_id
        self.api_key = api_key
        self.jwt = jwt

    @property
    def headers(self) -> dict:
        """Both credentials, bound to the same client. Either alone also works."""
        return {
            "Authorization": f"Bearer {self.jwt}",
            "X-Api-Key": self.api_key,
        }

    @property
    def key_headers(self) -> dict:
        return {"X-Api-Key": self.api_key}

    @property
    def jwt_headers(self) -> dict:
        return {"Authorization": f"Bearer {self.jwt}"}


def _make_tenant(pg_conn, redis, label: str, scopes: str = "read,write") -> Tenant:
    cur = pg_conn.cursor()
    cur.execute(
        "INSERT INTO clients (name) VALUES (%s) RETURNING id",
        (f"itest-{label}-{time.time_ns()}",),
    )
    client_id = str(cur.fetchone()[0])

    raw_key = f"itest-{label}-key-{time.time_ns()}"
    cur.execute(
        "INSERT INTO api_keys (client_id, key_hash, scopes) VALUES (%s, %s, %s)",
        (client_id, sha256_hex(raw_key), scopes),
    )
    cur.close()

    jwt_scope = " ".join(s for s in scopes.split(",") if s)
    return Tenant(
        client_id,
        raw_key,
        make_jwt(subject=f"itest-{label}", client_id=client_id, scope=jwt_scope),
    )


def _drop_tenant(pg_conn, redis, tenant: Tenant) -> None:
    redis.delete(redis_key(tenant.api_key))
    for key in redis.scan_iter(f"corvus:resource:{tenant.client_id}:*"):
        redis.delete(key)

    cur = pg_conn.cursor()
    cur.execute("DELETE FROM clients WHERE id = %s", (tenant.client_id,))
    cur.close()


@pytest.fixture
def tenant(pg_conn, redis) -> Tenant:
    """An isolated tenant: clients row, API key in Postgres and Redis, JWT."""
    t = _make_tenant(pg_conn, redis, "a")
    yield t
    _drop_tenant(pg_conn, redis, t)


@pytest.fixture
def reader(pg_conn, redis) -> Tenant:
    """A tenant whose key and token grant only the "read" scope."""
    t = _make_tenant(pg_conn, redis, "r", scopes="read")
    yield t
    _drop_tenant(pg_conn, redis, t)


@pytest.fixture
def other_tenant(pg_conn, redis) -> Tenant:
    """A second, unrelated tenant — for verifying cross-tenant isolation."""
    t = _make_tenant(pg_conn, redis, "b")
    yield t
    _drop_tenant(pg_conn, redis, t)


@pytest.fixture(scope="session", autouse=True)
def wait_for_server():
    """Block until corvus-core is healthy before running any test."""
    deadline = time.time() + 60
    while time.time() < deadline:
        try:
            resp = httpx.get(f"{BASE_URL}/health", timeout=2.0)
            if resp.status_code == 200:
                return
        except httpx.RequestError:
            pass
        time.sleep(1)
    pytest.fail(f"corvus-core did not become healthy within 60s at {BASE_URL}")
