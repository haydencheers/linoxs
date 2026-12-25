# linoxs by example

Each command here is checked against linoxs's own help and the regression
sets (`tools/test-all.sh`), which run most of them. They assume `linoxs` is
`build/host/linoxs` (on your `PATH`, or typed in full). Names such as `dev`,
`web` and `~/src` are examples. `linoxs --help` lists
everything; `linoxs COMMAND --help` too.

- [One-off programs](#one-off-programs)
- [Containers, as with docker](#containers-as-with-docker)
- [Images](#images)
- [Files and folders of the Mac](#files-and-folders-of-the-mac)
- [Named volumes](#named-volumes)
- [Environments](#environments)
- [A project's own environment: linoxs.conf](#a-projects-own-environment-linoxsconf)
- [systemd and services](#systemd-and-services)
- [Linux programs as Mac windows](#linux-programs-as-mac-windows)
- [Whole desktops](#whole-desktops)
- [The GPU, sound, the clipboard, links](#the-gpu-sound-the-clipboard-links)
- [Editors and SSH](#editors-and-ssh)
- [Compose files that build images](#compose-files-that-build-images)
- [Keeping, copying, moving](#keeping-copying-moving)
- [Looking inside](#looking-inside)
- [The Mac app](#the-mac-app)
- [Housekeeping](#housekeeping)

## One-off programs

A run from an image keeps nothing afterwards, as docker's `--rm`. Each run is a
machine of its own: its own kernel, in its own process on the Mac.

```sh
linoxs run -it debian:13 bash                    # a shell; gone when you leave it
linoxs run alpine:3 uname -a                     # Linux 7.2.0 ... aarch64
linoxs run --cpus 4 -m 4G gcc:14 sh -c 'nproc'   # 4 CPUs, 4 GB for this machine
linoxs run -e NAME=value -w /tmp -u nobody alpine:3 sh -c 'echo $NAME; pwd; id'
linoxs run --network none alpine:3 ping -c1 1.1.1.1   # no network at all
echo hello | linoxs run -i alpine:3 tr a-z A-Z   # standard input passes through
```

A Linux arm64 program that is on the Mac, without an image:

```sh
linoxs run ./hello                               # a static Linux binary
```

## Containers, as with docker

With a name, or `-d`, a container is kept until `rm`, as docker's. The commands
and their output are docker's ([the full list](docker-cli.md)).

```sh
linoxs run -d --name web -p 8080:80 nginx        # http://localhost:8080
linoxs ps                                        # as docker ps
linoxs logs -f web
linoxs exec -it web sh
linoxs top web; linoxs stats --no-stream; linoxs port web
linoxs stop web; linoxs start web; linoxs restart web
linoxs run -d --name db --restart unless-stopped postgres:17   # again when it ends
linoxs autostart on                              # and when you log in
linoxs pause web; linoxs unpause web             # the whole machine is held: no CPU used
linoxs update -m 1G --cpus 2 web                 # from its next start
linoxs rename web site                           # while it is stopped
linoxs rm -f site

# Containers that reach each other by name (decision 0020)
linoxs network create app
linoxs run -d --name web --network app nginx:alpine
linoxs run --rm --network app alpine wget -qO- http://web/

linoxs run -d --rm --name tmp alpine:3 sleep 60  # --rm: removed when it ends
linoxs run -p 5432:5432 -v pgdata:/var/lib/postgresql/data \
    -e POSTGRES_PASSWORD=x -d --name db postgres:17
linoxs exec -it db psql -U postgres
linoxs wait db; linoxs kill db
linoxs create --name later alpine:3 echo hi      # made, not started
linoxs start -a later
linoxs container prune                           # those that have stopped
```

A container or environment with a network reaches what listens on the Mac, also
on `127.0.0.1` only, by the name `host.linoxs.internal`:

```sh
linoxs run --rm alpine:3 wget -qO- http://host.linoxs.internal:8000/
```

`localhost` inside is the machine itself. For a program that insists on
Docker's name: `--add-host host.docker.internal:host-gateway`.

## Images

```sh
linoxs pull python:3.14-slim
linoxs images
linoxs history python:3.14-slim
linoxs tag python:3.14-slim mine/python:latest
linoxs rmi mine/python:latest
linoxs inspect -f '{{.Config.Cmd}}' python:3.14-slim

linoxs login -u me ghcr.io                       # password saved in the macOS keychain
linoxs run ghcr.io/me/private:1 ...
linoxs push ghcr.io/me/tool:1
linoxs logout ghcr.io

linoxs save -o debian.tar debian:13              # an OCI archive; docker load takes it
linoxs load debian.tar my/debian:13
linoxs export -o files.tar web                   # all files of a container
linoxs import -c 'CMD ["/bin/sh"]' files.tar my/files:1
```

Images are `linux/arm64`, as nearly all official ones have.

**Building images**, as `docker build` does, with BuildKit in a container
that lasts for one build ([decision 0026](decisions/0026-build.md)):

```sh
linoxs build -t my/app:1 .                    # the Dockerfile in this folder
linoxs build -t my/app:1 -f Dockerfile.prod --build-arg VERSION=2 --target final .
linoxs build --secret id=npm,src=$HOME/.npmrc -t my/app:1 .   # RUN --mount=type=secret,id=npm
linoxs build -o out --target assets .         # the files of a stage, not an image
linoxs run --rm my/app:1
```

**amd64 images, for compatibility only.** An image that has no arm64 version
runs under QEMU's user mode with `--platform linux/amd64`, as on Docker
Desktop. Every program is translated, several times slower, so use this only
when there is no arm64 image ([decision 0022](decisions/0022-amd64.md)):

```sh
linoxs run --rm --platform linux/amd64 alpine:3.21 uname -m      # x86_64
linoxs run --rm alpine:3.21 uname -m                             # aarch64: the name keeps both
linoxs environment new old debian:13 --platform linux/amd64       # an environment, amd64 throughout
```

In a compose file, `platform: linux/amd64` on a service does the same; the
project's other services stay arm64.

## Files and folders of the Mac

A folder or a single file, read-write or read-only. Owners and `chown` work
inside; on the Mac the files stay yours.

```sh
linoxs run -v ~/src:/src -w /src node:22-alpine npm test
linoxs run -v ~/notes.md:/notes.md:ro alpine:3 cat /notes.md
linoxs run --mount type=bind,source="$PWD",target=/work,readonly alpine:3 ls /work
linoxs run --tmpfs /scratch:size=1g alpine:3 df -h /scratch
```

Programs that watch files (inotify) hear of saves made on the Mac, in about
13 ms: `vite`, `webpack`, `nodemon`, `node --watch`, `cargo watch` reload as on
Linux.

```sh
linoxs run -it -v ~/site:/site -w /site -p 5173:5173 node:22 npx vite --host
```

## Named volumes

A disk of its own that outlives containers and keeps Linux owners: what
databases want.

```sh
linoxs volume create --size 20G pgdata           # or let -v make it (up to 100 GB)
linoxs volume update --size 50G pgdata           # a larger one, while nothing uses it
linoxs volume ls
linoxs run -v pgdata:/var/lib/postgresql/data ... postgres:17
linoxs volume rm pgdata
linoxs volume prune --all
```

A volume is in one machine at a time: a second one is refused with a message.

## Environments

A named Linux system that keeps its changes: install packages once, come back
tomorrow. It starts with the first program run in it (about 0.3 s) and stops
after the last.

```sh
linoxs environment new dev debian:13 -v ~/src:/src --size 64G
linoxs shell dev                                 # a login shell, as you
linoxs env run -u root dev apt-get install -y build-essential
linoxs env run dev make -C /src                      # in the same system
linoxs ls                                        # environments (containers: linoxs ps)
linoxs ls --format json
linoxs env start dev                                 # keep it up until stop
linoxs env stop dev
linoxs env rm dev                                    # and all in it

# Shared folders and files of an environment can change later
linoxs env update -v ~/notes.md:/home/me/notes.md dev
linoxs env update --volume-rm /home/me/notes.md dev
linoxs env update -m 8G --cpus 8 dev                 # from its next start

# A larger disk (16 GB unless environment new had --size), for one that is stopped.
# A limit: the Mac's file takes only what is used. It cannot shrink again.
linoxs env update --size 60G dev
```

A program in an environment that listens on a TCP port is on the Mac's
`localhost` by itself, with no `-p`:

```sh
linoxs env run dev python3 -m http.server 8000 &     # then http://localhost:8000
linoxs env port dev                                  # 8000/tcp -> 127.0.0.1:8000
```

Options given to `environment new` are kept for every run in it. Ubuntu, Fedora, Alpine
and the like work as environments too: any image.

## A project's own environment: linoxs.conf

A file in the project says what it needs. `linoxs up` makes the environment the
first time (showing the setup commands and asking first), then opens a shell.

```
# linoxs.conf
image debian:13
publish 3000:3000
volume pgdata:/var/lib/postgresql/data
env NODE_ENV=development
mem 4G
setup apt-get update && apt-get install -y nodejs npm
setup npm install
```

```sh
cd myproject
linoxs up                # a shell, the project at the same path
linoxs up npm test       # or a program; its exit status is passed on
linoxs up --yes          # without asking (CI)
```

## systemd and services

Optional, per environment. Services start with it and stop in order.

```sh
linoxs environment new srv debian:13 --init systemd
linoxs env run -u root srv apt-get install -y nginx postgresql
linoxs env start srv                                 # about 2.6 s with systemd
linoxs env run srv systemctl status nginx
linoxs env run srv journalctl -u postgresql
linoxs env stop srv                                  # systemd shuts down first
```

## Linux programs as Mac windows

Not X11 forwarding: a Wayland compositor drawn with Metal. Each program is a
Mac app with its own name, icon, menu bar (from the program's own menus), Dock
menu and windows. The clipboard, the keyboard layout, Retina scaling, full
screen and notifications are the Mac's. X11 programs work too, through
Xwayland.

Drags work between Linux programs, and between them and the Mac. A file
dropped on a Linux window, on a Linux app's Dock icon, or opened with the
Finder's Open With is opened where it is, at the same path as on the Mac: its
folder is shared with the environment until it stops (`linoxs env share`), so
what you save is in the Mac's file. Only a file right in your home folder, in
`/` or `/private/tmp`, goes in as a copy, into `~/Dropped`. A Linux file
dragged to the Finder is copied there.

A file or folder dropped into a file manager (Thunar, Dolphin) is copied into
the folder shown. Dolphin asks first: **Move Here takes the file off your
Mac**, so choose Copy Here. A file manager does not take a file that lies right
in your home folder, `/` or `/private/tmp`.

A folder can be shared with a running machine by hand too:

```sh
linoxs env share dev ~/Projects/site      # there as /Users/you/Projects/site
linoxs env share --ro dev ~/Pictures
```

A machine reaches only the Mac folders it was given (`-v`, `--root`,
`linoxs env share`, `--mac-files`), also as root in it.

Your home folder and drives, at the same paths as on the Mac, from an
environment's next start (on for desktops; the Linoxs app has a switch for
it on each environment's page):

```sh
linoxs environment new dev debian:13 --mac-files
linoxs env update --no-mac-files dev     # off again, from the next start
linoxs env run dev ls /Users/you ~/Mac /Volumes
```

`/Volumes` has the drives the Finder shows. To look at an environment's own
files, use a Linux file manager (`linoxs gui dev thunar`): the Finder does
not show them ([0024](decisions/0024-mac-home-and-drives.md)).

```sh
linoxs env run -u root dev apt-get install -y thunar mousepad gimp
linoxs gui dev thunar                            # a Mac window
linoxs gui dev gimp ~/picture.png
linoxs apps dev                                  # all its programs in ~/Applications/Linux/dev:
                                                 # Spotlight, Launchpad and the Dock know them
linoxs apps --rm dev                             # undo that
```

A program that another starts (Mousepad opened from Thunar, a program typed in
a Linux terminal) gets its own Mac app and Dock icon.

## Whole desktops

Xfce, KDE Plasma or GNOME, each in one Mac window, with its own panels and
windows inside. A few minutes and 1.5 to 3 GB the first time.

```sh
linoxs desktop new xf xfce
linoxs desktop new kde plasma
linoxs desktop new gn gnome          # with systemd, which GNOME needs
linoxs desktop kde 1440x900          # open it; the window is "KDE Plasma: kde"
linoxs desktop -e EDITOR=vim kde     # a variable for all its programs (also --env-file)
linoxs desktop add dev xfce          # a desktop in an environment that exists
linoxs apps kde                      # "KDE Plasma (kde)" in ~/Applications/Linux
```

Text copied on the Mac can be pasted in the desktop's programs, and the other
way.

## The GPU, sound, the clipboard, links

```sh
# Vulkan and GTK 4 on the Mac's GPU (brew install mesa); OpenGL 2.1 if asked
linoxs gui dev vkcube
linoxs gui -e LINOXS_OPENGL=gpu dev glxgears
linoxs env run dev vulkaninfo --summary              # without a window too, and over SSH

# Sound: PipeWire in the environment plays on the Mac's own output
linoxs env run -u root dev apt-get install -y pipewire pipewire-pulse wireplumber mpv
linoxs env run dev mpv ~/song.mp3
# and records from the Mac's microphone, which macOS asks you about once
linoxs env run -u root dev apt-get install -y pulseaudio-utils
linoxs env run dev parec --file-format=wav voice.wav     # Ctrl-C ends it
```

Once macOS allows the microphone, any program in any environment can record.

- The clipboard is one: text and pictures, both ways; the selection with the
  middle button too.
- In the Mac's Terminal, what tmux, Neovim and the like copy (OSC 52) in
  `linoxs shell`, `exec -it` or a container goes on the Mac's clipboard
  (`LINOXS_OSC52=0`: not; `=1`: in other terminals too). Not in a throwaway
  `linoxs run -it IMAGE`, whose terminal the kernel has directly.
- A link that a Linux program opens goes to the Mac's browser, mail to its mail
  program.
- Notifications from Linux programs are the Mac's, with their buttons.

## Editors and SSH

Each environment is an SSH host, `NAME.linoxs`, with no port opened and no
service running: `ssh` starts it on demand.

```sh
linoxs ssh dev                       # a shell over SSH
linoxs ssh dev uname -a
linoxs ssh --config                  # once: one Include line in ~/.ssh/config
ssh dev.linoxs                       # now any SSH tool knows it
scp file dev.linoxs:/tmp/
ssh -L 8000:localhost:8000 dev.linoxs
code --remote ssh-remote+dev.linoxs /src     # VS Code Remote-SSH (not yet tried)
```

VS Code's own server, in a browser:

```sh
linoxs run -d --name code -p 127.0.0.1:3000:3000 gitpod/openvscode-server
open http://127.0.0.1:3000/?folder=/home/workspace
```

## Compose files, without Docker

`linoxs compose` runs a `compose.yaml`: one machine for the project, each
service in namespaces of its own inside it, reaching the others by name
([decision 0021](decisions/0021-compose.md)).

```yaml
# compose.yaml
services:
  db:
    image: postgres:17-alpine
    environment:
      POSTGRES_PASSWORD: example
    volumes:
      - pgdata:/var/lib/postgresql/data
    healthcheck:
      test: pg_isready -U postgres
      interval: 2s
  adminer:
    image: adminer
    ports:
      - "8080:8080"
    depends_on:
      db: {condition: service_healthy}
volumes:
  pgdata:
```

```sh
linoxs compose up -d                 # the machine compose-FOLDER, once
open http://127.0.0.1:8080           # Adminer; the server is "db"
linoxs compose ps                    # db: running (healthy)
linoxs compose logs -f db
linoxs compose exec db psql -U postgres
linoxs compose down                  # -v: the volumes too
```

A whole application, a Python web service with PostgreSQL and Redis, is in
[examples/compose](../examples/compose/README.md).

## Compose files that build images

`build:` works with `linoxs compose`: `up` builds what is not there yet with
`linoxs build`, `up --build` builds again, and `linoxs compose build` builds
without starting anything. The image is the one `image:` names, else
`PROJECT-SERVICE`.

```yaml
services:
  web:
    build:
      context: ./web
      args: {PYTHON: "3.13"}
    ports: ["8080:8080"]
```

For what `linoxs compose` does not take, Docker's own daemon runs unchanged
in an environment, and Docker Compose with it, for compatibility:

```sh
linoxs environment new builder docker:dind -m 4G -p 8080:8080 -v "$PWD:/app"
linoxs env start builder
linoxs env exec -d builder dockerd
linoxs env exec builder sh -c 'until docker info >/dev/null 2>&1; do sleep 0.2; done'
linoxs env exec -it builder sh -c 'cd /app && docker compose up --build'
```

This keeps a second container runtime inside the machine, with its own
images and disk, so prefer `linoxs compose` whenever the file allows it.

## Keeping, copying, moving

```sh
linoxs backup dev dev.tar.gz         # all of it, while stopped or running
linoxs restore dev.tar.gz dev2
linoxs copy dev dev-experiment       # a copy in moments: the Mac's clone, no space at first
linoxs cp web:/etc/nginx/nginx.conf .        # out of a container, also if stopped
linoxs cp ./site.conf web:/etc/nginx/conf.d/
linoxs diff web                      # what changed against its image
```

## Looking inside

```sh
linoxs inspect web                   # docker's JSON
linoxs inspect -f '{{.State.Status}}' web
linoxs ps --in dev                   # its programs, and the memory each takes
linoxs ps -a --in compose-shop       # a Compose project's services, the same way
linoxs stats                         # CPU and memory of all that run
linoxs top dev
linoxs info
linoxs system df                     # what takes room on the Mac
```

## The Mac app

`build/host/Linoxs.app`: environments in a window. Each has a header with its
state, the memory, CPUs and disk it has, and buttons to start or stop it and to
open its desktop (or a shell); the rest — memory, CPUs, a larger disk, folders
shared, delete — is in the "⋯" menu. Make new environments and desktops too,
with what the command prints as it works.

Below the header is **Programs**: a grid of the environment's graphical programs,
each with its icon, that opens it as a Mac app (the same apps `linoxs apps` puts
in `~/Applications/Linux` for Spotlight). Click one to run it, starting the
environment first if it is stopped; a search box filters a long list. The grid
is built by `linoxs apps NAME` (the "Build List" button, or "Refresh App List"
in the menu), so it shows even while the environment is stopped and is empty
until that has run once. `linoxs apps NAME --format json` is the same list, which
the app reads.

The page of an environment or container that runs also lists what runs inside,
with the memory each takes, fresh every 5 seconds: its programs, the largest
first (processes of one name together), or a Compose project's services with
image, state, health and ports. `linoxs ps --in NAME` is the same list. The
memory is that of the programs, with their files that are in memory; what Linux
itself takes is only in the environment's total.

While it runs, its icon in the menu bar (filled when something runs) lists the
environments, those that run first with their programs and memory: each has
Terminal, its desktop if it has one, and Stop or Start; then Stop All, Open
Linoxs and Quit. The list is fresh every 5 seconds.

```sh
open build/host/Linoxs.app
```

## Housekeeping

```sh
linoxs system df
linoxs system prune                  # stopped containers, unused images
linoxs image prune -a
linoxs volume prune --all
```

`rm -rf ~/.linoxs` removes everything linoxs keeps.
