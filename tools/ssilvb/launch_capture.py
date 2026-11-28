"""Launch a v2.0.3 debug capture on Linux using an isolated copy of the supplied save."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import signal
import subprocess
import time
import tempfile
import zipfile


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--game", type=Path, required=True)
    parser.add_argument("--disc", type=Path, required=True)
    parser.add_argument(
        "--save", type=Path, required=True, help="GCI or exported .dusksave"
    )
    parser.add_argument("--slot", type=int, choices=(1, 2, 3), required=True)
    parser.add_argument("--out", type=Path, required=True, help="new output directory")
    parser.add_argument(
        "--mods",
        type=Path,
        default=Path.home() / ".local/share/TwilitRealm/Dusklight/mods",
    )
    parser.add_argument(
        "--camera", type=Path, help="camera.txt from an earlier capture of this save"
    )
    parser.add_argument("--cheap", action="store_true")
    parser.add_argument(
        "--gamescope", action="store_true", help="try the headless compositor"
    )
    args = parser.parse_args()
    if args.out.exists():
        parser.error("output directory already exists")
    # The user directory is temporary; keep the game log and console output beside the capture.
    logs = args.out.with_name(args.out.name + "-logs")
    logs.mkdir(parents=True)
    if not (args.game.is_file() and args.disc.is_file() and args.mods.is_dir()):
        parser.error("game, disc and installed mods are required")
    if args.save.suffix.lower() == ".dusksave":
        with zipfile.ZipFile(args.save) as bundle:
            data = bundle.read("save.gci")
    else:
        data = args.save.read_bytes()
    if len(data) < 64 or len(data) != 64 + int.from_bytes(data[56:58], "big") * 8192:
        parser.error("invalid GCI length")
    game = data[:4].decode("ascii")
    maker = data[4:6].decode("ascii")
    region = {"E": "USA", "P": "EUR", "J": "JAP"}.get(game[-1])
    if not region or not re.fullmatch("[A-Z0-9]{6}", game + maker):
        parser.error("invalid GCI identifier")
    title = data[8:40].split(b"\0", 1)[0].decode("ascii")
    filename = re.sub(r'[<>:"/\\|?*\x00-\x1f]', "_", f"{maker}-{game}-{title}") + ".gci"
    with tempfile.TemporaryDirectory(prefix="ssilvb-save-") as user:
        card = Path(user) / region / "Card A"
        card.mkdir(parents=True)
        (card / filename).write_bytes(data)
        cmd = [
            str(args.game.resolve()),
            "--user-dir",
            user,
            "--log-dir",
            str(logs.resolve()),
            "--mods",
            str(args.mods.resolve()),
            "--backend",
            "vulkan",
            "--dvd",
            str(args.disc.resolve()),
            "--load-save",
            str(args.slot),
        ]
        prefix = "mod.dev_automata_ssilvb."
        for value in [
            "backend.wasPresetChosen=true",
            # Not backend.skipPreLaunchUI: with more than one game mode registered (the bundled
            # randomizer adds one) that setting forces the prelaunch UI open, which skips the
            # memory card thread init, and --load-save then waits for the card forever.
            # A command-line disc with --load-save already skips the prelaunch UI.
            "video.rememberWindowSize=true",
            "video.lastWindowWidth=2560",
            "video.lastWindowHeight=1440",
            "game.internalResolutionScale=0",
            # A headless or unfocused window must not pause the scripted sequence.
            "game.pauseOnFocusLost=false",
            prefix + "captureMode=true",
            prefix + "quality=" + ("0" if args.cheap else "2"),
        ]:
            cmd += ["--cvar", value]
        if args.gamescope:
            cmd = [
                "gamescope",
                "--backend",
                "headless",
                "-w",
                "2560",
                "-h",
                "1440",
                "--",
                *cmd,
            ]
        env = dict(
            os.environ,
            SSILVB_CAPTURE_DIR=str(args.out.resolve()),
            VK_INSTANCE_LAYERS="VK_LAYER_KHRONOS_validation",
        )
        # The loader skips a missing layer silently; its layer log records activation.
        env.setdefault("VK_LOADER_DEBUG", "layer")
        if args.camera:
            env["SSILVB_CAMERA"] = str(args.camera.resolve())
        settings = {
            "slot": args.slot,
            "quality": "low" if args.cheap else "high",
            "save_sha256": hashlib.sha256(data).hexdigest(),
            "mods": {
                mod.name: hashlib.sha256(mod.read_bytes()).hexdigest()
                for mod in sorted(args.mods.glob("*.dusk"))
            },
        }
        # The host provides no quit service. Stop only the new capture process group.
        print("Launching:", " ".join(cmd), flush=True)
        console = (logs / "console.txt").open("w")
        with console, subprocess.Popen(
            cmd, env=env, start_new_session=True, stdout=console, stderr=subprocess.STDOUT
        ) as child:
            deadline = time.monotonic() + 900
            try:
                while not (args.out / "complete").exists():
                    if child.poll() is not None:
                        raise SystemExit(
                            f"Game exited before capture completed ({child.returncode})"
                        )
                    if time.monotonic() > deadline:
                        raise SystemExit("Capture timed out; inspect the game log")
                    time.sleep(0.25)
            finally:
                if child.poll() is None:
                    os.killpg(child.pid, signal.SIGTERM)
                    try:
                        child.wait(5)
                    except subprocess.TimeoutExpired:
                        os.killpg(child.pid, signal.SIGKILL)
                        child.wait()
        (args.out / "settings.json").write_text(json.dumps(settings, indent=2) + "\n")


if __name__ == "__main__":
    main()
