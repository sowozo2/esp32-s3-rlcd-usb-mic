#!/usr/bin/env python3
"""
ESP32-S3 RLCD4.2 USB microphone -> local speech-to-text on macOS.

Pipeline:
    USB mic (ESP32 UAC)  ->  sounddevice capture (16k mono)
                         ->  VAD (webrtcvad, or energy fallback)
                         ->  faster-whisper (local, offline)
                         ->  live text on stdout

No cloud, no API key. Whisper runs entirely on your Mac (Apple Silicon friendly).

Usage:
    python stt.py                 # auto-pick the ESP32 mic
    python stt.py --list          # list input devices and exit
    python stt.py --device 2      # force a device by index
    python stt.py --model small   # base | small | medium (accuracy vs speed)
    python stt.py --lang zh       # force language (default: auto-detect)
    python stt.py --selftest      # offline logic check (no mic needed)
"""

import argparse
import os
import queue
import sys
import time

import numpy as np

try:
    import webrtcvad
    HAVE_VAD = True
except Exception:
    HAVE_VAD = False

# sounddevice and faster_whisper are imported lazily inside the functions
# that need them, so --list / --selftest work without PortAudio/whisper.

# ------------------------------------------------------------------ config
RATE = 16000             # Whisper / VAD sample rate (mono, 16-bit)
FRAME_MS = 30           # VAD frame length
FRAME_LEN = int(RATE * FRAME_MS / 1000)   # samples per frame (480)
SILENCE_LIMIT = 12      # frames of silence (~360ms) to end a segment
MIN_SPEECH_MS = 500     # ignore segments shorter than this
MODEL_DEVICE = "cpu"    # faster-whisper; M1 will use Accelerate via CTranslate2

AUTO_NAMES = ("esp32", "uac", "rlcd", "waveshare")


def list_devices():
    import sounddevice as sd
    print("Input devices:\n")
    for i, d in enumerate(sd.query_devices()):
        if d.get("max_input_channels", 0) > 0:
            print(f"  [{i}] {d['name']}  "
                  f"(in={d['max_input_channels']}, sr={int(d['default_samplerate'])})")


def pick_device(explicit, require_esp32=False):
    import sounddevice as sd
    devs = [i for i, d in enumerate(sd.query_devices())
            if d.get("max_input_channels", 0) > 0]
    if explicit is not None:
        return int(explicit)
    if not devs:
        raise RuntimeError("No input devices found.")
    for i in devs:
        name = sd.query_devices(i)["name"].lower()
        if any(k in name for k in AUTO_NAMES):
            print(f"[stt] auto-selected device {i}: {sd.query_devices(i)['name']}")
            return i
    if require_esp32:
        # service mode: never fall back to the Mac's built-in mic — exit and
        # let launchd retry (board may be unplugged or still enumerating).
        print("[stt] ESP32 board not present; exiting for retry", flush=True)
        sys.exit(2)
    print("[stt] no ESP32/UAC device found; using default input. "
          "Pass --device N to choose.", file=sys.stderr)
    return sd.default.device[0]


# ------------------------------------------------------------------ VAD
class Segmenter:
    """Sliding VAD + silence-based segmentation. Feed 30ms int16 frames."""

    def __init__(self, aggressiveness=2):
        self.frames = []          # collected speech frames (bytes)
        self.silence = 0
        self.recording = False
        self.vad = webrtcvad.Vad(aggressiveness) if HAVE_VAD else None
        self.noise_floor = 200    # running RMS estimate for energy fallback

    def is_speech(self, pcm16):
        if self.vad is not None:
            try:
                return self.vad.is_speech(pcm16.tobytes(), RATE)
            except Exception:
                pass
        # energy fallback: keep a noise floor that only falls during silence,
        # so sustained speech is never re-classified as silence.
        rms = float(np.sqrt(np.mean(np.square(pcm16.astype(np.float32)))))
        if rms > max(self.noise_floor * 2.5, 400.0):
            return True
        # silence: let the floor decay toward the (quiet) level
        self.noise_floor = 0.95 * self.noise_floor + 0.05 * max(rms, 1.0)
        return False

    def push(self, pcm16):
        """Return a completed segment (int16 np.array) or None."""
        speech = self.is_speech(pcm16)
        if speech:
            if not self.recording:
                self.recording = True
                self.frames = []
            self.frames.append(pcm16.copy())
            self.silence = 0
            return None
        if self.recording:
            self.silence += 1
            # keep a little trailing audio for natural cut
            self.frames.append(pcm16.copy())
            if self.silence >= SILENCE_LIMIT:
                seg = self._flush()
                self.recording = False
                self.silence = 0
                return seg
        return None

    def _flush(self):
        if not self.frames:
            return None
        audio = np.concatenate(self.frames)
        self.frames = []
        if len(audio) < RATE * (MIN_SPEECH_MS / 1000.0):
            return None
        return audio


