"use strict";

const assert = require("node:assert/strict");
const path = require("node:path");
const {loadAnalysisWorker} = require("./browser_app_loader");
const workerPath = process.argv[2] ? path.resolve(process.argv[2]) :
  null;
const {makeAnalyzer, decodeGicar, decodeLcc} = workerPath ?
  require(workerPath) : loadAnalysisWorker();

function checksumFrame(bytes) {
  const frame = bytes.slice();
  frame[frame.length - 1] = frame.slice(0, -1).reduce((sum, value) => sum + value, 0) & 0x7f;
  return frame;
}

function gicar(flags) {
  const frame = new Array(18).fill(0);
  frame[0] = 0x81;
  frame[1] = flags;
  frame[8] = 0x02;
  frame[9] = 0x55;
  frame[10] = 0x7f;
  return checksumFrame(frame);
}

function lcc(controlB = 0) {
  return checksumFrame([0x80, 0x00, controlB, 0x00, 0x00]);
}

function row(sequence, source, bytes, seconds, origin = "mirrored") {
  const direction = source === "lcc" ? "lcc_to_gicar" : "gicar_to_lcc";
  return JSON.stringify({sequence, source, direction,
    hex: bytes.map(x => x.toString(16).padStart(2, "0")).join(""),
    elapsed_us: seconds * 1000000, origin, capture_schema_revision: 2});
}

function b64(text) {
  return Buffer.from(text, "utf8").toString("base64");
}

const heaterWindowAnalyzer = makeAnalyzer();
heaterWindowAnalyzer.reset("heater-window.jsonl", 94);
heaterWindowAnalyzer.feedBase64(b64([
  row(1, "lcc", lcc(0x08), 0),
  row(2, "lcc", lcc(0), 1),
  row(3, "lcc", lcc(0), 5),
  row(4, "lcc", lcc(0), 5.000001),
].join("\n") + "\n"));
const heaterWindowSummary = heaterWindowAnalyzer.finish();
assert.equal(heaterWindowSummary.heater_series[2][1], 100 / 3,
  "a request exactly five seconds old remains in the moving average");
assert.equal(heaterWindowSummary.heater_series[3][1], 0,
  "an ON request older than five seconds cannot dilute current OFF requests");
assert.equal(heaterWindowSummary.heater_series[0][1], 100,
  "changing the averaging window preserves earlier graph history");

const firstFrame = gicar(0);
assert.ok(decodeGicar(firstFrame, 0), "control frame should pass header, length, checksum, and ADC checks");
const steamPress = decodeGicar(gicar(0x10), 0);
assert.equal(steamPress.signals.find(signal =>
  signal.id === "steam_middle_press").active, true);
assert.equal(Object.prototype.hasOwnProperty.call(steamPress, "steam_mode"), false,
  "a captured button pulse is not a persistent mode sample");
const brewEstimate = decodeGicar(gicar(0), 0);
const steamEstimate = decodeGicar(gicar(0), 0, true);
assert.equal(steamEstimate.display_offset_c, 0);
assert.equal(steamEstimate.temperature_c - brewEstimate.temperature_c, 10);
const corruptFrame = firstFrame.slice();
corruptFrame[17] ^= 1;
assert.equal(decodeGicar(corruptFrame, 0), null,
  "negative control with a bad checksum must be rejected");
const pumpCommandFrame = lcc(0x10);
const pumpCommand = decodeLcc(pumpCommandFrame, 0.5);
assert.equal(pumpCommand.pump_command, true);
assert.match(pumpCommand.pump_command_source, /confirmed by isolated pump pulse/);
assert.equal(pumpCommand.valve_command, false);
const valveCommand = decodeLcc(lcc(0x20), 0.55);
assert.equal(valveCommand.valve_command, true);
assert.equal(valveCommand.pump_command, false);
assert.equal(valveCommand.signals.find(signal => signal.id === "brew_path_valve").confidence,
  "confirmed");
