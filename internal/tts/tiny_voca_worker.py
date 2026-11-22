#!/usr/bin/env python3
"""Resident tiny-voca-zh synthesis and playback worker daemon.
Keeps the ONNX model loaded in memory for sub-30ms synthesis, eliminating per-sentence cold starts.
"""

import io
import json
import os
import signal
import subprocess
import sys
import tempfile
import time

try:
    import numpy as np
    import onnxruntime as ort
    import soundfile as sf
except ImportError as e:
    sys.stderr.write(f"Missing dependency: {e}\n")
    sys.exit(1)

# Ensure tiny_voca_zh package is on sys.path
SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
TINY_VOCA_ROOT = "/Users/fx/wk/github/tiny-voca-zh"
if os.path.exists(os.path.join(TINY_VOCA_ROOT, "src")):
    sys.path.insert(0, os.path.join(TINY_VOCA_ROOT, "src"))

try:
    from tiny_voca_zh.text import phonemize
except ImportError:
    # Minimal fallback phonemizer if package import fails
    phonemize = None

VOICE_SLOTS = {
    "F1": 0, "F2": 0, "F3": 0, "FEMALE": 0, "SERENA": 0,
    "M1": 1, "M2": 1, "MALE": 1, "UNCLE_FU": 1,
}

VOICE_CONFIGS = {
    "F1": {"slot": 0, "pitch_shift": -0.0265, "pitch_range": 1.0, "speed": 1.0},
    "F2": {"slot": 0, "pitch_shift": -0.3036, "pitch_range": 0.95, "speed": 0.985},
    "F3": {"slot": 0, "pitch_shift": 0.1165, "pitch_range": 1.20, "speed": 1.03},
    "M1": {"slot": 1, "pitch_shift": 0.0740, "pitch_range": 0.95, "speed": 1.0},
    # Persona mappings
    "WHALE": {"slot": 0, "pitch_shift": 0.1165, "pitch_range": 1.20, "speed": 1.05}, # F3 灵动少女
    "COMPANION": {"slot": 0, "pitch_shift": -0.3036, "pitch_range": 0.95, "speed": 0.98}, # F2 知心成熟
    "GIRLFRIEND": {"slot": 0, "pitch_shift": -0.0265, "pitch_range": 1.0, "speed": 1.0}, # F1 贴心温柔
    "JARVIS": {"slot": 1, "pitch_shift": 0.0740, "pitch_range": 0.95, "speed": 1.0}, # M1 沉稳干练
    "ROASTER": {"slot": 1, "pitch_shift": 0.1000, "pitch_range": 1.10, "speed": 1.10}, # M1 活力毒舌
}

