# SPDX-License-Identifier: GPL-2.0
"""Run a command on a terminal of its own, as a person would; copy its output.

    python3 -I tools/lib/on-tty.py SECONDS COMMAND [ARG...]

Exit status: the command's, or 124 if it had not ended after SECONDS.
"""
import os
import pty
import select
import signal
import sys
import time

end = time.time() + float(sys.argv[1])
pid, fd = pty.fork()
if pid == 0:
    os.execvp(sys.argv[2], sys.argv[2:])
while True:
    left = end - time.time()
    if left <= 0 or not select.select([fd], [], [], left)[0]:
        os.kill(pid, signal.SIGKILL)
        os.close(fd)        # hangs up whatever is left on the terminal
        os.waitpid(pid, 0)
        sys.exit(124)
    try:
        data = os.read(fd, 65536)
    except OSError:
        data = b""
    if not data:
        break
    sys.stdout.buffer.write(data)
    sys.stdout.buffer.flush()
status = os.waitpid(pid, 0)[1]
sys.exit(os.WEXITSTATUS(status) if os.WIFEXITED(status) else 128 + os.WTERMSIG(status))