const highBitLcc = lcc(0x10);
highBitLcc[2] |= 0x80;
assert.equal(decodeLcc(checksumFrame(highBitLcc), 0.6), null,
  "a matching modulo checksum cannot validate a high-bit LCC payload");

const analyzer = makeAnalyzer();
analyzer.reset("capture-test.jsonl", 94);
const rows = [
  row(1, "gicar", gicar(0), 0),
  row(2, "lcc", lcc(0x08), 0.5),
  row(3, "gicar", gicar(8), 1),
  row(4, "lcc", lcc(0), 1.5),
  row(5, "gicar", gicar(0), 2),
  row(6, "gicar", gicar(8), 9),
  row(7, "lcc", lcc(0x08), 9.5),
  row(8, "gicar", gicar(0), 10),
  row(9, "gicar", gicar(8), 11),
  row(10, "gicar", gicar(0), 11.5),
  row(11, "gicar", gicar(8), 13),
  row(12, "gicar", gicar(0), 14),
].join("\n") + "\n";
const progress = analyzer.feedBase64(b64(rows));
assert.equal(progress.records, 12);
const summary = analyzer.finish();
assert.equal(summary.capture_schema_revision, 3);
assert.equal(summary.valid_frames.gicar, 9);
assert.equal(summary.valid_frames.lcc, 3);
assert.equal(summary.temperature_series.length, 9);
assert.equal(summary.shots.length, 1);
assert.equal(summary.shots[0].duration_s, 8);
assert.equal(summary.latest_gicar_frame.raw_hex,
  gicar(0).map(value => value.toString(16).padStart(2, "0")).join(""));
assert.ok(summary.signal_events.some(event => event.type === "short-activation"));
assert.ok(summary.signal_events.some(event => event.type === "shot-start"));
assert.ok(summary.signal_events.some(event => event.type === "generated-command") === false);

const modeAnalyzer = makeAnalyzer();
modeAnalyzer.reset("mode-toggle.jsonl", 94);
const modeRows = [
  row(1, "gicar", gicar(0), 0),
  row(2, "gicar", gicar(0x10), 1),
  row(3, "gicar", gicar(0x10), 1.1),
  row(4, "gicar", gicar(0), 1.2),
  row(5, "gicar", gicar(0x10), 2),
  row(6, "gicar", gicar(0), 2.1),
].join("\n") + "\n";
modeAnalyzer.feedBase64(b64(modeRows));
const modeSummary = modeAnalyzer.finish();
assert.equal(modeSummary.temperature_series.length, 2,
  "mode changes discard temperature graph points from the incompatible prior target");
assert.equal(modeSummary.temperature_series[0][0], 2);
assert.equal(modeSummary.temperature_series[0][1], brewEstimate.temperature_c,
  "the next release/press pair restores the brew offset");
assert.equal(modeSummary.temperature_series[1][1], brewEstimate.temperature_c);
const buttonModeEvents = modeSummary.signal_events.filter(event =>
  event.type === "steam-mode-inferred");
assert.equal(buttonModeEvents.length, 2,
  "repeated held press frames do not toggle mode again");
assert.equal(buttonModeEvents[0].frame.temperature_c, steamEstimate.temperature_c);
assert.equal(modeSummary.steam_mode, false);
assert.equal(modeSummary.steam_mode_source, "inferred_gicar_0x10_toggle");
assert.equal(modeSummary.signal_events.filter(event =>
  event.type === "steam-mode-inferred").length, 2);
assert.match(modeSummary.steam_mode_limitation, /mid-session capture may begin in steam/);

const generatedInterleaved = makeAnalyzer();
generatedInterleaved.reset("generated-interleaved.jsonl", 94);
generatedInterleaved.feedBase64(b64([
  row(0xfffffffe, "gicar", gicar(0), 0),
  row(0xffffffff, "gicar", gicar(0x10), 1),
  row(0, "gicar", gicar(0x10), 1.1, "generated"),
  row(1, "gicar", gicar(0x10), 1.2),
].join("\n") + "\n"));
const generatedInterleavedSummary = generatedInterleaved.finish();
assert.equal(generatedInterleavedSummary.capture_gaps, 0,
  "generated records participate in uint32 sequence continuity");
