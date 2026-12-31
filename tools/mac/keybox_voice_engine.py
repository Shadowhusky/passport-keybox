"""Text to speech with MOSS-TTS-Nano, on the CPU. Runs in the packages that `keybox voice install` put aside, never inside the hub.

stdin: one JSON per line, {"job": 1, "voice": "Ava", "text": ["A sentence.", ...]}; a newer line ends the older job.
stdout: job (u32), number of bytes (u32), then 16 kHz mono s16 samples; 0 bytes when the job is over.
"""
import json
import os
import queue
import struct
import sys
import threading
from pathlib import Path

import numpy as np
import onnxruntime as ort
import sentencepiece

FRAMES_A_SECOND = 12.5
RATE_IN, RATE_OUT = 48000, 16000
PAUSE_S = 0.16
# What brings each voice to the same loudness.
GAINS = {"Xiaoyu": 1.7, "Yuewen": 0.9, "Lingyu": 2.9, "Junhao": 0.8, "Zhiming": 1.05, "Weiguo": 1.6, "Ava": 1.8, "Bella": 1.2, "Adam": 1.3, "Nathan": 3.8}


class Engine:
    def __init__(self, folder: Path) -> None:
        self.manifest = json.loads((folder / "browser_poc_manifest.json").read_text(encoding="utf-8"))
        self.names = json.loads((folder / "tts_browser_onnx_meta.json").read_text(encoding="utf-8"))["onnx"]
        self.streaming = json.loads((folder / "codec_browser_onnx_meta.json").read_text(encoding="utf-8"))["streaming_decode"]
        self.prefill, self.step, self.local, self.codec = (self._load(folder / name) for name in (
            "moss_tts_prefill.onnx", "moss_tts_decode_step.onnx", "moss_tts_local_fixed_sampled_frame.onnx", "moss_audio_tokenizer_decode_step.onnx"))
        self.words = sentencepiece.SentencePieceProcessor(model_file=str(folder / "tokenizer.model"))
        self.voices = {one["voice"]: one["prompt_audio_codes"] for one in self.manifest["builtin_voices"]}
        middle = np.arange(-48, 49)
        self.filter = np.sinc(middle * 2 * 7300 / RATE_IN) * np.hamming(97)
        self.filter /= self.filter.sum()

    @staticmethod
    def _load(path: Path) -> ort.InferenceSession:
        options = ort.SessionOptions()
        options.intra_op_num_threads = options.inter_op_num_threads = 1       # faster than real time on one core, and the rest stays free
        options.enable_cpu_mem_arena = False
        return ort.InferenceSession(str(path), options, providers=["CPUExecutionProvider"])

    def _rows(self, voice: str, tokens: list[int]) -> np.ndarray:
        ids, parts = self.manifest["tts_config"], self.manifest["prompt_templates"]
        pad = [ids["audio_pad_token_id"]] * 16
        rows = [[one, *pad] for one in [*parts["user_prompt_prefix_token_ids"], ids["audio_start_token_id"]]]
        rows += [[ids["audio_user_slot_token_id"], *codes[:16]] for codes in self.voices[voice]]
        rows += [[one, *pad] for one in [ids["audio_end_token_id"], *parts["user_prompt_after_reference_token_ids"], *tokens,
                                         *parts["assistant_prompt_prefix_token_ids"], ids["audio_start_token_id"]]]
        return np.array([rows], np.int32)

    def _frames(self, voice: str, text: str):
        tokens = self.words.encode(text, out_type=int)
        rows, chance = self._rows(voice, tokens), np.random.default_rng(1234)
        length = rows.shape[1]
        out = self.prefill.run(self.names["prefill_output_names"], {"input_ids": rows, "attention_mask": np.ones((1, length), np.int32)})
        past = [name.replace("present_", "past_") for name in self.names["prefill_output_names"][1:]]
        seen = np.zeros((1, 16, 1024), np.int32)
        for _ in range(int(FRAMES_A_SECOND * (3 + 0.6 * len(tokens)))):        # a voice that finds no end is cut
            hidden = out[0] if out[0].ndim == 2 else out[0][:, -1, :]
            goes_on, frame = self.local.run(["should_continue", "frame_token_ids"], {
                "global_hidden": hidden.astype(np.float32), "repetition_seen_mask": seen,
                "assistant_random_u": chance.random(1, np.float32), "audio_random_u": chance.random((1, 16), np.float32)})
            if not int(np.asarray(goes_on).reshape(-1)[0]):
                return
            frame = np.asarray(frame).reshape(-1)
            seen[0, np.arange(16), frame] = 1
            yield frame
            row = np.concatenate([[self.manifest["tts_config"]["audio_assistant_slot_token_id"]], frame]).astype(np.int32)[None, None]
            out = self.step.run(self.names["decode_output_names"], {**dict(zip(past, out[1:])), "input_ids": row, "past_valid_lengths": np.array([length], np.int32)})
            past = [name.replace("present_", "past_") for name in self.names["decode_output_names"][1:]]
            length += 1

    def _decoder(self):
        state, back = {}, []
        for spec in self.streaming["transformer_offsets"]:
            state[spec["input_name"]] = np.zeros(spec["shape"], np.int32)
            back.append((spec["input_name"], spec["output_name"]))
        for spec in self.streaming["attention_caches"]:
            for what, shape, kind, start in (("offset", "offset_shape", np.int32, 0), ("cached_keys", "cache_shape", np.float32, 0),
                                             ("cached_values", "cache_shape", np.float32, 0), ("cached_positions", "positions_shape", np.int32, -1)):
                state[spec[f"{what}_input_name"]] = np.full(spec[shape], start, kind)
                back.append((spec[f"{what}_input_name"], spec[f"{what}_output_name"]))
        wanted = ["audio", "audio_lengths", *(name for _, name in back)]

        def decode(frames: list) -> np.ndarray:
            out = self.codec.run(wanted, {"audio_codes": np.array([frames], np.int32), "audio_code_lengths": np.array([len(frames)], np.int32), **state})
            state.update(zip((name for name, _ in back), out[2:]))
            return out[0][0, :, :int(out[1].reshape(-1)[0])].mean(0)
        return decode

    def speak(self, voice: str, text: str):
        """16 kHz s16 samples, a fraction of a second at a time."""
        decode, waiting, done = self._decoder(), [], 0
        tail, gain = np.zeros(96, np.float32), GAINS.get(voice, 1.0)

        def finish(sound: np.ndarray) -> bytes:
            nonlocal tail
            whole = np.concatenate([tail, sound])
            tail = whole[-96:]
            low = np.convolve(whole, self.filter, "valid")[::3] * gain
            loud = np.abs(low) > 0.7
            low[loud] = np.sign(low[loud]) * (0.7 + 0.29 * np.tanh((np.abs(low[loud]) - 0.7) / 0.29))
            return (low * 32767).astype("<i2").tobytes()

        for frame in self._frames(voice, text):
            waiting.append(frame)
            if len(waiting) >= (2 if done < 4 else 5):
                yield finish(decode(waiting))
                done += len(waiting)
                waiting = []
        if waiting:
            yield finish(decode(waiting))


def main() -> None:
    engine = Engine(Path(sys.argv[1]))
    jobs: queue.Queue = queue.Queue()

    def listen() -> None:
        for line in sys.stdin:
            jobs.put(json.loads(line))
        os._exit(0)

    threading.Thread(target=listen, daemon=True).start()
    out = sys.stdout.buffer

    def put(job: int, sound: bytes) -> None:
        out.write(struct.pack(">II", job, len(sound)) + sound)
        out.flush()

    for _ in engine.speak("Ava", "Hi."):                 # the first run is slow
        pass
    put(0, b"")
    while True:
        given = jobs.get()
        for place, sentence in enumerate(given["text"]):
            if place:
                put(given["job"], bytes(int(RATE_OUT * PAUSE_S) * 2))
            for sound in engine.speak(given["voice"], sentence):
                if not jobs.empty():
                    break
                put(given["job"], sound)
            if not jobs.empty():
                break
        put(given["job"], b"")


if __name__ == "__main__":
    main()
