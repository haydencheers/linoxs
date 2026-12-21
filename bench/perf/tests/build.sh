# SPDX-License-Identifier: GPL-2.0
# Compile 40 C files, a git repository of 2000 files, an archive
. /t/sh.inc
mkdir /var/w; cd /var/w
python3 - <<'PY'
for i in range(40):
    with open(f"f{i}.c", "w") as f:
        f.write("#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n")
        for j in range(150):
            f.write(f"int f{i}_{j}(int a,int b){{int s=0;for(int k=a;k<b;k++){{s+=k*{j}^(s>>3);if(s>{i*j})s-=b;}}return s;}}\n")
import os
os.mkdir("repo")
for i in range(2000):
    os.makedirs(f"repo/d{i%40}", exist_ok=True)
    open(f"repo/d{i%40}/{i}", "w").write(f"file {i}\n" * 50)
PY
echo 'all: $(patsubst %.c,%.o,$(wildcard *.c))' >Makefile
took build_make_j4 1 make -s -j4 CFLAGS=-O2
cd repo; export HOME=/tmp GIT_AUTHOR_NAME=t GIT_AUTHOR_EMAIL=t@example.invalid GIT_COMMITTER_NAME=t GIT_COMMITTER_EMAIL=t@example.invalid
commit() { git init -q . && git add . && git commit -q -m x; }
took build_git_commit 1 commit
took build_git_status 5 git status --short
pack() { tar -czf /tmp/x.tgz /usr/include; }
took build_tar_gzip 1 pack