assert.equal(generatedInterleavedSummary.generated_records, 1);
assert.equal(generatedInterleavedSummary.steam_mode, true,
  "a generated command between mirrored frames does not reset inferred steam mode");

const startupHeld = makeAnalyzer();
startupHeld.reset("startup-held.jsonl", 94);
startupHeld.feedBase64(b64([
  row(1, "gicar", gicar(0x10), 0),
  row(2, "gicar", gicar(0x10), 0.1),
  row(3, "gicar", gicar(0), 0.2),
  row(4, "gicar", gicar(0x10), 1),
].join("\n") + "\n"));
const startupHeldSummary = startupHeld.finish();
assert.equal(startupHeldSummary.target_temperature_c, 94);
assert.equal(startupHeldSummary.effective_target_temperature_c, 140,
  "steam analysis leaves the configured brew target intact");
assert.equal(startupHeldSummary.steam_mode_source, "inferred_gicar_0x10_toggle");
assert.equal(startupHeldSummary.temperature_series.length, 1,
  "steam entry clears the incompatible brew graph segment");
assert.equal(startupHeldSummary.temperature_series[0][0], 1);
assert.equal(startupHeldSummary.temperature_series[0][1], steamEstimate.temperature_c);
assert.equal(startupHeldSummary.signal_events.filter(event =>
  event.type === "steam-mode-inferred").length, 1,
  "a press already held at capture start is not taken as a steam edge");

const gapAnalyzer = makeAnalyzer();
gapAnalyzer.reset("capture-gap.jsonl", 94);
gapAnalyzer.feedBase64(b64([
  row(1, "gicar", gicar(0), 0),
  row(2, "gicar", gicar(0x10), 1),
  row(4, "gicar", gicar(0x10), 2),
  row(5, "gicar", gicar(0), 2.1),
  row(6, "gicar", gicar(0x10), 3),
].join("\n") + "\n"));
const gapSummary = gapAnalyzer.finish();
assert.equal(gapSummary.capture_gaps, 1);
assert.equal(gapSummary.temperature_series.length, 1,
  "the final steam segment starts after the release/press edge following a gap");
assert.equal(gapSummary.temperature_series[0][1], steamEstimate.temperature_c);

const staleAnalyzer = makeAnalyzer();
staleAnalyzer.reset("stale-gap.jsonl", 94);
staleAnalyzer.feedBase64(b64([
  row(1, "gicar", gicar(0), 0),
  row(2, "gicar", gicar(0x10), 1),
  row(3, "gicar", gicar(0x10), 6.1),
  row(4, "gicar", gicar(0), 6.2),
  row(5, "gicar", gicar(0x10), 7),
].join("\n") + "\n"));
const staleSummary = staleAnalyzer.finish();
assert.equal(staleSummary.temperature_series.length, 1,
  "stale reentry starts a fresh steam graph segment");
assert.equal(staleSummary.temperature_series[0][1], steamEstimate.temperature_c);

const pumpAnalyzer = makeAnalyzer();
pumpAnalyzer.reset("pump-exit.jsonl", 94);
const badPumpChecksum = lcc(0x10);
badPumpChecksum[4] ^= 1;
const invalidPumpPayload = lcc(0x10);
invalidPumpPayload[2] |= 0x80;
invalidPumpPayload[4] = invalidPumpPayload.slice(0, -1)
  .reduce((sum, value) => sum + value, 0) & 0x7f;
