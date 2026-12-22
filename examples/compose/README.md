# A web application, PostgreSQL and Redis with `linoxs compose`

`compose.yaml` is an ordinary Compose file, and linoxs runs it itself: one
machine for the project, each service in namespaces of its own inside it,
reaching the others by name ([decision 0021](../../docs/decisions/0021-compose.md)).
No Docker is involved.

```sh
cd examples/compose
linoxs compose up -d
```

Then http://localhost:8080/ counts visits in both the database and the cache.
The first `up` pulls three images and installs two Python packages into the
volume `packages`; later ones find them there.

```sh
linoxs compose ps               # db: running (healthy)
linoxs compose logs -f web
linoxs compose exec db psql -U app
linoxs compose stop             # each service with its own stop signal and grace
linoxs compose up -d            # the visits are still counted: the volume data kept them
linoxs compose down -v          # everything, the volumes too
```

The application is `web/app.py`, mounted from this folder, so a change to it
needs only `linoxs compose restart web`. Instead of building an image for its
two packages, the stock `python` image installs them into a volume on its
first start: it starts without a build.

## Files that build images

`build:` works too: `linoxs compose up` builds the image with `linoxs build`
(BuildKit) the first time, and `up --build` again; see
[docs/examples.md](../../docs/examples.md#compose-files-that-build-images).
