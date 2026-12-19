# Docker's command line and ours

Every command and option of docker 29.10.2 (the client in the image
`docker:cli`, 19 Dec 2026), and what linoxs does with it (plan B.5).
`tools/m6/docker-inventory.py` checks this file: that nothing of docker's is
missing, and that `linoxs run` accepts or refuses each option as said here.

- **same**: does what docker's does, as far as its user can tell
- **differs**: accepted, with another effect, given in the notes
- **no**: refused with an error; does not fit linoxs, or has no use here
- **to do**: refused today; useful, planned
- **out**: out of scope (building images; the owner, 19 Dec 2026)

No option is ignored without a note here. What docker calls a container is
either a one-off run or an environment in linoxs; which of docker's words
should mean which is the decision still to be made (B.5b). Rows marked *(b)*
wait for it.

## Commands

A row covers all options of its command, unless a section below lists them.
`docker container X` is the same as `docker X`, and `docker image X` as
`docker X`, with `image ls` for `images`, `image rm` for `rmi`, and
`container ls` for `ps`. linoxs has neither long form yet: to do.

| docker | linoxs | Notes |
|---|---|---|
| `run` | differs | Below. Nothing is kept after the program ends, as with `--rm`. The first word may also be an environment's name |
| `create` | differs | *(b)* Takes a name and `--image`; docker's takes an image and `--name` |
| `start` | differs | *(b)* An environment; its own command does not run, it waits for `run` and `shell` |
| `stop` | differs | *(b)* An environment; no `--signal`, `--timeout` |
| `rm` | differs | *(b)* An environment; no `--force`, `--link`, `--volumes` |
| `ps` | to do | *(b)* `linoxs ls` lists environments |
| `exec` | to do | *(b)* `linoxs run NAME PROGRAM`, `linoxs shell NAME` |
| `attach` | to do | *(b)* Needs `run -d` |
| `logs` | to do | *(b)* Needs `run -d` |
| `inspect` | to do | |
| `cp` | to do | A shared folder does it today |
| `kill` | to do | |
| `wait` | to do | |
| `restart` | to do | `stop`, then `start` |
| `stats` | to do | `linoxs ls` shows memory and disk |
| `top` | to do | `linoxs run NAME ps` |
| `port` | to do | |
| `rename` | to do | |
| `update` | to do | Memory and CPUs of an environment, at its next start |
| `export` | to do | With D.5, backup of an environment |
| `diff` | to do | |
| `pause`, `unpause` | to do | |
| `images` | differs | Below; other columns |
| `pull` | same | Below |
| `load` | differs | Below; takes a file and a name |
| `rmi` | differs | Below; also removes layers nothing uses |
| `login`, `logout` | same | Below; the password goes to the macOS keychain |
| `push`, `tag`, `save` | to do | |
| `history` | to do | |
| `image prune`, `container prune` | to do | |
| `volume create`, `volume ls`, `volume rm` | same | Below |
| `volume inspect`, `volume prune` | to do | |
| `volume update` | no | Swarm |
| `version`, `info`, `system info` | to do | |
| `system df`, `system prune` | to do | |
| `events`, `system events` | no | No daemon that sees everything |
| `search` | no | Docker Hub's website does it |
| `network connect`, `network create`, `network disconnect`, `network inspect`, `network ls`, `network prune`, `network rm` | to do | With D.4 |
| `compose` | no | Docker's own runs in an environment: `examples/compose` (D.4) |
| `import` | to do | `linoxs load` takes images, not plain file trees |
| `build`, `builder`, `buildx`, `bake`, `commit`, `image build`, `container commit` | out | |
| `manifest` | out | Images for several kinds of CPU |
| `checkpoint` | no | Needs CRIU; experimental in docker |
| `context` | no | There is no daemon to choose |
| `plugin` | no | |
| `config`, `node`, `secret`, `service`, `stack`, `swarm` | no | Swarm: clusters of machines |

## Options of `run`

`create` takes the same, with the same answers.

