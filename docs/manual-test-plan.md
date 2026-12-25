# Manual test plan

For the command split (decision 0028) and the features around it, and for
sound recording (decision 0018, 25 Dec 2026), on a real Mac with the screen
unlocked. The automated sets (`tools/test-all.sh`) cover
most of the command line; this is about what they cannot judge: windows,
sound, sleep, and whether it feels right. About 1.5 to 2 hours, plus downloads.

Tick `[x]` what works. For a failure, note the step, what you saw, and the
output.

## 0. Set up

```sh
cd ~/linoxs
make -s -j8 -C host
export PATH="$PWD/build/host:$PATH"
```

The guest was rebuilt on 24 Dec 2026 and has all of the above; only the host
is built here. Machines that were already running keep the old guest: stop them
first (`linoxs env ls`, `linoxs ps`).

This uses your own store, `~/.linoxs`. Everything made here starts with `mt-`,
so that nothing of yours is touched. Do the parts in order; later ones use what
earlier ones made.

- [ ] `linoxs --help` lists environments with `linoxs env ...`

## 1. Containers, as docker's

```sh
linoxs run --rm alpine:3 uname -m
linoxs run -d --name mt-web -p 8080:80 nginx:alpine
sleep 2
curl -s http://localhost:8080 | head -4
linoxs ps
linoxs logs mt-web
linoxs exec mt-web nginx -v
linoxs stats --no-stream
linoxs stop mt-web
linoxs start mt-web
linoxs restart mt-web
linoxs pause mt-web
linoxs unpause mt-web
linoxs cp mt-web:/etc/nginx/nginx.conf /tmp/mt-nginx.conf
```

- [ ] `aarch64`; nginx's page; `mt-web` in `ps` as Up
- [ ] the log shows your `curl`
- [ ] every other command prints what docker would, with no error

```sh
linoxs create --name mt-later alpine:3 echo hi
linoxs start -a mt-later
linoxs rm mt-later
```

- [ ] prints `hi`

## 2. Environments

```sh
linoxs env new mt-dev debian:13
linoxs env ls
linoxs env run mt-dev sh -c 'echo kept > ~/mark; id -un'
linoxs env run mt-dev sh -c 'cat ~/mark'
linoxs shell mt-dev
```

- [ ] `env ls` lists `mt-dev`, not `mt-web`
- [ ] you are `root`, and the file is still there on the second run
- [ ] the shell has a prompt, line editing, Ctrl-C, and resizes with the window

```sh
linoxs env start mt-dev
linoxs env exec mt-dev uname -r
linoxs env top mt-dev
linoxs env stats --no-stream
linoxs ps --in mt-dev
linoxs env update -m 3G --cpus 2 mt-dev
linoxs env stop mt-dev
linoxs env run mt-dev sh -c 'nproc; grep MemTotal /proc/meminfo'
linoxs env update --size 40G mt-dev
linoxs env run mt-dev df -h /
```

- [ ] 2 CPUs and about 3 GB after the update; the disk is about 40 GB

```sh
linoxs env copy mt-dev mt-copy
linoxs env backup mt-dev /tmp/mt-dev.tar.gz
linoxs env restore /tmp/mt-dev.tar.gz mt-restored
linoxs env run mt-copy sh -c 'cat ~/mark'
linoxs env run mt-restored sh -c 'cat ~/mark'
linoxs env rename mt-copy mt-renamed
linoxs env rm mt-renamed mt-restored
rm /tmp/mt-dev.tar.gz
```

- [ ] both print `kept`

## 3. The split: what must be refused

Each of these must fail, say what to type instead, and change nothing.

```sh
linoxs stop mt-dev
linoxs rm -f mt-dev
linoxs exec mt-dev true
linoxs run mt-dev true
linoxs env stop mt-web
linoxs env rm -f mt-web
linoxs env run mt-web true
linoxs rm -f mt-web mt-dev
linoxs create mt-x --image alpine:3
```

- [ ] all refused, each message helpful
- [ ] `linoxs ps` still shows `mt-web`, `linoxs env ls` still shows `mt-dev`
      (the two-name `rm` removed neither)

Then judge the wording and habits:

- [ ] typing `env` for environments feels natural, not a chore
- [ ] no message left you unsure what to do next

## 4. Mac files and sharing

```sh
mkdir -p ~/mt-share && echo from-mac > ~/mt-share/a
linoxs run --rm -v ~/mt-share:/s alpine:3 sh -c 'cat /s/a; echo from-linux > /s/b'
cat ~/mt-share/b
linoxs env start mt-dev
linoxs env share mt-dev ~/mt-share
linoxs env exec mt-dev cat ~/mt-share/a
linoxs env stop mt-dev
linoxs env update --mac-files mt-dev
linoxs env run mt-dev sh -c 'ls ~/Mac | head; ls /Volumes'
linoxs env update --no-mac-files mt-dev
```

