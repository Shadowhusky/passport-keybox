"""Claude Code runs this when it waits for its owner, so that the badge can answer. `keybox agents on` puts it into the settings.

It hands the question to the hub and waits. Without a hub it ends at once, and the question is only answered in the terminal.
"""
import os
import socket
import sys

SOCKET = os.environ.get("KEYBOX_AGENTS_SOCKET") or os.path.expanduser("~/.config/keybox/agents.sock")


def main() -> None:
    given = sys.stdin.buffer.read().replace(b"\n", b"")
    with socket.socket(socket.AF_UNIX) as hub:
        hub.settimeout(3)
        hub.connect(SOCKET)
        hub.sendall(given + b"\n")
        hub.settimeout(None)
        answer = b"".join(iter(lambda: hub.recv(4096), b""))
    if answer and sys.argv[1:] == ["stop"]:
        sys.stderr.buffer.write(answer)
        sys.stderr.flush()
        sys.exit(2)             # with asyncRewake this wakes the session, and it reads what stands above
    sys.stdout.buffer.write(answer)


if __name__ == "__main__":
    try:
        main()
    except OSError:
        pass