const splitPumpOn = lcc(0x3f);
pumpAnalyzer.feedBase64(b64([
  row(1, "gicar", gicar(0), 0),
  row(2, "lcc", lcc(0x10), 0.1),
  row(3, "gicar", gicar(0x10), 0.2),
  row(4, "gicar", gicar(0x10), 0.3),
  row(5, "lcc", lcc(0x3f), 0.35),
  row(6, "lcc", lcc(0x2f), 0.4),
  row(7, "lcc", lcc(0x2d), 0.45),
  row(8, "lcc", badPumpChecksum, 0.5),
  row(9, "lcc", invalidPumpPayload, 0.55),
  row(10, "lcc", splitPumpOn, 0.6, "generated"),
  row(11, "lcc", splitPumpOn.slice(0, 2), 0.7),
].join("\n") + "\n"));
assert.equal(pumpAnalyzer.finish().steam_mode, true,
  "held pump, generated command, bad checksum, high-bit payload, and 0x20/LED/heater changes do not exit steam");
pumpAnalyzer.feedBase64(b64(row(12, "lcc", splitPumpOn.slice(2), 0.8) + "\n"));
const pumpExitSummary = pumpAnalyzer.finish();
assert.equal(pumpExitSummary.steam_mode, false);
assert.equal(pumpExitSummary.steam_mode_source,
  "inferred_lcc_control_b_0x10_pump_exit");
assert.equal(pumpExitSummary.target_temperature_c, 94);
assert.equal(pumpExitSummary.effective_target_temperature_c, 94);
assert.equal(pumpExitSummary.temperature_series.length, 0,
  "pump exit clears incompatible steam temperature graph points");
assert.equal(pumpExitSummary.heater_series.length, 1,
  "pump exit clears prior heater graph history before recording the new segment");
assert.equal(pumpExitSummary.valid_frames.lcc, 5,
  "split mirrored LCC frames are validated while generated/corrupt frames are excluded");
assert.equal(pumpExitSummary.signal_events.filter(event =>
  event.type === "steam-mode-inferred").length, 2);

// Held pump and steam levels do not retrigger; a fresh release/press enters
// steam again, using the Gicar source after the pump-based exit.
pumpAnalyzer.feedBase64(b64([
  row(13, "lcc", splitPumpOn, 0.9),
  row(14, "gicar", gicar(0x10), 1),
  row(15, "gicar", gicar(0), 1.1),
  row(16, "lcc", lcc(0x2f), 1.2),
  row(17, "gicar", gicar(0x10), 1.3),
].join("\n") + "\n"));
const pumpReentrySummary = pumpAnalyzer.finish();
assert.equal(pumpReentrySummary.steam_mode, true);
assert.equal(pumpReentrySummary.steam_mode_source, "inferred_gicar_0x10_toggle");
assert.equal(pumpReentrySummary.effective_target_temperature_c, 140);
assert.equal(pumpReentrySummary.temperature_series.length, 1);
assert.equal(pumpReentrySummary.temperature_series[0][1], steamEstimate.temperature_c);
assert.equal(pumpReentrySummary.signal_events.filter(event =>
  event.type === "steam-mode-inferred").length, 3,
  "a still-held steam-button frame after pump exit does not re-enter steam");

const releasedBeforePumpAnalyzer = makeAnalyzer();
releasedBeforePumpAnalyzer.reset("release-before-pump.jsonl", 94);
releasedBeforePumpAnalyzer.feedBase64(b64([
  row(1, "gicar", gicar(0), 0),
  row(2, "gicar", gicar(0x10), 1),
  row(3, "gicar", gicar(0), 1.1),
  row(4, "lcc", lcc(0), 1.2),
  row(5, "lcc", lcc(0x10), 1.3),
  row(6, "gicar", gicar(0x10), 1.4),
].join("\n") + "\n"));
const releasedBeforePumpSummary = releasedBeforePumpAnalyzer.finish();
assert.equal(releasedBeforePumpSummary.steam_mode, true);
assert.equal(releasedBeforePumpSummary.steam_mode_source,
  "inferred_gicar_0x10_toggle",
  "a release observed before the pump edge remains armed for a later press");

