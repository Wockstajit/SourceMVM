#!/usr/bin/env python3
"""Behavior checks for the agent client (Python/lib/mvm_agent.py) and the take checks in
Python/cinematics/film.py. A small local server stands in for the game."""

from pathlib import Path
import base64
import contextlib
import csv
import json
import socket
import sys
import tempfile
import threading

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / "Python" / "lib"), str(ROOT / "Python" / "cinematics")]
import film  # noqa: E402
import mvm_agent  # noqa: E402
from mvm_agent import Game, GameError  # noqa: E402


def refused(call, *args, error=(GameError, ValueError)) -> bool:
    try:
        call(*args)
    except error:
        return True
    return False


# Every request line fits the 255-byte console, whatever the length or language of the command.
long_text = 'mirv_filmmaker x "é;' + "y" * 5000 + '"'
lines = mvm_agent.encode_request("abc", ["run", long_text]).decode("ascii").splitlines()
assert all(len(line) < 255 for line in lines)
assert lines[-1] == "mirv_filmmaker agent abc go"
body = "".join(line.split(" + ")[1] for line in lines[:-1])
assert json.loads(base64.urlsafe_b64decode(body + "=" * (-len(body) % 4))) == ["run", long_text]

# Offline work only: nothing may join a server or hide behind a ';'.
for bad in ("connect 1.2.3.4", "echo a; connect 1.2.3.4", "quit", "", "a\nb"):
    assert refused(mvm_agent.check_command, bad), bad
for good in ("demo_pause", "mirv_filmmaker look a;b"):
    assert mvm_agent.check_command(good) == good


class FakeGame:
    """Answers requests the way AgentCommand.cpp does, with a toggling demo_pause."""

    def __init__(self):
        self.tick, self.paused, self.said, self.refuse = 10, False, [], None
        self.server = socket.create_server(("127.0.0.1", 0))
        self.port = self.server.getsockname()[1]
        threading.Thread(target=self.serve, daemon=True).start()

    def serve(self):
        with contextlib.suppress(OSError):  # the test closes the server at the end
            while True:
                net, _ = self.server.accept()
                threading.Thread(target=self.talk, args=(net,), daemon=True).start()

    def talk(self, net):
        pieces = {}
        with contextlib.suppress(ConnectionError), net, net.makefile("rb") as stream:
            for raw in stream:
                words = raw.decode("ascii").split()
                if words == ["quit"]:
                    return
                nonce = words[2]
                if words[3] == "+":
                    pieces.setdefault(nonce, []).append(words[4])
                    continue
                text = "".join(pieces.pop(nonce))
                answer = self.answer(json.loads(base64.urlsafe_b64decode(text + "=" * (-len(text) % 4))))
                out = base64.urlsafe_b64encode(json.dumps(answer).encode()).decode().rstrip("=")
                for i in range(0, len(out), 200):
                    net.sendall(f"noise\nMVM_AGENT {nonce} {out[i:i + 200]}\n".encode())
                net.sendall(f"MVM_AGENT {nonce} END\n".encode())

    def answer(self, args):
        if args[0] == "status":
            return {"ok": True, "tick": self.tick, "paused": self.paused}
        results = []
        for line in args[1:]:
            self.said.append(line)
            if line == "demo_pause":
                self.paused = not self.paused
            elif line.startswith("demo_gototick "):
                self.tick = int(line.split()[1])
            output = "environment: Scene belongs to another map." if line == self.refuse else "z" * 3000
            results.append({"command": line, "output": output})
        return {"ok": True, "results": results}


fake = FakeGame()
game = Game(fake.port)
assert len(game.say("one", "two")) == 6000

# demo_pause toggles: a seek leaves the replay paused whether it was playing or paused before.
for _ in range(2):
    status = game.seek(500)
    assert status["paused"] and status["tick"] == 500
assert fake.said.count("demo_pause") == 1

# A look is bound to the map first, and a line the game refuses stops the take.
fake.said.clear()
film.apply_look(game, ["mirv_filmmaker environment on"])
assert fake.said == ["mirv_filmmaker environment bind", "mirv_filmmaker environment on"]
fake.refuse = "mirv_filmmaker environment on"
assert refused(film.apply_look, game, [fake.refuse], error=GameError)

game.quit(timeout=5)  # returns once the game hangs up
fake.server.close()


def write_take(folder: Path, shift: float = 0, frames: int = 8) -> Path:
    folder.mkdir()
    with open(folder / "frames.csv", "w", newline="") as file:
        out = csv.writer(file)
        out.writerow(["demo_tick", "camera_x", "camera_y", "camera_z", "pitch", "yaw", "roll", "fov"])
        for i in range(frames):
            out.writerow([100 + i // 4, i + shift, 0, 0, 0, 179.9 + i * 0.1, 10, 62])
    return folder


# Two takes match only with the same frames and the same camera.
with tempfile.TemporaryDirectory() as folder:
    folder = Path(folder)
    first = write_take(folder / "a")
    assert film.same_camera(first, write_take(folder / "b"))["match"]
    assert not film.same_camera(first, write_take(folder / "c", shift=2))["match"]
    assert not film.same_camera(first, write_take(folder / "d", frames=7))["match"]

print("mvm-agent-tests: ok")
