import {chartColors} from "./config.js";

  function drawShareTrace(ctx, series, x, y) {
    const [times, values] = series.values;
    ctx.strokeStyle = series.stroke;
    ctx.lineWidth = series.dash ? 1.5 : 2;
    ctx.setLineDash(series.dash || []);
    ctx.lineJoin = "round";
    ctx.beginPath();
    for (let i = 0; i < times.length; ++i) {
      if (!Number.isFinite(values[i])) continue;
      const at = x(times[i]), height = y(values[i]);
      if (!Number.isFinite(values[i - 1])) {
        ctx.moveTo(at, height);
        if (!Number.isFinite(values[i + 1])) ctx.arc(at, height, 1, 0, Math.PI * 2);
      } else {
        if (series.stepped) ctx.lineTo(at, y(values[i - 1]));
        ctx.lineTo(at, height);
      }
    }
    ctx.stroke();
    ctx.setLineDash([]);
  }

  function layoutSharePlots(view, {ctx, text, wrap, width, padding, font}) {
    const inner = width - padding * 2;
    const stageRows = view.phases.map(phase => ({
      ...phase, lines: wrap(phase.label, inner - 115, "14px " + font),
    }));
    const duration = phase => (phase.end - phase.start).toFixed(3) + " s";
    const time = t => (t - view.origin).toFixed(3);
    const selected = stageRows.find(p => p.selected);
    const current = stageRows.find(p => p.current) || (stageRows.length === 1 && stageRows[0]);
    const caption = current ? wrap(current.label + " · " + time(current.start) + "–" +
      time(current.end) + " s · " + duration(current), inner, "14px " + font) : [];
    const warning = view.notice ? wrap(view.notice, inner, "14px " + font) : [];
    const stageHeight = stageRows.length > 1 ?
      32 + stageRows.reduce((n, p) => n + p.lines.length * 20 + 6, 0) : 0;
    const plotHeight = 120, panelHeight = plotHeight + 77;
    const heading = view.interrupted ? "Interrupted recording" : "Shot profile";
    const height = 60 + (caption.length + warning.length) * 21 +
      view.plots.length * panelHeight + stageHeight;

    function draw(y) {
      const left = padding + 42, right = width - padding - 16;
      const x = t => left + (t - view.min) * (right - left) / (view.max - view.min);
      const ticks = view.ticks(right - left);
      const {muted, pressure: blue} = chartColors;
      const windowLabel = view.cursor == null ? "" : "Cursor " + time(view.cursor) + " s";
      text(heading, padding, y, "600 17px");
      ctx.textAlign = "right";
      text(windowLabel, width - padding, y + 2, "14px", muted);
      ctx.textAlign = "left";
      y += 26;
      for (const line of caption) {
        text(line, padding, y, "14px", current.selected ? blue : muted);
        y += 21;
      }
      y += 8;
      // Keep the strip, highlight, cursor and every series on the same transform.
      for (const phase of [...stageRows].reverse()) {
        const start = x(Math.max(view.min, phase.start));
        const stop = x(Math.min(view.max, phase.end));
        ctx.fillStyle = phase.selected ? blue :
          phase.outside || phase.unknown ? chartColors.outside : chartColors.stage;
        if (phase.unknown) {
          for (let at = start; at < stop; at += 5) ctx.fillRect(at, y + 4, 2, 2);
        } else ctx.fillRect(start, y, Math.max(1, stop - start - 2), 10);
      }
      if (view.cursor != null && stageRows.length) {
        ctx.fillStyle = chartColors.ink;
        ctx.fillRect(x(view.cursor) - .75, y - 2, 1.5, 14);
      }
      y += 26;
      for (const plot of view.plots) {
        const color = plot.series[0].stroke;
        text(plot.title, padding, y, "600 15px");
        ctx.textAlign = "right";
        text(plot.reading, width - padding, y, "600 16px", color);
        text(plot.stamp, width - padding, y + 20, "12px", muted);
        ctx.textAlign = "left";
        if (plot.note) {
          const target = plot.series.find(series => series.dash);
          if (target) {
            ctx.fillStyle = target.stroke;
            for (let at = 0; at < 24; at += 8) ctx.fillRect(padding + at, y + 26, 5, 1.5);
          }
          text(plot.note, padding + (target ? 29 : 0), y + 20, "12px", muted);
        }
        const top = y + 42, bottom = top + plotHeight;
        const py = n => bottom - (n - plot.min) * plotHeight / (plot.max - plot.min);
        if (selected) {
          ctx.fillStyle = chartColors.highlight;
          const start = Math.max(left, x(selected.start));
          ctx.fillRect(start, top, Math.max(1, Math.min(right, x(selected.end)) - start), plotHeight);
        }
        ctx.textAlign = "right";
        for (const value of plot.yTicks) {
          ctx.fillStyle = chartColors.grid;
          ctx.fillRect(left, py(value), right - left, .75);
          text(String(+value.toFixed(2)), left - 8, py(value) - 6, "12px", muted);
        }
        ctx.textAlign = "center";
        let edge = 0;
        for (const tick of ticks) {
          ctx.fillStyle = chartColors.grid;
          ctx.fillRect(x(tick), top, .75, plotHeight);
          const label = +(tick - view.origin).toFixed(3) + " s";
          ctx.font = "12px " + font;
          const half = ctx.measureText(label).width / 2;
          const center = Math.min(width - half - 6, x(tick));
          if (center - half > edge) {
            text(label, center, bottom + 7, "12px", muted);
            edge = center + half + 6;
          }
        }
        ctx.textAlign = "left";
        ctx.save();
        ctx.beginPath(); ctx.rect(left, top - 1, right - left, plotHeight + 2); ctx.clip();
        for (const series of plot.series) drawShareTrace(ctx, series, x, py);
        if (!plot.series[0].values[1].some(Number.isFinite))
          text("No readings", left + 10, top + 48, "14px", muted);
        if (view.cursor != null) {
          ctx.fillStyle = chartColors.ink;
          ctx.fillRect(x(view.cursor) - .5, top, 1, plotHeight);
        }
        ctx.restore();
        if (plot.sample) {
          ctx.beginPath(); ctx.arc(x(plot.sample.time), py(plot.sample.value), 4, 0, 2 * Math.PI);
          ctx.fillStyle = color; ctx.fill();
          ctx.strokeStyle = chartColors.paper; ctx.lineWidth = 1.5; ctx.stroke();
        }
        y += panelHeight;
      }
      if (stageHeight) {
        text("Observed stages", padding, y, "600 16px");
        y += 32;
        for (const phase of stageRows) {
          const color = phase.selected ? blue : muted;
          phase.lines.forEach((line, i) => text(line, padding, y + i * 20, "14px", color));
          ctx.textAlign = "right";
          text(duration(phase), width - padding, y, "14px", color);
          ctx.textAlign = "left";
          y += phase.lines.length * 20 + 6;
        }
      }
      for (const line of warning) {
        text(line, padding, y + 6, "14px", "#87551c");
        y += 21;
      }
    }
    return {height, draw};
  }

  function createShotShareFile(document, shotId, root, review, view) {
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
    const text = (value, x, top, style, color = chartColors.ink) => {
      ctx.font = style + " " + font; ctx.fillStyle = color;
      ctx.fillText(value, x, top);
    };
    const plots = layoutSharePlots(view, {ctx, text, wrap, width, padding, font});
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
    const plotsY = statsY + rowHeights[0] + gap + rowHeights[1] + 28;
    canvas.height = Math.ceil((plotsY + plots.height + padding) * 2);
    ctx.scale(2, 2);
    ctx.fillStyle = chartColors.paper;
    ctx.fillRect(0, 0, width, canvas.height / 2);
    ctx.textBaseline = "top";
    title.forEach((line, index) => text(line, padding, padding + index * 26, "600 18px"));
    if (reviewHeight) {
      ctx.fillStyle = chartColors.highlight;
      ctx.beginPath(); ctx.roundRect(padding, reviewY, inner, reviewHeight, 14); ctx.fill();
      text("Tasting review", padding + 16, reviewY + 13, "600 17px");
      if (modifier) {
        const label = modifier[0].toUpperCase() + modifier.slice(1);
        ctx.font = "600 13px " + font;
        const pill = ctx.measureText(label).width + 20;
        const x = width - padding - 16 - pill;
        ctx.fillStyle = "#d1f4ef";
        ctx.beginPath(); ctx.roundRect(x, reviewY + 10, pill, 24, 12); ctx.fill();
        text(label, x + 10, reviewY + 14, "600 13px", "#00695e");
      }
      ratings.forEach(({label, value}, index) => {
        const x = padding + 16 + (index % 2) * (inner / 2);
        const top = reviewY + 45 + Math.floor(index / 2) * 54;
        text(label, x, top, "600 13px");
        ctx.font = "20px " + font;
        const stars = "★★★★★", star = "★";
        const step = ctx.measureText(star).width;
        text(stars, x, top + 17, "20px", "#c1d0df");
        ctx.save();
        ctx.beginPath(); ctx.rect(x, top + 17, value * step, 28); ctx.clip();
        text(stars, x, top + 17, "20px", "#a36420");
        ctx.restore();
        text(value + " / 5", x + step * 5 + 9, top + 20, "14px", chartColors.muted);
      });
      lines.forEach((line, index) => text(line, padding + 16,
        reviewY + 43 + ratingHeight + index * 21, "15px"));
    }
    metrics.forEach((metric, index) => {
      const x = padding + index % 2 * (cardWidth + gap);
      const top = statsY + (index < 2 ? 0 : rowHeights[0] + gap);
      ctx.fillStyle = chartColors.highlight;
      ctx.beginPath(); ctx.roundRect(x, top, cardWidth, rowHeights[index < 2 ? 0 : 1], 14);
      ctx.fill();
      text(metric.label, x + 16, top + 16, "14px", chartColors.muted);
      let size = 28;
      ctx.font = "600 " + size + "px " + font;
      while (size > 17 && ctx.measureText(metric.value).width > cardWidth - 32)
        ctx.font = "600 " + --size + "px " + font;
      text(metric.value, x + 16, top + 40, "600 " + size + "px");
      metric.notes.forEach((line, at) => text(line, x + 16, top + 78 + at * 20,
        "13px", chartColors.muted));
    });
    plots.draw(plotsY);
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