- [ ] both directions work; files on the Mac are owned by you
- [ ] with Mac files, your home folder and drives are there

## 5. Volumes, networks, a database

```sh
linoxs network create mt-net
linoxs run -d --name mt-db --network mt-net -v mt-pg:/var/lib/postgresql/data -e POSTGRES_PASSWORD=x postgres:17-alpine
linoxs logs -f mt-db
```

Ctrl-C once it says it is ready to accept connections.

```sh
linoxs run --rm --network mt-net -e PGPASSWORD=x postgres:17-alpine psql -h mt-db -U postgres -c 'select version()'
linoxs rm -f mt-db
linoxs network rm mt-net
linoxs volume rm mt-pg
```

- [ ] the logs stream; the other container reaches the database by name

## 6. Images and build

```sh
mkdir -p /tmp/mt-build && printf 'FROM alpine:3\nRUN echo built > /made\nCMD ["cat","/made"]\n' > /tmp/mt-build/Dockerfile
linoxs build -t mt/app:1 /tmp/mt-build
linoxs run --rm mt/app:1
linoxs images
linoxs rmi mt/app:1
rm -r /tmp/mt-build
```

- [ ] prints `built`

## 7. Compose

```sh
mkdir -p /tmp/mt-compose && printf 'services:\n  web:\n    image: nginx:alpine\n    ports: ["8081:80"]\n  idle:\n    image: alpine:3\n    command: sleep 1000\n' > /tmp/mt-compose/compose.yaml
cd /tmp/mt-compose
linoxs compose -p mt-proj up -d
linoxs compose ls
linoxs compose -p mt-proj ps
curl -s http://localhost:8081 | head -4
linoxs env ls
linoxs compose -p mt-proj logs web
linoxs compose -p mt-proj stop
linoxs compose -p mt-proj start
linoxs compose -p mt-proj down
cd ~/linoxs
```

- [ ] `compose ls` lists the project; `compose ps` both services
- [ ] `env ls` does **not** list `compose-mt-proj`
- [ ] `down` leaves nothing: `linoxs compose ls` no longer lists it
- [ ] does this shape (projects separate from environments) feel right?

## 8. A project file, SSH, systemd

```sh
mkdir -p ~/mt-project && printf 'image alpine:3\nsetup echo set-up > /made\n' > ~/mt-project/linoxs.conf
cd ~/mt-project
linoxs up cat /made
cd ~/linoxs
linoxs ssh mt-dev uname -a
linoxs env new mt-srv debian:13 --init systemd
linoxs env run -u root mt-srv apt-get update
linoxs env run -u root mt-srv apt-get install -y systemd-sysv dbus
linoxs env stop mt-srv
linoxs env start mt-srv
linoxs env run mt-srv systemctl is-system-running
linoxs env stop mt-srv
```

- [ ] `up` shows the setup command and asks before running it
- [ ] SSH works; systemd says `running` (or `starting`, then `running`)

Until it is installed, linoxs says that systemd is not there and runs without
it. An `env stop` that says `is not running` is harmless.

## 9. The Mac app

```sh
open build/host/Linoxs.app
```

New environment `mt-app` (image `alpine:3`), from the **+** menu:

- [ ] the command shown under the form is `linoxs environment new mt-app ...`
- [ ] it appears in the list; **containers do not** (`mt-web` is not there)

On its page:

- [ ] **Start** and **Shut Down** work, and the dot and status follow
- [ ] **Open Shell** opens a Terminal in it
- [ ] ⋯ → **Memory** and **CPUs** change the chips
- [ ] ⋯ → **Share a Folder or File…**, then start it: it is under `/mnt`
- [ ] ⋯ → **Share a Folder Now…** while it runs
- [ ] ⋯ → **Your Mac Home & Drives** toggles
- [ ] ⋯ → **Resize Disk…** (stopped) gives the new size
- [ ] with programs running, the card below lists them with their memory
- [ ] the menu bar icon: Start, Stop, Terminal, Stop All
- [ ] ⋯ → **Delete…** asks, then removes it

Judge the layout:

- [ ] is anything missing, confusing or ugly?
- [ ] containers are not in the app: is that what you want?

## 10. Windows, apps and desktops

```sh
linoxs env run -u root mt-dev sh -c 'apt-get update && apt-get install -y thunar mousepad foot vulkan-tools mesa-vulkan-drivers'
linoxs gui mt-dev thunar
```