// A gap rebaseline blocks an old pump-OFF record from arming an edge.
const pumpGapAnalyzer = makeAnalyzer();
pumpGapAnalyzer.reset("pump-gap-rearm.jsonl", 94);
pumpGapAnalyzer.feedBase64(b64([
  row(1, "gicar", gicar(0), 0),
  row(2, "lcc", lcc(0), 0.1),
  row(3, "gicar", gicar(0x10), 1),
  row(5, "lcc", lcc(0), 3, "generated"),
  row(6, "lcc", lcc(0).slice(0, 2), 3.1),
  row(7, "lcc", lcc(0).slice(2), 2.9),
  row(8, "gicar", gicar(0), 3.2),
  row(9, "gicar", gicar(0x10), 2.95),
  row(10, "gicar", gicar(0x10), 3.3),
  row(11, "lcc", lcc(0x10), 3.4),
].join("\n") + "\n"));
assert.equal(pumpGapAnalyzer.finish().steam_mode, true,
  "pre-gap button and pump records cannot use the post-gap rearm state");
pumpGapAnalyzer.feedBase64(b64([
  row(12, "lcc", lcc(0), 3.5),
  row(13, "lcc", lcc(0x10), 2.95),
].join("\n") + "\n"));
assert.equal(pumpGapAnalyzer.finish().steam_mode, true,
  "an active pump record older than the rearm cutoff cannot consume the armed edge");
pumpGapAnalyzer.feedBase64(b64(row(14, "lcc", lcc(0x10), 3.6) + "\n"));
const pumpGapSummary = pumpGapAnalyzer.finish();
assert.equal(pumpGapSummary.steam_mode, false);
assert.equal(pumpGapSummary.steam_mode_source,
  "inferred_lcc_control_b_0x10_pump_exit");

// A stale interval also clears pump arming; only post-cutoff OFF/ON exits.
const pumpStaleAnalyzer = makeAnalyzer();
pumpStaleAnalyzer.reset("pump-stale-rearm.jsonl", 94);
pumpStaleAnalyzer.feedBase64(b64([
  row(1, "gicar", gicar(0), 0),
  row(2, "lcc", lcc(0), 0.1),
  row(3, "gicar", gicar(0x10), 1),
  row(4, "lcc", lcc(0x10), 7),
  row(5, "lcc", lcc(0), 6.9),
  row(6, "gicar", gicar(0), 7.1),
  row(7, "gicar", gicar(0x10), 6.95),
  row(8, "gicar", gicar(0x10), 7.2),
  row(9, "lcc", lcc(0x10), 7.3),
].join("\n") + "\n"));
assert.equal(pumpStaleAnalyzer.finish().steam_mode, true,
  "a stale-gap pre-cutoff OFF observation cannot exit steam");
pumpStaleAnalyzer.feedBase64(b64([
  row(10, "lcc", lcc(0), 7.4),
  row(11, "lcc", lcc(0x10), 6.95),
].join("\n") + "\n"));
assert.equal(pumpStaleAnalyzer.finish().steam_mode, true,
  "pre-cutoff button and pump samples cannot consume post-stale arming");
pumpStaleAnalyzer.feedBase64(b64(row(12, "lcc", lcc(0x10), 7.5) + "\n"));
const pumpStaleSummary = pumpStaleAnalyzer.finish();
assert.equal(pumpStaleSummary.steam_mode, false);
assert.equal(pumpStaleSummary.steam_mode_source,
  "inferred_lcc_control_b_0x10_pump_exit");

