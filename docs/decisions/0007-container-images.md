# 0007: Container images

Date: 2026-12-19. Status: accepted for M6 (first part).

## Decision

**A separate program, `linoxs-image`** (`image/linoxs-image.swift`), owns
the image store: pull, load, list, and "give me the directory of this
image". The CLI runs it for `--image` and knows nothing about registries.
It is Swift because HTTPS, JSON and SHA-256 are in macOS's own frameworks;
it needs no package.

**The store** is `~/.linoxs` (or `LINOXS_HOME`): `blobs/sha256/` (configs
and layers as fetched), `refs/` (name to image), `images/ID/`
(`rootfs.ext4` and the config as small files: `env`, `workdir`, `user`,
`entrypoint`, `cmd`). It is not in `~/Library/Application Support`
because the path goes on the kernel command line, which splits on spaces.
A new blob or image is built under `tmp/` and renamed into place, so a
killed pull leaves nothing half-made.

**Layers are unpacked by a linoxs guest.** `linoxs-unpack`
(`guest/unpack/`) runs mke2fs on a sparse file attached as `/dev/ubda`
and applies the layers, chrooted into the new filesystem. A Linux kernel
then handles owners, modes, case, hard links, extended attributes and odd
names, none of which macOS can store faithfully, and a hostile layer is
confined to a VM that sees only the layers and the new disk.

**One read-only ext4 file per image**, under an overlay whose upper layer
is a tmpfs. Runs of the same image share the file. Writes go to guest
memory and are gone at exit; keeping them is the plan's "Environments".

**As `docker run`, not as `linoxs run --root`:** with `--image` the
current directory is not mounted, the working directory is the image's
(else `/`), and PROGRAM is a path in the image.

**Removal.** `linoxs rmi` forgets names, then deletes the images and blobs
that no remaining name uses. It takes the store's lock exclusively; pulls
and lookups share it.

**Trust.** Every blob and manifest is checked against its digest; the tag
itself is trusted to the registry over HTTPS (plain HTTP only for
localhost). The registry's token is not sent on to a redirect's host.

**Logins** (added 19 Dec 2026). `linoxs login [-u USER] [--password-stdin]
[REGISTRY]` tries the login, then saves it in the macOS keychain ("linoxs
registry login"), and never in a file unless `LINOXS_LOGINS` names one:
passwords are readable there, so that is for tests and for use without a
keychain. The password goes to the registry, or to the token service that the
registry names, over HTTPS (plain HTTP only between programs on this Mac).
Docker's own saved logins are not read. linoxs is not signed with a
developer's certificate, so after it was built anew macOS can ask whether it
may use the saved login.

## Not done

- `push`. Logins other than a name with a password or token.
- Layers are kept after unpacking, so an image takes its compressed and its
  unpacked size until `linoxs rmi` removes it.
- One ext4 file per image, not per layer: images that share layers share
  the download but not the unpacked copy.
- Namespaces and cgroup limits around our own runs. One image is one VM, so
  there is nothing else to be isolated from. The kernel has them, and stock
  runc and dockerd work inside a run (`tools/m6/docker-test.sh`).
- Volumes that an image declares (`VOLUME`). Docker gives them a separate
  filesystem; here they are part of the overlay. Software that needs a real
  filesystem there (dockerd) needs a mount.
- File data is aligned to ext4's 4 KiB blocks, not to 16 KiB. Sharing
  macOS's file cache with the guest (plan B.1b) needs 16 KiB alignment;
  options then are ext4 `bigalloc` with 16 KiB clusters (more space for
  small files) or another format. An image can be rebuilt from its kept
  layers, so this can be decided later.
- `build/guest/unpack-root` holds Debian's mke2fs (GPL-2) and libraries
  (some LGPL) as separate files, with their copyright files. Distributing
  it would need their source offered too (get advice first).