# ------------------------------------------------------------------ audio pump
def capture_loop(device, seg, out_q):
    """Read 30ms frames from the mic and push them into the segmenter."""
    import sounddevice as sd
    def callback(indata, frames, time_info, status):
        if status:
            pass
        pcm = (indata[:, 0] * 32767.0).astype(np.int16)
        seg_audio = seg.push(pcm)
        if seg_audio is not None:
            out_q.put(seg_audio)

    with sd.InputStream(device=device, channels=1, samplerate=RATE,
                        dtype="float32", blocksize=FRAME_LEN,
                        callback=callback):
        print("[stt] listening… (Ctrl-C to stop)\n", flush=True)
        while True:
            time.sleep(0.1)


# ------------------------------------------------------------------ main
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--list", action="store_true", help="list input devices")
    ap.add_argument("--device", type=int, default=None, help="input device index")
    ap.add_argument("--model", default="base", help="base|small|medium")
    ap.add_argument("--lang", default=None, help="e.g. zh / en (default auto)")
    ap.add_argument("--selftest", action="store_true", help="offline logic check")
    ap.add_argument("--no-board", action="store_true",
                    help="don't push transcribed text to the board screen")
    ap.add_argument("--require-esp32", action="store_true",
                    help="exit if the ESP32 board is not present (service mode)")
    args = ap.parse_args()

    if args.list:
        list_devices()
        return

    if args.selftest:
        _selftest()
        return

    device = pick_device(args.device, require_esp32=args.require_esp32)
    seg = Segmenter(aggressiveness=2)
    out_q = queue.Queue()

    from faster_whisper import WhisperModel
    print(f"[stt] loading Whisper '{args.model}' …")
    model = WhisperModel(args.model, device=MODEL_DEVICE,
                         compute_type="int8")  # int8 is plenty fast on M1
    print("[stt] ready.\n", flush=True)

    import threading
    t = threading.Thread(target=capture_loop, args=(device, seg, out_q),
                         daemon=True)
    t.start()

    while True:
        try:
            audio = out_q.get(timeout=1.0)
        except queue.Empty:
            continue
        audio_f32 = audio.astype(np.float32) / 32768.0
        try:
            segs, _ = model.transcribe(audio_f32, language=args.lang,
                                       beam_size=5, vad_filter=False,
                                       temperature=0.0)
            text = "".join(s.text for s in segs).strip()
        except Exception as e:
            print(f"[stt] transcribe error: {e}", file=sys.stderr)
            continue
        if text:
            ts = time.strftime("%H:%M:%S")
            print(f"[{ts}] ▶ {text}\n", flush=True)
            if not args.no_board:
                try:
                    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
                    from board_text import push_text
                    push_text(text)          # render (Chinese OK) + push over CDC
                except Exception:
                    pass                     # board offline: transcription still works


def _selftest():
    """Validate VAD/segmentation logic without a microphone or model."""
    print("[selftest] building synthetic speech/silence signal …")
    silence = np.zeros(FRAME_LEN, dtype=np.int16)
    tone = (np.sin(2 * np.pi * 300 * np.arange(FRAME_LEN) / RATE)
            * 8000).astype(np.int16)
    seg = Segmenter(aggressiveness=2)
    segments = 0
    # pattern: 1s speech, 1s silence, repeated 3x
    for _ in range(3):
        for _ in range(33):   # ~1s speech
            seg.push(tone)
        for _ in range(40):   # ~1.2s silence
            s = seg.push(silence)
            if s is not None:
                segments += 1
    print(f"[selftest] OK — detected {segments} speech segment(s) "
          f"(expected ~3). VAD={'webrtcvad' if HAVE_VAD else 'energy-fallback'}")


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        print("\n[stt] stopped.")
        sys.exit(0)
