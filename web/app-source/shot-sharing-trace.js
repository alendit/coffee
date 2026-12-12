import {phaseLabel} from "./shot-profile.js";

  function createShotShareFile(document, shotId, root = globalThis, review = null) {
    const canvas = document.createElement("canvas"), width = 540, padding = 24;
    const inner = width - padding * 2, gap = 12, cardWidth = (inner - gap) / 2;
    canvas.width = width * 2;
    const ctx = canvas.getContext("2d");
    const font = "system-ui, sans-serif";
    const wrap = (text, maxWidth, style) => {
      ctx.font = style;
      const lines = [];
      let line = "";
      for (const word of text.trim().split(/\s+/)) {
        if (line && ctx.measureText(line + " " + word).width > maxWidth) {
          lines.push(line); line = "";
        }
        if (ctx.measureText(word).width > maxWidth) {
          for (const character of word) {
            if (line && ctx.measureText(line + character).width > maxWidth) {
              lines.push(line); line = "";
            }
            line += character;
          }
        } else line += (line ? " " : "") + word;
      }
      if (line) lines.push(line);
      return lines;
    };
    const title = wrap(document.getElementById("stored-shot-detail").textContent,
      inner, "600 18px " + font);
    const metrics = [...document.querySelectorAll(".shot-stats .metric")].map(metric => ({
      label: metric.querySelector("span").textContent,
      value: metric.querySelector("strong").textContent,
      notes: [...metric.querySelectorAll("small")].flatMap(note =>
        wrap(note.textContent, cardWidth - 32, "13px " + font)),
    }));
    const rowHeights = [0, 2].map(start => Math.max(...metrics.slice(start, start + 2)
      .map(metric => Math.max(96, 90 + metric.notes.length * 20))));
    const charts = ["stored-shot-chart", "stored-scale-chart"].map((id, index) => {
      const host = document.getElementById(id), source = host.chart.ctx.canvas;
      let x = 0, y = 0;
      ctx.font = "13px " + font;
      const legend = [...host.previousElementSibling.querySelectorAll("span")]
        .filter(item => !item.hidden).map(item => {
          const itemWidth = 28 + ctx.measureText(item.textContent).width;
          if (x && x + itemWidth > inner) { x = 0; y += 24; }
          const entry = {text: item.textContent, x, y,
            color: root.getComputedStyle(item).color};
          x += itemWidth + 16;
          return entry;
        });
      const legendHeight = legend.length ? y + 24 : 0;
      x = 0; y = 0;
      const phases = (host.chartConfig.options.phases || []).map((phase, index) => {
        const text = (index ? "> " : "") + phaseLabel(phase);
        const itemWidth = ctx.measureText(text).width;
        if (x && x + itemWidth > inner) { x = 0; y += 24; }
        const entry = {text, x, y, color: phase.color};
        x += itemWidth + 8;
        return entry;
      });
      return {source, legend, legendHeight, phases, phaseHeight: phases.length ? y + 24 : 0,
        height: inner * source.height / source.width,
        title: index === 0 ? "Temperature and control" : "Scale, pump and pressure"};
    });
    const ratings = ["Overall", "Sweetness", "Smoothness", "Acidity"]
      .map(label => ({label, value: review?.[label.toLowerCase()]}))
      .filter(rating => Number.isFinite(rating.value));
    const modifier = review?.modifier;
    const note = review?.notes?.trim();
    const lines = note ? note.split(/\r\n?|\n/).flatMap(paragraph =>
      paragraph.trim() ? wrap(paragraph, inner - 32, "15px " + font) : [""]) : [];
    const reviewY = padding + title.length * 26 + 18;
    const ratingHeight = Math.ceil(ratings.length / 2) * 54;
    const reviewHeight = ratings.length || modifier || lines.length ?
      55 + ratingHeight + lines.length * 21 : 0;
    const statsY = reviewY + (reviewHeight ? reviewHeight + gap : 0);
    let y = statsY + rowHeights[0] + gap + rowHeights[1] + 28;
    canvas.height = Math.ceil((y + charts.reduce((sum, chart) =>
      sum + 30 + chart.legendHeight + chart.height + chart.phaseHeight + 28, 0)) * 2);
    ctx.scale(2, 2);
    ctx.fillStyle = "#fffdf8";
    ctx.fillRect(0, 0, width, canvas.height / 2);
    ctx.textBaseline = "top";
    const text = (value, x, top, style, color = "#283f49") => {
      ctx.font = style + " " + font; ctx.fillStyle = color;
      ctx.fillText(value, x, top);
    };
    title.forEach((line, index) => text(line, padding, padding + index * 26, "600 18px"));
    if (reviewHeight) {
      ctx.fillStyle = "#f6efdf";
      ctx.beginPath(); ctx.roundRect(padding, reviewY, inner, reviewHeight, 14); ctx.fill();
      text("Tasting review", padding + 16, reviewY + 13, "600 17px");
      if (modifier) {
        const label = modifier[0].toUpperCase() + modifier.slice(1);
        ctx.font = "600 13px " + font;
        const pill = ctx.measureText(label).width + 20;
        const x = width - padding - 16 - pill;
        ctx.fillStyle = "#e1ebe2";
        ctx.beginPath(); ctx.roundRect(x, reviewY + 10, pill, 24, 12); ctx.fill();
        text(label, x + 10, reviewY + 14, "600 13px", "#3d6555");
      }
      ratings.forEach(({label, value}, index) => {
        const x = padding + 16 + (index % 2) * (inner / 2);
        const top = reviewY + 45 + Math.floor(index / 2) * 54;
        text(label, x, top, "600 13px");
        ctx.font = "20px " + font;
        const stars = "★★★★★", star = "★";
        const step = ctx.measureText(star).width;
        text(stars, x, top + 17, "20px", "#c8bb9f");
        ctx.save();
        ctx.beginPath(); ctx.rect(x, top + 17, value * step, 28); ctx.clip();
        text(stars, x, top + 17, "20px", "#a36420");
        ctx.restore();
        text(value + " / 5", x + step * 5 + 9, top + 20, "14px", "#634b32");
      });
      lines.forEach((line, index) => text(line, padding + 16,
        reviewY + 43 + ratingHeight + index * 21, "15px"));
    }
    metrics.forEach((metric, index) => {
      const x = padding + index % 2 * (cardWidth + gap);
      const top = statsY + (index < 2 ? 0 : rowHeights[0] + gap);
      ctx.fillStyle = index === 1 ? "#eaf0f4" : "#edf2e8";
      ctx.beginPath(); ctx.roundRect(x, top, cardWidth, rowHeights[index < 2 ? 0 : 1], 14);
      ctx.fill();
      text(metric.label, x + 16, top + 16, "14px", "#65736f");
      text(metric.value, x + 16, top + 40, "600 28px");
      metric.notes.forEach((line, at) => text(line, x + 16, top + 78 + at * 20,
        "13px", "#65736f"));
    });
    for (const chart of charts) {
      text(chart.title, padding, y, "600 17px");
      y += 30;
      for (const entry of chart.legend) {
        ctx.fillStyle = entry.color;
        ctx.fillRect(padding + entry.x, y + entry.y + 7, 18, 2);
        text(entry.text, padding + entry.x + 26, y + entry.y, "13px", entry.color);
      }
      y += chart.legendHeight;
      ctx.drawImage(chart.source, padding, y, inner, chart.height);
      y += chart.height + 8;
      for (const entry of chart.phases)
        text(entry.text, padding + entry.x, y + entry.y, "13px", entry.color);
      y += chart.phaseHeight + 20;
    }
    // Encode synchronously so navigator.share still runs in the tap's user activation.
    const bytes = Uint8Array.from(root.atob(canvas.toDataURL("image/png").split(",")[1]),
      character => character.charCodeAt(0));
    return new root.File([bytes], "victoria-shot-" + shotId + ".png", {type: "image/png"});
  }

  function decodeTaskTrace(task) {
    const chart = task && task.chart_trace;
    const rows = chart && chart.schema === "coffee-task-trace-v1" &&
      Array.isArray(chart.rows) ? chart.rows : [];
    const bins = Number.isInteger(chart && chart.bins) && chart.bins > 0 ?
      chart.bins : 76;
    const targetSeconds = Number.isFinite(chart && chart.target_s) &&
      chart.target_s > 0 ? chart.target_s : 40;
    let observedSeconds = Number.isFinite(task && task.trace_observed_span_s) ?
      task.trace_observed_span_s : Number.isFinite(task && task.total_duration_s) ?
      task.total_duration_s : 0;
    const detail = task && task.history_detail;
    if (["history", "result"].includes(task?.view) &&
        !Number.isFinite(task.trace_observed_span_s) && detail &&
        Number.isFinite(detail.start_monotonic_us) &&
        Number.isFinite(detail.end_monotonic_us) &&
        detail.end_monotonic_us >= detail.start_monotonic_us) {
      observedSeconds = (detail.end_monotonic_us - detail.start_monotonic_us) / 1e6;
    }
    observedSeconds = Math.max(0, Math.min(targetSeconds, observedSeconds));
    const temperature = [], heat = [], flow = [], pump = [], pressure = [];
    // Each compact bin contains the latest observation in its interval.
    // Inspection keeps blank bins so it cannot draw across a recording gap.
    const inspection = {temperature: [], heater: [], pump: [], pressure: [], weight: [], flow: []};
    if (chart?.units?.[6] === "target_decibar") inspection.target = [];
    const binSeconds = targetSeconds / Math.max(1, bins - 1);
    const reading = (value, max, scale = 1, min = 0) =>
      Number.isInteger(value) && value >= min && value <= max ? value / scale : null;
    for (let index = 0; index < bins; index++) {
      const x = bins <= 1 ? 0 : index * targetSeconds / (bins - 1);
      const row = rows[index];
      const temperatureDeciC = Array.isArray(row) ? row[0] : null;
      const heater = Array.isArray(row) ? row[1] : null;
      const reportedFlow = Array.isArray(row) ? row[2] : null;
      const request = Array.isArray(row) ? row[3] : null;
      const pressureDecibar = Array.isArray(row) ? row[4] : null;
      if (x <= observedSeconds) {
        const close = Math.min(observedSeconds, (index + 1) * binSeconds);
        inspection.temperature.push([close, reading(temperatureDeciC, 1500, 10)]);
        inspection.heater.push([close, reading(heater, 100)]);
        inspection.pump.push([close, reading(request, 100)]);
        inspection.pressure.push([close, reading(pressureDecibar, 160, 10)]);
        inspection.weight.push([close, reading(row?.[5], 253, 2)]);
        inspection.flow.push([close, reading(reportedFlow, 250, 100, -250)]);
        if (inspection.target) inspection.target.push([close, reading(row?.[6], 160, 10)]);
      }
      const integer = value => Number.isInteger(value);
      const temperatureUnobserved = temperatureDeciC === 65534;
      const temperatureValue = integer(temperatureDeciC) &&
        temperatureDeciC >= 0 && temperatureDeciC !== 65535 &&
        temperatureDeciC <= 1500 ? temperatureDeciC / 10 : null;
      // Omit unobserved bins; explicit null rows still break that series.
      if (!temperatureUnobserved) temperature.push([x, temperatureValue]);
      if (!(integer(heater) && heater === 254)) {
        heat.push([x, integer(heater) && heater >= 0 && heater <= 100 ? heater : null]);
      }
      if (x <= observedSeconds && integer(reportedFlow) &&
          reportedFlow !== 255 && Math.abs(reportedFlow) <= 250) {
        flow.push([x, reportedFlow / 100]);
      }
      if (!(integer(request) && request === 254)) {
        pump.push([x, integer(request) && request >= 0 && request <= 100 ?
          request : null]);
      }
      if (rows.length === bins && x <= observedSeconds &&
          !(integer(pressureDecibar) && pressureDecibar === 254)) {
        pressure.push([x, integer(pressureDecibar) && pressureDecibar >= 0 &&
          pressureDecibar <= 160 ?
          pressureDecibar / 10 : null]);
      }
    }
    // Join real readings across gaps; hold the nearest reading at observed edges.
    // Future recipe padding and a wholly absent scale never acquire a flow line.
    if (flow.length) {
      if (flow[0][0] > 0) flow.unshift([0, flow[0][1]]);
      const last = flow[flow.length - 1];
      if (last[0] < observedSeconds) flow.push([observedSeconds, last[1]]);
    }
    return {bins, binSeconds, targetSeconds, observedSeconds, temperature, heat, flow, inspection, pump, pressure,
      revision: chart && chart.revision, key: chart && chart.key};
  }

export {createShotShareFile, decodeTaskTrace};
