# SmartCrib TinyML Project Plan

## 1. Corrected System Scope

SmartCrib is implemented as a two-board add-on design.

- Arduino Nano 33 BLE Sense: main audio and ML board.
- ESP32: alert bridge for buzzer and BLE notifications.

The Nano keeps the onboard PDM microphone, MFCC feature extraction, INT8 TensorFlow Lite Micro model, selected `kCryThreshold`, 3-window majority vote, onboard LED alert, and Serial Monitor logging. The ESP32 does not collect audio, run MFCCs, or run inference. It only receives the Nano's final `alert_on` state over GPIO.

The original ESP32-S3-only proposal with an external I2S microphone is historical context and is not the current implementation plan.

## 2. Required Deliverables

- Reproducible Python training pipeline for an MFCC-based infant cry detector.
- Float32 TensorFlow Lite model: `models/smartcrib_float_model.tflite`.
- Full INT8 TensorFlow Lite model: `models/smartcrib_int8_model.tflite`.
- Arduino model export:
  - `arduino/SmartCribCryDetector/smartcrib_model_data.cc`
  - `arduino/SmartCribCryDetector/smartcrib_model_data.h`
  - `arduino/SmartCribCryDetector/smartcrib_feature_config.h`
- Arduino Nano 33 BLE Sense cry detector sketch:
  - `arduino/SmartCribCryDetector/SmartCribCryDetector.ino`
- ESP32 alert bridge sketch:
  - `esp32/SmartCribAlertBridge/SmartCribAlertBridge.ino`
- Evaluation outputs:
  - `reports/metrics_summary.csv`
  - `reports/threshold_sweep.csv`
  - Arduino microphone validation support using `arduino_recordings/cry` and `arduino_recordings/non_cry`.
- Project documentation:
  - `README.md`
  - `PLAN.md`
  - `final_report.md`
  - `requirements.txt`

## 3. Proposed Repo Structure

```text
README.md
PLAN.md
final_report.md
requirements.txt
data/
  raw/
    donateacry/
    esc50/
    non_cry/
  processed/
arduino_recordings/
  cry/
  non_cry/
notebooks/
scripts/
  audio_features.py
  train_smartcrib.py
  evaluate_smartcrib.py
  convert_to_tflite.py
  export_model_array.py
models/
reports/
  metrics_summary.csv
  threshold_sweep.csv
arduino/
  SmartCribCryDetector/
    SmartCribCryDetector.ino
    smartcrib_model_data.cc
    smartcrib_model_data.h
    smartcrib_feature_config.h
esp32/
  SmartCribAlertBridge/
    SmartCribAlertBridge.ino
```

## 4. Notebook Workflow Reuse

The Lab 7 notebook is used only as a workflow reference, not as a model template:

- Save a trained Keras model.
- Convert the saved Keras model to float32 TFLite.
- Convert the same model to full INT8 TFLite using a representative dataset.
- Use a TFLite interpreter for host-side evaluation.
- Report model sizes.
- Export the INT8 `.tflite` file as a C byte array for Arduino.

## 5. Required Changes for MFCC Audio

The Lab 7 image/stroke pipeline is replaced with audio-specific logic:

- Load positive infant cry clips from Donate-a-Cry.
- Load negative/background clips from ESC-50, excluding any `crying_baby` metadata if present.
- Resample every clip to 16 kHz mono.
- Split each original clip into 1-second windows with 50% overlap.
- Extract 13 MFCC coefficients over 40 frames per window.
- Split by original clip before windowing to avoid leakage.
- Standardize MFCCs using training-set statistics and save those statistics for deployment.
- Train a binary Conv1D model with outputs `[P(non_cry), P(cry)]`.
- Tune the decision threshold for `P(cry)` with recall prioritized over raw accuracy.

## 6. Nano 33 BLE Sense Firmware

The Nano sketch owns the detection path:

- Capture audio from the onboard PDM microphone.
- Maintain the 1-second audio ring buffer and 0.5-second hop.
- Compute MFCC features using constants exported from the training pipeline.
- Run INT8 TFLite Micro inference.
- Compute `cry_now` using `kCryThreshold`.
- Compute `alert_on` using the 3-window majority vote.
- Keep existing LED and Serial output.
- Drive Nano D2 HIGH while `alert_on` is true and LOW otherwise.

The old `ENABLE_BLE_ALERT` Nano path stays disabled by default because BLE notifications now belong to the ESP32 bridge.

## 7. ESP32 Alert Bridge Firmware

The ESP32 sketch receives the final Nano alert state and handles user-facing alerts:

