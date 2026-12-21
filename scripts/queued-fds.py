import os
import re
from pathlib import Path

rows = []
for proc in Path('/proc').glob('[0-9]*'):
    try:
        if proc.stat().st_uid != os.getuid():
            continue
        comm = (proc / 'comm').read_text(errors='replace').strip()
        if comm == 'pipewire':
            for line in (proc / 'limits').read_text().splitlines():
                if line.startswith('Max open files'):
                    print(proc.name, comm, line)
        for fd in (proc / 'fdinfo').iterdir():
            try:
                data = fd.read_bytes()
                m_fds = re.search(rb'^scm_fds:\s+(\d+)', data, re.M)
                m_ino = re.search(rb'^ino:\s+(\d+)', data, re.M)
                if m_fds:
                    count = int(m_fds.group(1))
                    if count > 0:
                        inode = int(m_ino.group(1)) if m_ino else 0
                        rows.append((count, proc.name, comm, fd.name, inode))
            except OSError:
                pass
    except OSError:
        pass

print("Queued PID Process FD Inode (shared sockets may repeat, hidden processes may be missed)")
for row in sorted(rows, reverse=True):
    print(*row)