- [ ] a Mac window with its own Dock icon and menu bar; resize, full screen
- [ ] copy and paste text both ways between Linux and the Mac
- [ ] drag `~/mt-share/a` from the Finder onto a Mousepad window: it opens, and
      saving changes the Mac's file
- [ ] drag a file from Thunar to the Finder: it is copied out
- [ ] drag `~/mt-share/a` from the Finder into a Thunar folder: it is copied
      there, and stays on the Mac
- [ ] the same into Dolphin (if installed): choose **Copy Here** (Move Here
      would take the file from the Mac)

A file lying right in your home folder is not taken by a file manager; that is
known.

```sh
linoxs apps mt-dev
```

- [ ] the programs are in Spotlight; one opens from there
- [ ] in the app, mt-dev's page shows the program grid, search works, a tile opens

```sh
linoxs apps --rm mt-dev
linoxs desktop new mt-desk xfce
linoxs desktop mt-desk 1440x900
```

This takes a few minutes and about 1.5 GB.

- [ ] the desktop draws; a terminal in it works; logging out closes the window
- [ ] in the app: **Open Desktop**, and ⋯ → **Desktop Size**

## 11. GPU and sound (needs `brew install mesa`)

```sh
linoxs env run mt-dev vulkaninfo --summary
linoxs env run -u root mt-dev sh -c 'apt-get install -y pipewire pipewire-pulse wireplumber pulseaudio-utils mpv sound-theme-freedesktop'
linoxs env stop mt-dev
linoxs env run mt-dev mpv /usr/share/sounds/freedesktop/stereo/complete.oga
```

- [ ] the device is `Venus (Apple M...)`
- [ ] you hear the sound

```sh
linoxs env run mt-dev sh -c 'parec --file-format=wav /tmp/mic.wav & sleep 5; kill $!; paplay /tmp/mic.wav'
```

Speak while it records. This is the first time the real microphone is used.

- [ ] macOS asks to use the microphone (for Terminal or `linoxs`)
- [ ] you hear yourself, at the right pitch and without crackle
- [ ] the Mac's orange microphone dot goes out when recording ends

For video, put one with speech in `~/mt-share` and put its name for `FILE`:

```sh
linoxs env start mt-dev
linoxs env share mt-dev ~/mt-share
linoxs gui mt-dev mpv ~/mt-share/FILE
```

- [ ] lips and voice stay together (the sound may be about 0.1 s late)
- [ ] once the microphone is allowed, nothing turns it on that you did not ask
      to record (watch the orange dot, on the desktop of part 10 too)

### OpenGL 3 (optional)

Only with the driver that was built by hand, in `build/kk`. linoxs does not use
it otherwise (decision 0014).

```sh
linoxs env stop mt-dev
LINOXS_GPU_DRIVER=$HOME/linoxs/build/kk/obj/src/kosmickrisp/vulkan/libvulkan_kosmickrisp.dylib linoxs env start mt-dev
linoxs env run -u root mt-dev apt-get install -y mesa-utils
linoxs env run -e LINOXS_OPENGL=gpu -e LIBGL_ALWAYS_SOFTWARE=0 -e MESA_LOADER_DRIVER_OVERRIDE=zink mt-dev eglinfo -B -p surfaceless
linoxs env stop mt-dev
```

- [ ] `OpenGL core profile version: 3.3`, and the renderer names `Venus (Apple M...)`

## 12. Sleep and restart

The least proven part.

```sh
linoxs run -d --name mt-tick --restart unless-stopped alpine:3 sh -c 'while :; do date; sleep 5; done'
linoxs env start mt-dev
linoxs env exec -d mt-dev sleep 100000
linoxs autostart on
```

Close the lid for at least 10 minutes, then:

```sh
linoxs logs --tail 5 mt-tick
linoxs env exec mt-dev date
curl -s http://localhost:8080 | head -1
linoxs run --rm alpine:3 wget -qO- https://example.com | head -2
```

- [ ] both machines still answer, with the right time
- [ ] published ports and the network work again

Restart the Mac (or log out and in), then `linoxs ps` in a new Terminal (set
`PATH` again):

- [ ] `mt-tick` is running again by itself
- [ ] then `linoxs autostart off`

## 13. Clean up

```sh
linoxs rm -f mt-web mt-tick
linoxs env rm -f mt-dev mt-srv mt-desk mt-app mt-project
linoxs env ls
rm -r ~/mt-share ~/mt-project /tmp/mt-compose /tmp/mt-nginx.conf
```

`mt-project` is the environment that `linoxs up` made, named after its folder.
An error that `mt-app` does not exist is expected if the app deleted it.

- [ ] `linoxs ps -a` and `linoxs env ls` show nothing starting with `mt-`

## Notes

| Step | What happened |
|---|---|
| | |
