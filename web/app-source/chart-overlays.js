import {chartColors} from "./config.js";

  function drawExtractionWindows(plot, windows, edges) {
    if (!windows?.length) return;
    const {ctx, bbox} = plot, ratio = globalThis.uPlot.pxRatio;
    ctx.save();
    ctx.beginPath(); ctx.rect(bbox.left, bbox.top, bbox.width, bbox.height); ctx.clip();
    for (const window of windows) {
      const from = Math.max(plot.scales.x.min, window.start);
      const to = Math.min(plot.scales.x.max, window.end ?? 0);
      if (to < from) continue;
      const left = plot.valToPos(from, "x", true), right = plot.valToPos(to, "x", true);
      if (!edges) {
        ctx.fillStyle = "rgba(0, 153, 135, 0.09)";
        ctx.fillRect(left, bbox.top, right - left, bbox.height);
        continue;
      }
      ctx.strokeStyle = chartColors.stage; ctx.lineWidth = ratio;
      ctx.setLineDash([]); ctx.beginPath();
      if (window.start >= plot.scales.x.min) {
        ctx.moveTo(left, bbox.top); ctx.lineTo(left, bbox.top + bbox.height);
      }
      if (window.complete && window.end >= plot.scales.x.min && window.end <= plot.scales.x.max) {
        ctx.moveTo(right, bbox.top); ctx.lineTo(right, bbox.top + bbox.height);
      }
      ctx.stroke();
      const label = (window.end == null ? "Extracting · " : "Extraction · ") +
        window.duration.toFixed(1) + " s";
      ctx.font = `${12 * ratio}px system-ui, sans-serif`;
      if (right - left > ctx.measureText(label).width + 16 * ratio) {
        ctx.fillStyle = chartColors.weight; ctx.textBaseline = "top";
        ctx.fillText(label, left + 8 * ratio, bbox.top + 8 * ratio);
      }
    }
    ctx.restore();
  }

  function drawChartIntervals(plot, interval) {
    const intervals = Array.isArray(interval) ? interval :
      interval && typeof interval === "object" ? [interval] : [];
    if (!intervals.length) return;
    const {ctx, bbox} = plot;
    ctx.save();
    ctx.beginPath();
    ctx.rect(bbox.left, bbox.top, bbox.width, bbox.height);
    ctx.clip();
    for (const item of intervals) {
      if (!item || !Number.isFinite(item.start) ||
          !Number.isFinite(item.end) || item.end <= item.start) continue;
      const from = Math.max(plot.scales.x.min, item.start);
      const to = Math.min(plot.scales.x.max, item.end);
      if (to <= from) continue;
      const left = plot.valToPos(from, "x", true);
      const right = plot.valToPos(to, "x", true);
      ctx.fillStyle = item.background || item.color || "rgba(74, 132, 118, 0.16)";
      ctx.fillRect(left, bbox.top, right - left, bbox.height);
    }
    ctx.restore();
  }

  function drawPumpStart(plot, start) {
    if (!Number.isFinite(start)) return;
    const {ctx, bbox} = plot;
    const x = plot.valToPos(start, "x", true);
    ctx.save();
    ctx.strokeStyle = chartColors.pump;
    ctx.beginPath(); ctx.moveTo(x, bbox.top);
    ctx.lineTo(x, bbox.top + bbox.height); ctx.stroke();
    ctx.restore();
  }

export {drawExtractionWindows, drawChartIntervals, drawPumpStart};