- Read Nano D2 on ESP32 GPIO 5.
- Attach a CHANGE interrupt that only sets a flag.
- Drive a buzzer from ESP32 GPIO 6 using non-blocking `millis()` timing.
- Attach an optional mute-button interrupt on GPIO 4 using the Lab 3 ISR debounce style.
- Advertise as `SmartCrib-ESP32`.
- Expose one notify/read alert characteristic and one write/read control characteristic.
- Send alert notifications such as `CRY_ALERT,count=1,state=1,muted=0`.
- Support `MUTE`, `UNMUTE`, `ACK`, and `TEST` BLE writes.

Interrupts and BLE callbacks must stay short and only set flags. The main loop owns Serial logging, BLE notification calls, buzzer updates, command parsing, and GPIO state handling.

## 8. Wiring

```text
Nano D2 -> ESP32 GPIO 5
Nano GND -> ESP32 GND
ESP32 GPIO 6 -> buzzer signal
Buzzer GND -> ESP32 GND
Optional mute button: ESP32 GPIO 4 -> button -> GND
```

Use a common ground between boards. Use an appropriate transistor/driver if the buzzer requires more current than an ESP32 GPIO can safely provide.

## 9. Arduino Nano Memory Risks

- Flash is limited to about 1 MB, so the preferred INT8 model target is under 100 KB.
- SRAM is limited to about 256 KB. Major SRAM users are:
  - Tensor arena.
  - 16 kHz, 1-second audio window buffer.
  - MFCC feature buffer.
  - FFT/MFCC scratch buffers.
- The starting model is intentionally small. The fallback 8/16 Conv1D model is available if model size, arena size, or latency is too high.
- On-device latency must be measured with `micros()` because host-side timing does not represent the Cortex-M4 runtime.

## 10. Boss-Worker Task Split

### Worker 1: Data, MFCC, Training, Thresholds

- Implement audio discovery and clip-level train/validation/test splitting.
- Implement 16 kHz resampling, 1-second windows with 50% overlap, and MFCC extraction.
- Balance the training set.
- Train the small Conv1D model and fallback model when requested.
- Save processed splits, training statistics, and initial threshold sweep.

### Worker 2: Conversion, INT8, Evaluation, Reports

- Convert the trained Keras model to float32 TFLite.
- Convert the same model to full INT8 TFLite using training MFCC windows as the representative dataset.
- Evaluate float32 and INT8 models on the same held-out test split.
- Save accuracy, cry recall, cry precision, cry F1, false negatives, false positives, model size, estimated RAM, and threshold sweep CSV files.

### Worker 3: Arduino, ESP32 Bridge, Docs

- Export the INT8 model to Arduino C array files.
- Generate deployment feature constants from training normalization statistics and selected threshold.
- Keep Nano PDM capture, MFCC preprocessing, INT8 TFLM inference, thresholding, 3-window majority vote, LED output, and Serial logging.
- Add the Nano D2 alert output for the ESP32.
- Implement the ESP32 GPIO/BLE/buzzer alert bridge.
- Write README and final report with clear wiring, test plan, limitations, and hardware-test placeholders.

## 11. Test Plan

- Run the Nano sketch alone and confirm existing Serial output and LED still work.
- Connect Nano D2 to ESP32 GPIO 5 and common ground.
- Upload the ESP32 bridge sketch.
- Open the ESP32 Serial Monitor and confirm it sees alert pin changes.
- Use a jumper wire to manually drive ESP32 GPIO 5 HIGH and confirm buzzer plus BLE notification.
- Play a cry audio clip near the Nano and confirm Nano detects cry, Nano LED turns on, ESP32 buzzer activates, and BLE notification is sent.
- Use a BLE scanner app such as LightBlue or nRF Connect to subscribe to the alert characteristic.
- Test `MUTE`, `UNMUTE`, `ACK`, and `TEST` writes.

## 12. Acceptance Criteria

- Nano sketch compiles for Arduino Nano 33 BLE Sense.
- Nano still performs the original PDM + MFCC + TFLite Micro cry detection.
- Nano LED and Serial output still work as before.
- Nano drives `kEsp32AlertPin` HIGH when `alert_on` is true and LOW otherwise.
- ESP32 sketch compiles for an ESP32 Arduino board.
- ESP32 receives the Nano alert signal on `NANO_ALERT_PIN`.
- ESP32 triggers the buzzer on alert.
- ESP32 advertises as `SmartCrib-ESP32`.
- ESP32 sends a BLE notification when an alert is detected.
- ISRs and BLE callbacks remain short and only set flags.
- Main loop owns slow operations.
- Documentation clearly states the two-board architecture.

## 13. Limitations and Future Improvements

- The ESP32 only receives the final alert state, not raw audio or confidence, unless UART is added later.
- The current GPIO bridge is reliable and simple, but it does not transmit detailed model scores.
- Future work could add UART from Nano `Serial1` to ESP32 `Serial2` to send `cry_score`, threshold, and inference latency.
- Any real-hardware gaps should be clearly marked for completion after Nano and ESP32 testing.