// A partial LCC OFF cannot cross a stale Gicar boundary and arm a pump exit.
const staleLccPartial = makeAnalyzer();
staleLccPartial.reset("stale-lcc-partial.jsonl", 94);
const splitLccOff = lcc(0);
staleLccPartial.feedBase64(b64([
  row(1, "gicar", gicar(0), 1),
  row(2, "lcc", splitLccOff.slice(0, 2), 1.1),
  row(3, "lcc", splitLccOff.slice(2), 7),
  row(4, "gicar", gicar(0), 7.1),
  row(5, "gicar", gicar(0x10), 7.2),
  row(6, "lcc", lcc(0x10), 7.3),
].join("\n") + "\n"));
assert.equal(staleLccPartial.finish().steam_mode, true,
  "LCC OFF bytes from opposite sides of a stale boundary cannot be joined");
assert.equal(staleLccPartial.finish().valid_frames.lcc, 1);
staleLccPartial.feedBase64(b64([
  row(7, "lcc", lcc(0), 7.4),
  row(8, "lcc", lcc(0x10), 7.5),
].join("\n") + "\n"));
const staleLccRecovered = staleLccPartial.finish();
assert.equal(staleLccRecovered.steam_mode, false,
  "a complete post-stale OFF/ON pair still exits steam");
assert.equal(staleLccRecovered.steam_mode_source,
  "inferred_lcc_control_b_0x10_pump_exit");

// Malformed JSON creates a parser boundary for a partial LCC frame.
const malformedLccPartial = makeAnalyzer();
malformedLccPartial.reset("malformed-lcc-partial.jsonl", 94);
malformedLccPartial.feedBase64(b64([
  row(1, "gicar", gicar(0), 1),
  row(2, "lcc", splitLccOff.slice(0, 2), 1.1),
].join("\n") + "\n"));
malformedLccPartial.feedBase64(b64("{malformed json}\n"));
malformedLccPartial.feedBase64(b64([
  row(3, "lcc", splitLccOff.slice(2), 1.2),
  row(4, "gicar", gicar(0), 1.3),
  row(5, "gicar", gicar(0x10), 1.4),
  row(6, "lcc", lcc(0x10), 1.5),
].join("\n") + "\n"));
assert.equal(malformedLccPartial.finish().capture_gaps, 1);
assert.equal(malformedLccPartial.finish().steam_mode, true,
  "an OFF prefix before malformed JSON cannot arm a later pump command");
assert.equal(malformedLccPartial.finish().valid_frames.lcc, 1);
malformedLccPartial.feedBase64(b64([
  row(7, "lcc", lcc(0), 1.6),
  row(8, "lcc", lcc(0x10), 1.7),
].join("\n") + "\n"));
assert.equal(malformedLccPartial.finish().steam_mode, false,
  "fresh complete LCC frames recover after the malformed record");

// A Gicar release split by either stale time or malformed JSON cannot re-arm
// the steam button until a complete release frame is observed.
for (const malformed of [false, true]) {
  const analyzer = makeAnalyzer();
  analyzer.reset(malformed ? "malformed-gicar-partial.jsonl" :
    "stale-gicar-partial.jsonl", 94);
  analyzer.feedBase64(b64([
    row(1, "gicar", gicar(0), 1),
    row(2, "gicar", gicar(0).slice(0, 8), 1.1),
  ].join("\n") + "\n"));
  if (malformed) {
    analyzer.feedBase64(b64("{malformed json}\n"));
  }
  const suffixTime = malformed ? 1.2 : 7;
  const releaseTime = malformed ? 1.3 : 7.1;
  const pressTime = malformed ? 1.4 : 7.2;
  analyzer.feedBase64(b64([
    row(3, "gicar", gicar(0).slice(8), suffixTime),
    row(4, "gicar", gicar(0x10), pressTime),
  ].join("\n") + "\n"));
  assert.equal(analyzer.finish().steam_mode, false,
    "a cross-boundary Gicar release cannot arm a button press");
  assert.equal(analyzer.finish().valid_frames.gicar, 2,
    "only the initial release and complete press decode before recovery");
  analyzer.feedBase64(b64([
    row(5, "gicar", gicar(0), releaseTime),
    row(6, "gicar", gicar(0x10), releaseTime + 0.1),
  ].join("\n") + "\n"));
  assert.equal(analyzer.finish().steam_mode, true,
    "a complete post-boundary release/press pair recovers mode inference");
  if (malformed) assert.equal(analyzer.finish().capture_gaps, 1);
}

