# linoxs compared with docker

What carries over from docker, what works differently, and what linoxs does
not do. The command-by-command, option-by-option list is
[docker-cli.md](docker-cli.md), checked against docker 29.10.2 by
`tools/m6/docker-inventory.py`; `tools/m6/container-test.sh` runs the same
command lines with real docker and with linoxs and compares their output.

## How it is built differently

| | Docker Desktop, OrbStack, Colima | Apple `container` | linoxs |
|---|---|---|---|
| Linux kernel | one, in a VM that runs all the time | one per container, in its own VM | one per container or environment, inside an ordinary Mac process |
| Background service | a daemon and its VM | a system service | none |
| Installed | an app or package | a package | nothing: built and run from a folder |
| Isolation between containers | namespaces in one kernel | a VM each | a kernel and a process each |
| Memory | a VM's, managed by that VM | a VM's for each container | the process's; freed memory goes back to macOS within seconds |
| Linux programs with windows | not part of it | no | Mac apps, GPU, sound, desktops |

## The same as docker

- `run`, with almost all of its options: `-it`, `-d`, `--rm`, `--name`, `-e`,
  `--env-file`, `-p`, `-P`, `-v`, `--mount`, `--tmpfs`, `-w`, `-u`,
  `--entrypoint`, `-h`, `--add-host`, `--dns`, `--health-*`, `--label`,
  `--read-only`, `--cap-add`/`--cap-drop`, `--ulimit`, `--stop-signal`,
  `--cidfile` and more.
- The containers' life: `create`, `start`, `stop`, `restart`, `kill`, `wait`,
  `pause`, `unpause`, `rm`, `rename`, `ps`, `logs`, `exec`, `attach`, `top`,
  `stats`, `port`, `inspect` (docker's JSON and `-f` templates), `cp`,
  `export`, `diff`, `container prune`.
- Images from any registry (Docker Hub, ghcr.io, private ones with `login`):
  `pull`, `images`, `rmi`, `tag`, `history`, `push`, `save`, `load`, `import`,
  `image prune`.
- Named volumes and their commands; `system df`, `system prune`, `info`.
- Exit status, output and error behaviour of the commands, as far as the
  comparison tests reach.
- Compose files: `linoxs compose` runs them without Docker, one machine for
  the whole project ([decision 0021](decisions/0021-compose.md)), health
  checks, `depends_on` conditions and `build:` included.
  [Example](../examples/compose/README.md).
- Building images: `linoxs build`, with BuildKit, docker's own builder, in a
  container for each build ([decision 0026](decisions/0026-build.md)).

## Different

- **Every container is its own machine.** `--cpus` and `-m` are its CPUs and
  memory, not a limit on a share: 512 MB by default (environments 2 GB).
  `update` applies from its next start.
- **The main program is not process 1**: linoxs's init is. `--init` is always
  so. A program without a SIGTERM handler ends at once on `stop`.
- **A run without a name or `-d` keeps nothing**, as with `--rm`.
- **`--privileged` is always so**, within its own machine; there is nothing
  outside it to reach. Of the Mac's files it reaches only the folders it was
  given (`-v`, `--root`, `linoxs share`), also as root: the Mac process
  refuses the rest, and symbolic links out of them (decision 0023).
  Environments may have the Mac's home folder and drives (`--mac-files`,
  decision 0024); containers never.
- **Each container has its own disk**, not a layer: `diff` compares with the
  image and takes a few seconds.
- **Environments** (`linoxs environment new`) are linoxs's own: kept systems
  that start on first use, with systemd if asked, an SSH host each, shared
  Mac folders and files that can change later (`update -v`), `backup`,
  `restore` and `copy`.
- **Mac folders keep your ownership.** `chown` works inside; on the Mac the
  files stay yours. Changes made on the Mac reach inotify watchers inside.
- **System calls are slower**, about 800 ns against docker's 70 in a VM, so
  servers that make many small calls run at 0.3 to 0.6 of the speed
  ([performance](performance.md)).

- The Mac is `host.linoxs.internal`, not `host.docker.internal`; add the
  latter where needed with `--add-host host.docker.internal:host-gateway`.
- No API or socket: tools that talk to Docker's daemon (and mounting
  `docker.sock` into a container) do not work. Run `docker:dind` for those.

## Not supported

| | |
|---|---|
| Building images: `commit`, `bake`, `--platform linux/amd64` builds | Not done: `linoxs build` builds Dockerfiles for arm64 (decision 0026) |
| x86-64 (`linux/amd64`) images, at speed | `--platform linux/amd64` runs them under QEMU, for compatibility only: several times slower (decision 0022) |
| `--ip`, `--link`, `--network host` | Containers reach each other by name on networks of `linoxs network create` (decision 0020); and `linoxs compose` gives a project's services one network |
| Swarm, `service`, `stack`, `secret`, `config`, `node` | No |
| `events`, `context`, `plugin`, `checkpoint`, `search`, `manifest` | No daemon to ask; no CRIU |
| Mac devices: `--device`, `--gpus` | No. Programs with windows get the GPU through `linoxs gui` |
| cgroup sharing: `--cpu-shares`, `--cpuset-*`, `--blkio-*`, `--pid`, `--ipc`, `--userns` | Each container is a machine of its own; nothing to share with |
| `--log-driver` | Output is kept in one file, as docker's default |
| Swap: `--memory-swap`, `--memory-swappiness` | No swap |
| Published UDP ports with `-P` | `-p` with the port given |
| Intel Macs, macOS before 26 | No |
