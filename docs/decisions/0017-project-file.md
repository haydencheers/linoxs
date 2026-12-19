# 0017: a project's environment in a file

Status: in use, 20 Dec 2026 (plan D.3).

## Decision

A file `linoxs.conf` in a project says which environment it needs. `linoxs up`
makes it, runs its set-up commands, and opens a shell in it; later only the shell.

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
linoxs up                # a shell
linoxs up npm test       # or a program; its exit status is passed on
```

- **One line for each setting, in the words of `linoxs create`**: `image` (the only
  one needed), `publish`, `env`, `env-file`, `volume`, `mem`, `cpus`, `size`,
  `workdir`, `user`, `hostname`, `add-host`, `tmpfs`, `shm-size`, `ulimit`,
  `sysctl`, `dns`, `no-net`. `name` names the environment; else the folder does.
  Anything else is an error, so that nothing is left out without a word.
- **The project's folder is `/work`**, and `up` starts where one is in it. The file
  is also found from a folder below. Paths in it start at the project.
- **`setup` lines** run in order as root, once, without input. If one fails, the
  next `up` starts again with the first, so they should bear being run twice.
- **If the file changes later**, `up` says so and goes on with what there is: to
  make it again throws away what is in the environment, which only the user may do
  (`linoxs rm`, then `linoxs up`). Data that must outlive this belongs in a named
  volume.
- It is an environment like others: `shell`, `gui`, `ssh`, `stop`, `rm`.

## Trust

The file comes with the project, perhaps from a stranger. It can share folders of
the Mac and run commands that can change the project's files. So before anything is
done the first time, `up` shows the file and asks. It says which folders and files
lie outside the project, also through a link in it. Characters that cannot be seen,
or that could make a line look like another, are refused. `--yes` is for scripts;
without a terminal and without it nothing is done. What is agreed to is the text
that was shown: it is read once.

It does not check what the setup commands do. They run in Linux, with the project
and the shared folders in reach, and the network.

## Not chosen: devcontainer.json

Many projects have one already. But it is a large standard: features from a
registry, Dockerfiles, Compose, editor extensions, six kinds of commands. A part of
it would fail for many projects, or worse, seem to work with something missing. It
could still be read later and turned into the same settings.

## Limits

- A project that is moved or renamed on the Mac gets a new environment; the old one
  stays until `linoxs rm`.
- Several services: Compose in an environment (plan D.4).