// Graph history may restart when the target mode changes, while shot analysis
// retains the full temperature segment needed to describe a brew activation.
const shotAcrossModeAnalyzer = makeAnalyzer();
shotAcrossModeAnalyzer.reset("shot-across-mode.jsonl", 94);
shotAcrossModeAnalyzer.feedBase64(b64([
  row(1, "gicar", gicar(0), 0),
  row(2, "gicar", gicar(0x08), 1),
  row(3, "gicar", gicar(0x18), 2),
  row(4, "gicar", gicar(0x08), 3),
  row(5, "gicar", gicar(0x18), 4),
  row(6, "gicar", gicar(0), 7.5),
  row(7, "gicar", gicar(0x08), 8),
].join("\n") + "\n"));
const shotAcrossModeSummary = shotAcrossModeAnalyzer.finish();
assert.equal(shotAcrossModeSummary.shots.length, 1);
assert.equal(shotAcrossModeSummary.shots[0].duration_s, 7);
assert.equal(shotAcrossModeSummary.shots[0].temperature_points.length, 6,
  "mode-specific graph resets do not discard shot analysis samples");
assert.equal(shotAcrossModeSummary.shots[0].temperature_points[1][1],
  steamEstimate.temperature_c);

const invalidSignalAnalyzer = makeAnalyzer();
invalidSignalAnalyzer.reset("invalid-steam-frame.jsonl", 94);
const invalidSteamFrame = gicar(0x10);
invalidSteamFrame[17] ^= 1;
invalidSignalAnalyzer.feedBase64(b64(row(1, "gicar", invalidSteamFrame, 0) + "\n"));
const invalidSignalSummary = invalidSignalAnalyzer.finish();
assert.equal(invalidSignalSummary.valid_frames.gicar, 0);
assert.equal(invalidSignalSummary.steam_mode, false);
assert.equal(invalidSignalSummary.steam_mode_source, "assumed_brew_baseline");

const generated = makeAnalyzer();
generated.reset("generated.jsonl", 94);
generated.feedBase64(b64(row(1, "lcc", lcc(0x08), 0, "generated") + "\n"));
const generatedSummary = generated.finish();
assert.equal(generatedSummary.generated_records, 1);
assert.equal(generatedSummary.valid_frames.lcc, 0);

const controlledCapture = makeAnalyzer();
controlledCapture.reset("control-capture.jsonl", 94);
const originalOn = lcc(0x08);
const appliedOff = lcc(0);
const controlRecord = {
  sequence: 1, source: "lcc", direction: "lcc_to_gicar",
  origin: "mirrored", elapsed_us: 1000000,
  hex: originalOn.map(value => value.toString(16).padStart(2, "0")).join(""),
  record_type: "control_frame", frame_id: 9, session_id: "session-a",
  generation: 2, rule_id: 7, action: "patch",
  ingress: {hex: originalOn.map(value => value.toString(16).padStart(2, "0")).join(""),
    rx_us: 1000000},
  egress: {dropped: false,
    hex: appliedOff.map(value => value.toString(16).padStart(2, "0")).join(""),
    length: 5, tx_fifo_enqueued: 5, tx_fifo_enqueued_us: 1001000, flags: 0},
  capture_schema_revision: 3,
};
controlledCapture.feedBase64(b64(JSON.stringify(controlRecord) + "\n"));
const controlledSummary = controlledCapture.finish();
assert.equal(controlledSummary.control_records, 1);
assert.equal(controlledSummary.valid_frames.lcc, 1);
assert.equal(controlledSummary.heater_series[0][1], 100,
  "control output must not replace or double-count original ingress telemetry");
assert.equal(controlledSummary.applied_heater_series[0][1], 0,
  "rewritten heater requests are graphed separately from original ingress");
