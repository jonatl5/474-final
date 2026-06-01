# SmartCrib TinyML Infant Cry Detector

SmartCrib is a two-board infant cry alert prototype.

Board 1, the Arduino Nano 33 BLE Sense, remains the audio and machine-learning board. It listens through the onboard PDM microphone, converts 1-second audio windows into MFCC features, runs the INT8 TensorFlow Lite Micro cry detector, applies the selected `kCryThreshold`, and raises an alert after the existing 3-window majority vote.

Board 2, an ESP32, is an add-on alert bridge. It does not sample audio, compute MFCCs, or run the cry model. It receives the Nano's final alert state on a GPIO pin, drives a buzzer, and advertises a BLE peripheral named `SmartCrib-ESP32`.

The earlier ESP32-S3 proposal that used an external I2S microphone is superseded for this implementation. The current implementation uses the Nano 33 BLE Sense onboard microphone and keeps ML inference on the Nano.

Cry-class recall is the most important metric: a false negative means the system missed a cry.

## Architecture

```text
Nano 33 BLE Sense
  onboard PDM mic
  MFCC preprocessing
  INT8 TFLite Micro model
  kCryThreshold
  3-window majority vote
  LED + Serial Monitor
  D2 alert output

ESP32
  GPIO 5 alert input
  GPIO 6 buzzer output
  optional GPIO 4 mute button
  BLE notify/read alert characteristic
  BLE write/read control characteristic
```

The Nano drives D2 HIGH only when the majority-vote alert is active. The ESP32 treats that GPIO level as the final cry-alert state.

## Dataset Folder Format

Place the public datasets under `data/raw`:

```text
data/raw/
  donateacry/
    ... audio files from Donate-a-Cry ...
  esc50/
    audio/
      *.wav
    meta/
      esc50.csv
  non_cry/
    ... optional extra negative/background clips ...
```

The training script treats all audio under `data/raw/donateacry` as positive cry examples. It treats ESC-50 clips as negative/background examples and excludes the ESC-50 `crying_baby` category when `meta/esc50.csv` is present.

Reference dataset sources:

- Donate-a-Cry Corpus: <https://github.com/gveres/donateacry-corpus>
- ESC-50: <https://github.com/karolpiczak/ESC-50>

## Python Environment Setup

From a fresh clone:

```powershell
git clone https://github.com/jonatl5/474-final.git
cd 474-final
```

```powershell
python -m venv .venv
.\.venv\Scripts\Activate.ps1
python -m pip install --upgrade pip
pip install -r requirements.txt
```

Run commands from the project root.

## Training

```powershell
python scripts/train_smartcrib.py --epochs 40
```

Useful options:

- `--variant main`: 16/32 Conv1D filters, the default.
- `--variant fallback`: 8/16 Conv1D filters if memory or latency is too high.
- `--max-clips-per-class N`: quick experiments on a smaller clip subset.
- `--max-windows-per-clip N`: cap windows per original clip.

Training writes:

- `models/smartcrib.keras`
- `models/feature_stats.json`
- `data/processed/smartcrib_dataset.npz`
- `reports/training_history.csv`
- `reports/threshold_sweep_keras.csv`

## Quantization

```powershell
python scripts/convert_to_tflite.py
```

This exports:

- `models/smartcrib_float_model.tflite`
- `models/smartcrib_int8_model.tflite`
- `reports/model_sizes.csv`
- `reports/tflite_ops.txt`

The INT8 conversion uses full integer post-training quantization with representative MFCC windows from the training split. The TFLite exports are reshaped to a Conv2D-equivalent graph so the Arduino TensorFlowLite 2.4.0-ALPHA library does not need an unsupported `EXPAND_DIMS` kernel.

## Evaluation

```powershell
python scripts/evaluate_smartcrib.py
```

This compares float32 TFLite and INT8 TFLite on the same held-out test split and writes:

- `reports/metrics_summary.csv`
- `reports/threshold_sweep.csv`
- `reports/selected_threshold.json`
- `reports/arduino_recordings_metrics.csv`

The threshold sweep evaluates `P(cry)` thresholds `0.3, 0.4, 0.5, 0.6, 0.7`. The selected threshold prioritizes INT8 cry recall and then reduces false positives among thresholds that meet the recall target.

## C-Array Export

```powershell
python scripts/export_model_array.py
```

This updates:

- `arduino/SmartCribCryDetector/smartcrib_model_data.cc`
- `arduino/SmartCribCryDetector/smartcrib_model_data.h`
- `arduino/SmartCribCryDetector/smartcrib_feature_config.h`

`smartcrib_feature_config.h` contains the training-set MFCC normalization mean/std values and selected cry threshold.

## Nano Deployment

1. Run training, conversion, evaluation, and export if the model artifacts need to be regenerated.
2. Open `arduino/SmartCribCryDetector/SmartCribCryDetector.ino` in the Arduino IDE.
3. In Boards Manager, install/select the Arduino Mbed OS Nano Boards package at version `2.0.1` (shown as `2.01` in some Arduino IDE views).
4. Select Arduino Nano 33 BLE Sense.
5. Install the Arduino TensorFlow Lite library if needed.
6. Keep `ENABLE_BLE_ALERT` at `0`; BLE notifications are handled by the ESP32 bridge.
7. Keep `ENABLE_ESP32_ALERT_OUTPUT` at `1` to drive Nano D2 for the ESP32.
8. Upload the sketch.
9. Open Serial Monitor at `115200` baud.

