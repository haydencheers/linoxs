# 0012: Docker's containers

Date: 2026-12-19. Status: accepted (plan B.5b; the owner: "Yes that's fine. As
long as it respects --rm"). What docker's words for containers mean in linoxs.

## Decision

**A container with a name is an environment** (decision 0008): its own disk,
kept until `rm`, shown by `linoxs ls`. `run --name`, `run -d`, `run --cidfile`
and docker's form of `create` (`create [OPTIONS] IMAGE [PROGRAM]`) make one.
Without `--name` it gets a name, as in docker.

**`--rm` is respected.** A container made with it is deleted when its program
ends, however that happens: by itself, by `stop` or `kill`, with nobody
attached, or when it cannot start. `run --rm` returns after it is gone, so the
name is free again. If linoxs itself is killed, the next linoxs command that
makes or lists containers deletes it. Named volumes and folders of the Mac
stay, as in docker.

**A plain `run IMAGE` stays a throwaway**, as with `--rm`, and makes no
environment. Docker would keep it. Nothing asks for that: without a name or
`-d` such a container is mostly forgotten, and it starts faster so.

**A container has a main program**, the image's or the one given to `run`.
When it ends, the container stops, and whatever else runs in it is killed.
`start` runs it again. An environment made with `linoxs create NAME --image
IMAGE` has none: for it `start`, `stop` and `run NAME` mean what they did.

**Docker's lists leave environments out.** `ps`, `ps -a` and `container prune`
show and delete only containers made in docker's way. `rm -f $(ps -aq)` is a
common way to clean up, and must not delete someone's `dev`. `linoxs ls` shows
both.

**`run NAME`** finds environments, not containers: after `run --name redis
redis`, the usual `run --rm redis redis-cli` must mean the image. For
containers there are `exec`, `start` and `linoxs shell`. If the word is an
environment and `-d` or `--name` asks for a container, linoxs refuses and says
how to write the image (`nginx:latest`).

## How

The keeper (decision 0008) runs the main program, so it needs no client. It
writes the output to a file, with the time and the stream, for `logs`. It
keeps the exit status, sends the stop signal and deletes the container.

Files of a container, besides those of an environment: `id` (64 hex digits, as
docker's, and the time it was made; its presence marks a container), `state`,
`output`, `ports`, `stopsignal`.

## Differences that stay

- The main program is not process 1: linoxs's init is, as with `--init`. So a
  shell script ends at SIGTERM at once, where docker waits 10 seconds.
- `exec` follows docker exactly: no input without `-i`, no terminal without
  `-t`. `run` goes on giving both when linoxs has them.
- One client at a time can be attached.
- No restart policies: there is no daemon, and nothing starts with the Mac.
