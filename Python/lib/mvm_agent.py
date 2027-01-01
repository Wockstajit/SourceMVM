"""Talk to a running SOURCE:MVM CS2 over its command port (AgentCommand.cpp, Platform/AgentWire.h).

One Game is one CS2 copy. Its connection stays open and a thread keeps reading it, because the
engine writes console output synchronously: a reader that falls behind makes the game hitch.
"""

import base64
import json
import queue
import re
import secrets
import socket
import threading
import time

PIECE = 200          # base64 characters a line; the CS2 console cuts a line at 255 bytes
MAX_REPLY = 8 * 1024 * 1024

# Offline replays only: nothing here may take the game to a server or load outside code.
FORBIDDEN = re.compile(
    r"^\s*(connect\w*|disconnect|matchmaking\w*|mm_\w+|sv_password|rcon\w*|password|host_workshop\w*|"
    r"steam\w*|plugin_\w+|mirv_exec|mirv_loadlibrary|quit|exit|killserver)\b", re.I)


class GameError(RuntimeError):
    """The game refused a request, or could not be reached."""


def encode_request(nonce: str, args: list[str]) -> bytes:
    """The console lines that carry one request."""
    body = json.dumps(args, ensure_ascii=False).encode("utf-8")
    text = base64.urlsafe_b64encode(body).rstrip(b"=").decode("ascii")
    lines = [f"mirv_filmmaker agent {nonce} + {text[i:i + PIECE]}" for i in range(0, len(text), PIECE)]
    lines.append(f"mirv_filmmaker agent {nonce} go")
    return ("\n".join(lines) + "\n").encode("ascii")


def decode_reply(pieces: list[str]) -> dict:
    text = "".join(pieces)
    return json.loads(base64.urlsafe_b64decode(text + "=" * (-len(text) % 4)).decode("utf-8", errors="replace"))


def path_document(markers: list[dict], smooth: bool = True) -> dict:
    """A camera path as project.mvm stores it: Manual speed, Live timing."""
    return {"version": 2, "speedMode": 0, "timing": 0, "interp": int(smooth), "constSpeed": 1, "autoSnap": 0,
            "selected": 0, "markers": markers}


def check_command(line: str) -> str:
    line = line.strip()
    if not line or "\n" in line or "\r" in line or "\0" in line:
        raise ValueError("Each command must be one non-empty line")
    # The hook runs its own mirv_ commands whole; the engine splits on ';'.
    parts = [line] if line.lower().startswith("mirv_") else line.split(";")
    for part in parts:
        if FORBIDDEN.match(part):
            raise ValueError(f"Not available here (offline replay work only): {part.strip()}")
    return line