The Nano sketch prints `P(cry)`, predicted class, inference time from `micros()`, threshold, and alert status. The onboard LED turns on when at least 2 of the last 3 windows exceed the cry threshold. Nano D2 is HIGH when that same `alert_on` state is true and LOW otherwise.

## ESP32 Bridge Deployment

1. Open `esp32/SmartCribAlertBridge/SmartCribAlertBridge.ino` in the Arduino IDE.
2. Select an ESP32 Arduino board.
3. Upload the sketch.
4. Open Serial Monitor at `115200` baud.
5. Use a BLE scanner such as LightBlue or nRF Connect to connect to `SmartCrib-ESP32`.
6. Subscribe to the alert characteristic `b9638f04-9d0a-4f86-9c88-2a147d9c4743`.

The ESP32 alert characteristic uses notify/read. The control characteristic `f4f7c7a5-8b13-4c20-8c2a-7b27adf4743` uses write/read and accepts:

- `MUTE`: disable buzzer output.
- `UNMUTE`: re-enable buzzer output.
- `ACK`: stop the current buzzer pattern while keeping BLE active.
- `TEST`: simulate a cry alert and send a notification.

Example alert payload:

```text
CRY_ALERT,count=1,state=1,muted=0
```

The ESP32 remains useful without a phone connected: GPIO input, buzzer output, and Serial logging continue to work.

## Wiring

```text
Nano D2 -> ESP32 GPIO 5
Nano GND -> ESP32 GND
ESP32 GPIO 6 -> buzzer signal
Buzzer GND -> ESP32 GND
Optional mute button: ESP32 GPIO 4 -> button -> GND
```

Use a common ground between the Nano and ESP32. If the buzzer module draws more current than a GPIO pin can safely provide, drive it through an appropriate transistor/driver circuit.

## Test Plan

1. Run the Nano sketch alone and confirm existing Serial output and LED still work.
2. Connect Nano D2 to ESP32 GPIO 5 and connect common ground.
3. Upload the ESP32 bridge sketch.
4. Open the ESP32 Serial Monitor and confirm it sees alert pin changes.
5. Use a jumper wire to manually drive ESP32 GPIO 5 HIGH and confirm buzzer plus BLE notification.
6. Play a cry audio clip near the Nano and confirm Nano detects cry, Nano LED turns on, ESP32 buzzer activates, and BLE notification is sent.
7. Use a BLE scanner app such as LightBlue or nRF Connect to subscribe to the alert characteristic.
8. Test `MUTE`, `UNMUTE`, `ACK`, and `TEST` writes.

## Arduino Microphone Recordings

After the public-dataset model works, collect a small set of target-device recordings and place them here:

```text
arduino_recordings/
  cry/
  non_cry/
```

Use 16 kHz mono WAV when possible. Then rerun:

```powershell
python scripts/evaluate_smartcrib.py
```

The script evaluates those recordings separately from the public held-out test set, so the report can discuss whether public dataset audio transfers to the Nano 33 BLE Sense microphone.

## Metrics Interpretation

- `cry_recall`: fraction of real cry windows detected. This is the main metric.
- `cry_precision`: fraction of predicted cry windows that are actually cry.
- `cry_f1`: balance between precision and recall.
- `false_negatives`: missed cry windows. Lower is better.
- `false_positives`: non-cry windows flagged as cry. Lower is better, but not at the expense of many missed cries.
- `model_size_bytes`: flash storage for the TFLite flatbuffer.
- `estimated_tensor_arena_bytes`: host-side estimate; confirm on Arduino.
- `on_device_latency_ms`: measured with `micros()` on hardware if `reports/on_device_latency.csv` is provided.

## Limitations and Future Improvements

- The ESP32 only receives the final Nano alert state, not raw audio or confidence, unless UART is added later.
- The GPIO bridge is reliable and simple, but it does not transmit detailed model scores.
- Future work could add UART from Nano `Serial1` to ESP32 `Serial2` to send `cry_score`, threshold, and inference latency.
- Threshold choice may need adjustment after testing in a real room.
- If false positives are high, add more hard negative examples such as TV, speech, music, dog bark, and room noise.

## Smoke Test

For a quick code check without public datasets, use synthetic audio-like examples:

```powershell
python scripts/train_smartcrib.py --smoke-test --epochs 2 --processed-output reports/smoke_dataset.npz --stats-output reports/smoke_feature_stats.json --model-output reports/smoke_smartcrib.keras --reports-dir reports/smoke
python scripts/convert_to_tflite.py --keras-model reports/smoke_smartcrib.keras --dataset reports/smoke_dataset.npz --float-output reports/smoke_float.tflite --int8-output reports/smoke_int8.tflite --reports-dir reports/smoke
python scripts/evaluate_smartcrib.py --dataset reports/smoke_dataset.npz --float-model reports/smoke_float.tflite --int8-model reports/smoke_int8.tflite --reports-dir reports/smoke
python scripts/export_model_array.py --tflite-model reports/smoke_int8.tflite --feature-stats reports/smoke_feature_stats.json --selected-threshold reports/smoke/selected_threshold.json --output-dir reports/smoke_arduino
```

Smoke-test metrics are not valid project results. They only verify that the pipeline runs end to end.