assert.ok(controlledSummary.signal_events.some(event =>
  event.type === "control-frame" && event.detail.includes("output")));

const incompleteControlCapture = makeAnalyzer();
incompleteControlCapture.reset("incomplete-control-tx.jsonl", 94);
const appliedOn = lcc(0x08);
const incompleteRows = [
  {...controlRecord, sequence: 1, elapsed_us: 1000000,
    egress: {dropped: false,
      hex: appliedOn.map(value => value.toString(16).padStart(2, "0")).join(""),
      length: 5, tx_fifo_enqueued: 2, tx_fifo_enqueued_us: 1001000, flags: 3}},
  {...controlRecord, sequence: 2, elapsed_us: 2000000,
    egress: {dropped: false,
      hex: appliedOn.map(value => value.toString(16).padStart(2, "0")).join(""),
      length: 5, tx_fifo_enqueued: 2, tx_fifo_enqueued_us: 2001000, flags: 0}},
  {...controlRecord, sequence: 3, elapsed_us: 3000000,
    egress: {dropped: false,
      hex: appliedOn.map(value => value.toString(16).padStart(2, "0")).join(""),
      length: 5, tx_fifo_enqueued: 5, tx_fifo_enqueued_us: 3001000, flags: 3}},
];
incompleteControlCapture.feedBase64(b64(
  incompleteRows.map(record => JSON.stringify(record)).join("\n") + "\n"));
const incompleteControlSummary = incompleteControlCapture.finish();
assert.equal(incompleteControlSummary.valid_frames.lcc, 3);
assert.equal(incompleteControlSummary.heater_series.at(-1)[1], 100,
  "incomplete egress must not change original ingress analysis");
assert.deepEqual(incompleteControlSummary.applied_heater_series,
  [[1, null], [2, null], [3, null]],
  "partial enqueue, inconsistent count, or non-complete flags are unknown, not applied samples");

const injectionCapture = makeAnalyzer();
injectionCapture.reset("control-injection.jsonl", 94);
injectionCapture.feedBase64(b64(JSON.stringify({
  sequence: 1, source: "lcc", direction: "lcc_to_gicar",
  origin: "generated", elapsed_us: 2000000, hex: "8000070007",
  record_type: "control_injection", request_id: 3, session_id: "session-a",
  boundary_frame_id: 9, generation: 2,
  egress: {hex: "8000070007", length: 5, tx_fifo_enqueued: 5,
    tx_fifo_enqueued_us: 2001000, flags: 0},
  capture_schema_revision: 3,
}) + "\n"));
const injectionSummary = injectionCapture.finish();
assert.equal(injectionSummary.control_injections, 1);
assert.equal(injectionSummary.valid_frames.lcc, 0,
  "generated control injections are not ingress sensor samples");
assert.ok(injectionSummary.signal_events.some(event =>
  event.type === "control-injection"));

const incremental = makeAnalyzer();
incremental.reset("incremental.jsonl", 94);
const firstIncrementalRow = row(1, "gicar", gicar(0), 0);
incremental.feedBase64(b64(firstIncrementalRow));
assert.equal(incremental.finish().records, 1);
assert.equal(incremental.finish().records, 1,
  "repeated summaries must not replay a final JSONL record");
const secondIncrementalRow = row(2, "gicar", gicar(0), 1);
incremental.feedBase64(b64(secondIncrementalRow.slice(0, 20)));
assert.equal(incremental.finish().records, 1,
  "an incomplete concurrent write must remain buffered");
incremental.feedBase64(b64(secondIncrementalRow.slice(20) + "\n"));
assert.equal(incremental.finish().records, 2);

analyzer.replace("return {records: state.records, shots: state.shots.length};");
assert.deepEqual(analyzer.runReplacement(), {records: 12, shots: 1});
console.log("PASS worker decoding, inferred steam toggles/gap recovery, shot analysis, and replaceable worker code");