class Game:
    def __init__(self, port: int = 29010, host: str = "127.0.0.1"):
        self.port, self.host = port, host
        self._socket = None
        self._waiting: dict[str, tuple[list[str], queue.Queue]] = {}
        self._lock = threading.Lock()

    def _connect(self) -> socket.socket:
        with self._lock:
            if self._socket is not None:
                return self._socket
            net = socket.create_connection((self.host, self.port), timeout=3)
            net.settimeout(None)
            net.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            self._socket = net
        threading.Thread(target=self._read, args=(net,), daemon=True).start()
        return net

    def _read(self, net: socket.socket) -> None:
        pending = b""
        try:
            while part := net.recv(65536):
                *lines, pending = (pending + part).split(b"\n")
                for line in lines:
                    at = line.find(b"MVM_AGENT ")
                    if at < 0:
                        continue
                    fields = line[at:].decode("ascii", errors="replace").split()
                    if len(fields) != 3:
                        continue
                    waiting = self._waiting.get(fields[1])
                    if waiting is None:
                        continue
                    if fields[2] == "END":
                        waiting[1].put(True)
                    elif len(waiting[0]) * PIECE < MAX_REPLY:
                        waiting[0].append(fields[2])
        except OSError:
            pass
        self.close(net)

    def close(self, net: socket.socket | None = None) -> None:
        with self._lock:
            if net is not None and net is not self._socket:
                return
            net, self._socket = self._socket, None
        if net is not None:
            net.close()
        for _, done in list(self._waiting.values()):
            done.put(False)

    def request(self, action: str, *args: str, timeout: float = 20) -> dict:
        nonce = secrets.token_hex(8)
        pieces: list[str] = []
        done: queue.Queue = queue.Queue()
        self._waiting[nonce] = (pieces, done)
        try:
            self._connect().sendall(encode_request(nonce, [action, *map(str, args)]))
            if not done.get(timeout=timeout):
                raise ConnectionError("CS2 closed the connection")
            result = decode_reply(pieces)
        except (OSError, queue.Empty, ValueError) as error:
            self.close()
            raise GameError(
                f"No SOURCE:MVM reply on port {self.port}. Start CS2 with game_launch, or wait for it to "
                f"finish loading. If this was a write, check the scene before repeating it. ({error!r})"
            ) from error
        finally:
            self._waiting.pop(nonce, None)
        if not result.get("ok"):
            raise GameError(result.get("error", "The game refused the request"))
        return result

    def run(self, *lines: str, timeout: float = 20) -> list[dict]:
        """Run console lines in order. Hook commands reply with their whole output; engine commands
        are queued, so their effect shows a frame or more later."""
        return self.request("run", *(check_command(line) for line in lines), timeout=timeout)["results"]

    def say(self, *lines: str, timeout: float = 20) -> str:
        """run(), as text; raises when a command could not run at all."""
        results = self.run(*lines, timeout=timeout)
        for result in results:
            if "error" in result:
                raise GameError(f"{result['command']}: {result['error']}")
        return "".join(result["output"] for result in results)

    def status(self) -> dict:
        return self.request("status")

    def wait(self, ready, timeout: float, what: str, every: float = 0.25) -> dict:
        """Poll status() until ready(status)."""
        deadline = time.monotonic() + timeout
        while True:
            status = self.status()
            if ready(status):
                return status
            if time.monotonic() > deadline:
                raise GameError(f"{what} did not happen within {timeout:g} s; status: {status}")
            time.sleep(every)

    def seek(self, tick: int, stall: float = 30) -> dict:
        """Go to a demo tick and stay paused there. A converted demo has few keyframes, so the first
        seek can replay minutes of it: this gives up only when the tick stands still for `stall` s.
        Just after a map switch the game can jump back to where the replay was, so a seek counts only
        once it has held for a moment."""
        for _ in range(3):
            self.pause()  # a seek from a playing demo resumes by itself about two seconds later
            self.run(f"demo_gototick {int(tick)}")
            last, moved = None, time.monotonic()
            while abs((now := self.status()["tick"]) - tick) > 2:
                if now != last:
                    last, moved = now, time.monotonic()
                elif time.monotonic() - moved > stall:
                    raise GameError(f"The seek to tick {tick} stopped at {now}")
                time.sleep(0.25)
            self.pause()
            time.sleep(0.6)
            status = self.status()
            if status["paused"] and abs(status["tick"] - tick) <= 2:
                return status
        raise GameError(f"The replay does not stay at tick {tick}; it is at {status['tick']}")

    def pause(self, timeout: float = 10) -> dict:
        """Pause the replay. demo_pause is a toggle, so it is only sent while the replay plays."""
        deadline = time.monotonic() + timeout
        while not (status := self.status())["paused"]:
            if time.monotonic() > deadline:
                raise GameError("The replay did not pause")
            self.run("demo_pause")
            time.sleep(0.3)
        return status

    def quit(self, timeout: float = 25) -> None:
        """Close the game with the console quit. Its output is read until it hangs up, because the
        engine writes synchronously and a reader that leaves early can lose the command."""
        self.close()
        deadline = time.monotonic() + timeout
        try:
            with socket.create_connection((self.host, self.port), timeout=3) as net:
                net.sendall(b"quit\n")
                while time.monotonic() < deadline:
                    net.settimeout(max(0.1, deadline - time.monotonic()))
                    if not net.recv(65536):
                        return
        except TimeoutError:
            pass
        except ConnectionResetError:
            return
        except OSError as error:
            raise GameError(f"CS2 on port {self.port} cannot be reached: {error}") from error
        raise GameError(f"CS2 on port {self.port} is still open {timeout:g} s after quit")
