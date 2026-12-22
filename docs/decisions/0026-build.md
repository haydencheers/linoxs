# 0026: Building images with BuildKit (`linoxs build`)

Status: **built, 23 Dec 2026.** The owner reopened building images, which was
out of scope since 19 Dec 2026 (decision 0012, plan B.5), and chose BuildKit
over Buildah (23 Dec 2026).

## What

`linoxs build [-t NAME]... [-f FILE] [OPTIONS] DIR|-` builds a Dockerfile, as
`docker build` does; `linoxs buildx build` and `linoxs image build` are the
same. Compose files may use `build:`, which `linoxs compose up` builds when
the image is not there yet, `up --build` always, and `compose build` on its
own.

`cli/build.c` runs, with `linoxs run --rm`, a container of the image
`moby/buildkit` (v0.35.2; `LINOXS_BUILDKIT` names another) with
`buildctl-daemonless.sh`, which starts BuildKit's daemon for this one build
and ends with it. So linoxs has no daemon, as before, and the image is
fetched from Docker Hub as any other; linoxs does not include BuildKit.

- **The context** is the Mac folder, given read-only at `/ctx`; the
  Dockerfile's folder at `/df` (`-f` may be outside the context). `-` reads a
  Dockerfile from standard input, without other files; `-f -` too, with a
  folder as context. `.dockerignore` is BuildKit's own.
- **The result** is an OCI archive in `$LINOXS_HOME/tmp/build-PID`, which
  `linoxs load` puts in the store under the first `-t` name; other names are
  `linoxs tag`s of it. Without `-t` the image is named after the folder
  (`NAME:latest`): the store keeps no images without a name, as `import`. With
  `-o DIR` the result's files go to DIR instead, and there is no image.
- **The cache** is the named volume `linoxs-buildkit` (ext4, so BuildKit's
  overlay snapshotter works; an overlay on the container's own overlay would
  not). A volume belongs to one machine at a time, so a build that starts
  while another runs takes `linoxs-buildkit-2`, and so on up to 16.
  `linoxs volume rm linoxs-buildkit` empties the cache.
- **Options** passed on: `--build-arg` (NAME alone: its value here),
  `--target`, `--label`, `--secret id=ID,src=FILE` and `id=ID,env=NAME` (given
  read-only to that build; an `env=` value is written to a file of mode 0600
  in the build's folder, removed at its end), `--no-cache`, `--pull`, `-q`,
  `--progress`, `-o DIR`, `-m` (the build's machine; default 4G).
- **Refused, with the reason:** `--platform` other than `linux/arm64` (an amd64
  build would need BuildKit under QEMU and `load` taking amd64 images), a URL
  or git context (linoxs fetches no contexts), other options of docker's
  (`--ssh`, `--cache-from`, `--network`, `--add-host`, `--iidfile`...).
- **Compose:** `build:` as a folder, or with `context`, `dockerfile`, `args`
  and `target`; other keys are named as not read. The image is `image:` if the
  file names one, else `PROJECT-SERVICE:latest`, as compose. A service with a
  new image gets a new root (as before for a pulled one); if the machine runs,
  `up` stops it first and starts it again, so all services restart, where
  compose would recreate only the changed one.

## Why BuildKit, not Buildah

Both are Apache-2.0, and neither is combined with linoxs's GPL-2.0 code: each
is a program run in the machine, as any image is, and linoxs distributes
neither (it has no releases; the image comes from Docker Hub when it is first
used). Buildah's advantage, no daemon, means nothing here: the daemon lives as
long as one build. BuildKit is docker's own builder (`docker build` has used
it since Docker 23), so Dockerfiles behave as with docker, newer features
first (cache mounts, secrets, heredocs, parallel stages); Docker in an
environment had already built with it under linoxs (plan B.2). And its image
is on Docker Hub, which the owner allowed; Buildah's is on quay.io.

## Tested

`tools/build/build-test.sh` (23 Dec 2026): a two-stage Dockerfile with an
`ARG`, `COPY` and `.dockerignore`; `--build-arg` with and without a value,
`--target`, `-q`, `-f` outside the context, Dockerfiles on standard input,
two `-t`, `--label` and `LABEL`, secrets from a file and a variable (seen
while building, not in the image), `-o DIR`, a failing `RUN` (its status and
reason, no image), the refusals, `buildx build` and `image build`, two builds
at once, and nothing left in the store's `tmp`. All pass.
`tools/compose/compose-test.py`: `build:` with `args` and `dockerfile`, the
images' names, no second build, `up --build` while the project runs,
`compose build`, a build that fails.

Measured (Apple M4 Pro, macOS 26.7.3; `build-test.sh --measure`, three runs):
a Dockerfile of three steps that installs Python from Alpine's mirror, from
`linoxs build` to the image in the store: 4.1 to 5.1 s without the cache, 1.8
to 2.2 s from it. Most of the second is starting the build's machine and
loading the result.

## Limits

- linux/arm64 only (above).
- Every build starts a machine (about a second) and loads its result into the
  store, which copies the layers once.
- The context is read through the Mac's folders (hostfs), slower than a disk
  for very large contexts.
- One cache for each build that runs at the same time; they do not share.
