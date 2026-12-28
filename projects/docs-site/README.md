# Vela docs site generator

Generates the static documentation site from the `std/` module
headers and `SPEC.md`, using Vela itself (`std/docs.vel` does
the work; `main.vel` here is only the command-line shell).

## Run it

From the repository root, after `make`:

```bash
./vela projects/docs-site/main.vel [std-dir] [out-dir] [spec]
```

Defaults are `std`, `site`, and `SPEC.md`, so the plain form is:

```bash
./vela projects/docs-site/main.vel
# docs: 86 modules, 847 public functions, 88 pages -> site/index.html
```

Pass `-` as the spec argument to skip the spec page.

## Output

Plain static files, no server needed — open `index.html` in a
browser:

- `site/index.html` — every module, linked
- `site/modules/<name>.html` — one page per std module, with
  its public functions
- `site/spec.html` — `SPEC.md` rendered (raw HTML in the source
  is escaped, never passed through)

The generated `site/` folder is build output; it is not
committed. CI regenerates it and keeps it as the
`vela-docs-site` artifact (`.github/workflows/docs.yml`) —
there is no deployed Pages site, and nothing here claims one.