| Option | linoxs | Notes |
|---|---|---|
| `--add-host` | same | |
| `--annotation` | no | Metadata for docker's runtimes |
| `--attach` | to do | Standard input, output and error are always attached |
| `--blkio-weight`, `--blkio-weight-device` | no | Shares of a disk between containers; each run has its own |
| `--cap-add` | same | Programs have all capabilities, in a machine of their own, so it matters only after `--cap-drop ALL` |
| `--cap-drop` | same | |
| `--cgroup-parent`, `--cgroupns` | no | One machine for each run |
| `--cidfile` | to do | *(b)* There is no ID |
| `--cpu-count`, `--cpu-percent`, `--io-maxbandwidth`, `--io-maxiops`, `--isolation` | no | Windows only |
| `--cpu-period`, `--cpu-quota` | to do | `--cpus` |
| `--cpu-rt-period`, `--cpu-rt-runtime` | no | |
| `--cpu-shares` | no | Shares between containers; macOS divides the CPUs |
| `--cpus` | differs | The number of CPUs the machine has, whole; docker's is a limit on time |
| `--cpuset-cpus`, `--cpuset-mems` | no | macOS chooses the cores |
| `--detach` | to do | *(b)* |
| `--detach-keys` | to do | With `attach` |
| `--device`, `--device-cgroup-rule` | no | No devices of the Mac are passed on |
| `--device-read-bps`, `--device-read-iops`, `--device-write-bps`, `--device-write-iops` | no | |
| `--dns`, `--dns-option`, `--dns-search` | same | |
| `--domainname` | same | |
| `--entrypoint` | same | |
| `--env`, `--env-file` | same | |
| `--expose` | to do | Only informs; needed by `--publish-all` |
| `--gpus` | no | B.3c |
| `--group-add` | same | |
| `--health-cmd`, `--health-interval`, `--health-retries`, `--health-start-interval`, `--health-start-period`, `--health-timeout`, `--no-healthcheck` | to do | Wait for `run -d`: nobody asks for the health of a run in the foreground |
| `--help` | same | |
| `--hostname` | same | |
| `--init` | differs | Ignored: always so |
| `--interactive` | differs | Ignored: input is always passed on |
| `--ip`, `--ip6`, `--link-local-ip`, `--mac-address`, `--network-alias`, `--link` | to do | With D.4; docker itself calls `--link` old |
| `--ipc`, `--pid`, `--userns`, `--uts` | no | Nothing to share them with |
| `--label` | differs | Ignored: no list shows it |
| `--label-file` | to do | With labels |
| `--log-driver`, `--log-opt` | to do | With `logs` |
| `--memory` | differs | The machine's memory; docker's is a limit. Default 512 MB (environments 2 GB), not all there is |
| `--memory-reservation`, `--memory-swap`, `--memory-swappiness` | no | No swap |
| `--mount` | differs | `bind`, `volume`, `tmpfs`; not their less common options, which are refused |
| `--name` | differs | *(b)* Ignored |
| `--network` | differs | `none`, `bridge`, `default`; others are refused |
| `--oom-kill-disable`, `--oom-score-adj` | no | |
| `--pids-limit` | same | |
| `--platform` | same | `linux/arm64` only; others are refused |
| `--privileged` | differs | Ignored: always so, within the run's own machine |
| `--publish` | same | |
| `--publish-all` | to do | |
| `--pull` | differs | `missing`; others are refused |
| `--quiet` | differs | Ignored: the progress lines stay |
| `--read-only` | same | |
| `--restart` | differs | `no`; others are refused |
| `--rm` | differs | Ignored for images: always so. Refused for an environment |
| `--runtime` | no | |
| `--security-opt` | differs | `no-new-privileges`; turning seccomp, AppArmor or SELinux off is accepted, as there is none; a seccomp profile is refused |
| `--shm-size` | differs | Without it `/dev/shm` may use half of the memory; docker's has 64 MB |
| `--sig-proxy` | differs | Always so; `false` is refused |
| `--stop-signal`, `--stop-timeout` | to do | With `stop` |
| `--storage-opt` | no | `linoxs create --size` |
| `--sysctl` | same | Any the kernel has: docker allows some only |
| `--tmpfs` | same | |
| `--tty` | differs | Ignored: there is a terminal if linoxs has one |
| `--ulimit` | same | |
| `--umask` | same | |
| `--use-api-socket` | no | |
| `--user` | same | |
| `--volume` | same | A missing folder is made, as docker does |
| `--volume-driver` | no | |
| `--volumes-from` | to do | |
| `--workdir` | same | |

Ours, not docker's: `--image`, `--root`, `--disk`, `--mem`, `--no-net`,
`--no-cwd`, `--debug`, and `--size` for `create`.

## Options of other commands that linoxs has

| Command | same | to do | no |
|---|---|---|---|
| `images` | | `--all`, `--digests`, `--filter`, `--format`, `--no-trunc`, `--quiet`, `--tree` | |
| `pull` | | `--platform`, `--quiet` | `--all-tags` |
| `load` | | `--input`, `--quiet` | `--platform` |
| `rmi` | | `--force`, `--no-prune` | `--platform` |
| `login` | `--password`, `--password-stdin`, `--username` | | |
| `volume create` | | `--label` | `--driver`, `--opt`, and swarm's: `--availability`, `--group`, `--limit-bytes`, `--required-bytes`, `--scope`, `--secret`, `--sharing`, `--topology-preferred`, `--topology-required`, `--type` |
| `volume ls` | `--quiet` | `--filter`, `--format` | `--cluster` |
| `volume rm` | | `--force` | |
| `start` | | `--attach`, `--interactive`, `--detach-keys` | `--checkpoint`, `--checkpoint-dir` |
| `stop` | | `--signal`, `--timeout` | |
| `rm` | | `--force`, `--volumes` | `--link` |