class ResidentTtsDaemon:
    def __init__(self, model_path: str, config_path: str = ""):
        self.model_path = model_path
        self.session = None
        self.current_player = None
        self.current_wav_path = None
        self.sample_rate = 24000
        self.init_model()

    def init_model(self):
        opts = ort.SessionOptions()
        opts.inter_op_num_threads = 2
        opts.intra_op_num_threads = 4
        opts.graph_optimization_level = ort.GraphOptimizationLevel.ORT_ENABLE_ALL
        self.session = ort.InferenceSession(self.model_path, sess_options=opts, providers=["CPUExecutionProvider"])
        sys.stderr.write(f"[TinyVocaDaemon] Loaded ONNX model from {self.model_path} into memory\n")
        sys.stderr.flush()

    def stop_current_playback(self):
        if self.current_player is not None:
            try:
                if self.current_player.poll() is None:
                    self.current_player.terminate()
                    self.current_player.wait(timeout=0.2)
            except Exception:
                try:
                    self.current_player.kill()
                except Exception:
                    pass
            self.current_player = None

        if self.current_wav_path and os.path.exists(self.current_wav_path):
            try:
                os.remove(self.current_wav_path)
            except Exception:
                pass
            self.current_wav_path = None

    def synthesize(self, text: str, voice_name: str = "F1", user_speed: float = 1.0):
        if not phonemize:
            raise RuntimeError("phonemize module not available")

        p = phonemize(text)
        tokens = np.array([p.ids], dtype=np.int64)
        stress = np.array([p.stress], dtype=np.int64)

        v_upper = voice_name.upper().strip()
        cfg = VOICE_CONFIGS.get(v_upper, VOICE_CONFIGS["F1"])
        slot = cfg["slot"]
        pitch_shift = cfg["pitch_shift"]
        pitch_range = cfg["pitch_range"]
        speed = cfg["speed"] * user_speed

        inputs = {
            "tokens": tokens,
            "stress": stress,
            "voice": np.array([slot], dtype=np.int64),
            "speed": np.array([speed], dtype=np.float32),
            "pitch_shift": np.array([pitch_shift], dtype=np.float32),
            "pitch_range": np.array([pitch_range], dtype=np.float32),
        }

        outputs = self.session.run(None, inputs)
        audio = outputs[0][0] # shape [samples]
        return audio

    def handle_speak(self, req_id: str, text: str, voice: str, speed: float):
        self.stop_current_playback()
        text = text.strip()
        if not text:
            self.respond({"event": "done", "id": req_id, "duration_s": 0.0})
            return

        t0 = time.time()
        try:
            audio = self.synthesize(text, voice, speed)
        except Exception as e:
            self.respond({"event": "error", "id": req_id, "error": str(e)})
            return

        synth_ms = (time.time() - t0) * 1000
        dur_s = float(len(audio)) / self.sample_rate

        # Write to temporary wav file for clean native playback
        with tempfile.NamedTemporaryFile(suffix=".wav", delete=False) as tmp:
            tmp_path = tmp.name
            sf.write(tmp_path, audio, self.sample_rate, format="WAV")

        self.current_wav_path = tmp_path

        # Play audio natively via afplay on macOS (or aplay/paplay on Linux)
        play_cmd = ["/usr/bin/afplay", tmp_path] if sys.platform == "darwin" else ["aplay", "-q", tmp_path]
        try:
            self.current_player = subprocess.Popen(play_cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            ret = self.current_player.wait()
            self.stop_current_playback()
            if ret == 0 or ret == -signal.SIGTERM:
                self.respond({
                    "event": "done",
                    "id": req_id,
                    "synth_ms": synth_ms,
                    "duration_s": dur_s,
                    "interrupted": (ret != 0)
                })
            else:
                self.respond({
                    "event": "done",
                    "id": req_id,
                    "synth_ms": synth_ms,
                    "duration_s": dur_s,
                    "interrupted": True
                })
        except Exception as e:
            self.stop_current_playback()
            self.respond({"event": "error", "id": req_id, "error": str(e)})

    def respond(self, data: dict):
        line = json.dumps(data, ensure_ascii=False)
        sys.stdout.write(line + "\n")
        sys.stdout.flush()

    def run(self):
        self.respond({"event": "ready", "sample_rate": self.sample_rate})
        for line in sys.stdin:
            line = line.strip()
            if not line:
                continue
            try:
                msg = json.loads(line)
            except Exception as e:
                self.respond({"event": "error", "error": f"Invalid JSON: {e}"})
                continue

            cmd = msg.get("cmd")
            req_id = msg.get("id", "")
            if cmd == "speak":
                text = msg.get("text", "")
                voice = msg.get("voice", "F1")
                speed = float(msg.get("speed", 1.0))
                self.handle_speak(req_id, text, voice, speed)
            elif cmd == "stop":
                self.stop_current_playback()
                self.respond({"event": "stopped", "id": req_id})
            elif cmd == "ping":
                self.respond({"event": "pong", "id": req_id})
            elif cmd == "quit":
                self.stop_current_playback()
                self.respond({"event": "bye"})
                break

if __name__ == "__main__":
    weights_dir = "/Users/fx/wk/github/tiny-voca-zh/weights"
    if len(sys.argv) > 1:
        weights_dir = sys.argv[1]

    onnx_path = os.path.join(weights_dir, "tiny-voca-zh.onnx")
    if not os.path.exists(onnx_path):
        onnx_path = os.path.join(weights_dir, "tiny_voca_zh.onnx")

    if not os.path.exists(onnx_path):
        sys.stderr.write(f"Error: model file not found in {weights_dir}\n")
        sys.exit(1)

    daemon = ResidentTtsDaemon(onnx_path)
    daemon.run()
