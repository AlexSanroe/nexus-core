# Module `media.nxd`

NEXUS Standard Library: std/media -- 16-bit PCM WAV Audio Synthesizer & Native BMP Chart Renderer

## Classes

### `class WavAudio`

Mono 16-bit signed PCM WAV audio synthesizer and writer

| Method | Description |
| :--- | :--- |
| `init(sample_rate)` | - |
| `add_sine(freq_hz, duration_sec, amp)` | Append a pure sine wave tone (frequency in Hz, duration in seconds, amplitude 0.0..1.0) |
| `add_square(freq_hz, duration_sec, amp)` | Append a square wave tone |
| `add_chord(freqs, duration_sec, amp)` | Append a multi-frequency chord (averaged sine tones) |
| `add_silence(duration_sec)` | Append silence for duration_sec seconds |
| `to_bytes()` | Encode PCM buffer into a valid RIFF/WAVE binary byte buffer |
| `save_wav(path)` | Write RIFF/WAVE binary audio file to disk |

## Functions

| Signature | Description |
| :--- | :--- |
| `read_wav_info(path)` | Inspect and validate a RIFF/WAVE file header on disk |
| `bar_chart_bmp(path, values, width, height)` | Render a dark-theme (Obsidian Black + Blaze Orange + White) bar chart directly to a .bmp image |
| `line_chart_bmp(path, values, width, height)` | Render a dark-theme connected line chart directly to a .bmp image |

