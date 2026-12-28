# Vela registry server (reference implementation)

A package registry server written in Vela itself, on `std/web`.
It speaks the hosted-registry protocol from `SPEC.md`
("Hosted registry client"), so the real `vela pkg` client works
against it unchanged. There is no central Vela registry — this
is a server you run and trust yourself.

## Run it

```bash
VELA_REGISTRY_TOKEN=choose-a-secret \
  ./vela projects/registry-server/main.vel 8734 registry-data
```

Arguments are `[port] [data-dir]` (defaults `8734` and
`./registry-data`). The publish token comes from the
`VELA_REGISTRY_TOKEN` environment variable, never from argv.
Without a token, publishing is open to anyone who can reach
the server — loopback development only.

## Publish, fetch, audit

From a package folder (with `vela.toml`):

```bash
VELA_REGISTRY=http://127.0.0.1:8734 \
VELA_REGISTRY_TOKEN=choose-a-secret \
  ./vela pkg publish
```

From anywhere else:

```bash
VELA_REGISTRY=http://127.0.0.1:8734 ./vela pkg search
VELA_REGISTRY=http://127.0.0.1:8734 ./vela pkg add demo@^1.0.0
VELA_REGISTRY=http://127.0.0.1:8734 ./vela pkg audit
```

Or with curl, the raw endpoints:

| Endpoint | What |
|---|---|
| `GET /` | service description (JSON) |
| `GET /index.txt` | the index — `name version artifacts/<file>.zip deps sha256:<hex>` per line |
| `GET /artifacts/<name>-<version>.zip` | one artifact, byte-exact |
| `GET /packages/<name>` | index entries for a package (JSON) |
| `GET /audit` | re-hash every indexed artifact (JSON; 200 clean, 409 problems) |
| `PUT /artifacts/<name>-<version>.zip` | publish bytes (token; `X-Vela-Sha256` verified before storing) |
| `POST /publish` | publish one index line (token; artifact must already be stored and hash to the claimed digest) |

## Rules the server enforces

- A published name+version can never change: republishing
  different bytes is `409`, forever. Republishing identical
  bytes is idempotent (`200`).
- The index can never point at unverified bytes: the artifact
  is stored first and its SHA-256 must match both the upload
  header and the index line.
- Reads are open; only the two publish endpoints need the
  token (`Authorization: Bearer …`, compared in constant time).
- Artifact names are single safe path pieces
  (`<name>-<version>.zip`); nothing can climb out of
  `artifacts/`.
- Writes go through a temp file + rename, so a crash mid-write
  leaves no torn artifact or index. An interrupted publish
  leaves at most a stored-but-unindexed artifact, which
  `/audit` reports as a warning and a retry completes.

## Layout

- `main.vel` — the HTTP shell (`std/web` routes, token gate).
- `registry.vel` — the storage core: `open(dir, token)` answers
  a store with `publish_artifact`, `publish_index`,
  `fetch_artifact`, `index_text`, `entries`, `packages`,
  `audit`, `authorized`. Client mistakes answer status maps
  (201/200/400/401/404/409) instead of throwing, so the core is
  usable without HTTP — see `examples/130_registry_server.vel`.

## Hosting honestly

This serves plain HTTP. The `vela pkg` client refuses plain
`http://` registries beyond loopback, so real hosting needs a
TLS-terminating reverse proxy in front (and then
`VELA_REGISTRY=https://…`). The server is single-process and
answers requests one at a time; it is a correct reference
implementation, not a scaled package service.
