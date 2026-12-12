import {phaseLabel} from "./shot-profile.js";
import {drawExtractionWindows, drawChartIntervals, drawPumpStart} from "./chart-overlays.js";

  function drawSeries(host, rows, target, color, options = {}, root = globalThis) {
    if (!host) return;
    if (options.phaseReadout) {
      const phases = options.phases || [];
      const markup = phases.map(phase => '<span style="color:' + phase.color + '">' +
        phaseLabel(phase).replaceAll("&", "&amp;").replaceAll("<", "&lt;") + '</span>').join(' ');
      options.phaseReadout.hidden = !phases.length;
      if (options.phaseReadout.innerHTML !== markup) options.phaseReadout.innerHTML = markup;
    }
    // uPlot needs strictly increasing x values. At a shared interval boundary,
    // the new reading takes effect; retain explicit nulls to show capture gaps.
    const table = values => {
      const points = new Map();
      for (const row of values) {
        if (Array.isArray(row) && Number.isFinite(row[0])) {
          points.set(row[0], Number.isFinite(row[1]) ? row[1] : null);
        }
      }
      const times = [...points.keys()].sort((a, b) => a - b);
      return [times, times.map(time => points.get(time))];
    };
    const primary = table(rows);
    const first = options.xMin ?? primary[0][0] ?? 0;
    const last = Math.max(first + .001, options.xMax ?? primary[0].at(-1) ?? first + 1);
    const unit = options.unit || "°C";
    const formatTime = options.timeLabel || (value => value.toFixed(1) + " s");
    const precision = Number.isInteger(options.precision) ? options.precision :
      unit === "%" ? 0 : 1;
    const hasSecondary = !!options.secondary ||
      !!(options.secondaryOverlays && options.secondaryOverlays.length);
    const series = [{label: options.primaryLabel ||
      (unit === "%" ? "Heater request" : "Temperature"),
      stroke: color || "#54768b", scale: "y", stepped: options.stepped, points: options.points,
      values: primary, unit}, ...(options.overlays || []).map(item => ({
        ...item, scale: "y", unit, values: table(item.rows)}))];
    if (options.secondary) series.push({label: options.secondary.label || "Heat demand",
      scale: "heat", unit: "%", precision: 0,
      stroke: options.secondary.color, stepped: true,
      values: table(options.secondary.rows)});
    if (options.tertiary) series.push({label: options.tertiary.label || "Flow",
      scale: "flow", unit: "g/s", precision: options.tertiary.precision ?? 2,
      stroke: options.tertiary.color || "#54768b",
      spanGaps: options.tertiary.spanGaps ?? true,
      values: table(options.tertiary.rows)});
    if (options.pressure) series.push({
      label: options.pressure.label || "Pressure", scale: "pressure",
      unit: "bar", precision: 1,
      stroke: options.pressure.color || "#c14a90",
      values: table(options.pressure.rows)});
    for (const item of options.secondaryOverlays || []) series.push({
      label: item.label || "Pump request", scale: "heat", unit: "%",
      precision: 0, stroke: item.color, stepped: true,
      values: table(item.rows)});
    const readings = series.filter(item => item.scale === "y")
      .flatMap(item => item.values[1]).filter(Number.isFinite);
    if (Number.isFinite(target)) readings.push(target);
    let min = options.yMin ?? (readings.length ? readings.reduce((a, b) => Math.min(a, b), Infinity) : 0);
    let max = options.yMax ?? (readings.length ? readings.reduce((a, b) => Math.max(a, b), -Infinity) : 1);
    const pad = Math.max(.5, (max - min) * .08);
    if (options.yMin === undefined) min -= pad;
    if (options.yMax === undefined) max += pad;
    if (min === max) { min -= 1; max += 1; }
    series.push({label: options.targetLabel || "Target", scale: "y", unit, stroke: "#a28b65", dash: [5, 5],
      values: [[first, last], [target ?? null, target ?? null]]});
    const data = root.uPlot.join(series.map(item => item.values));
    const signature = JSON.stringify({aligned: options.alignTimeAxes === true,
      series: series.map(({label, stroke, scale, stepped, dash, spanGaps, points}) =>
        ({label, stroke, scale, stepped, dash, spanGaps, points}))});
    host.chartConfig = {options, formatTime, series};
    const size = () => ({width: Math.max(240, Math.round(host.clientWidth)),
      height: host.clientWidth < 480 ? 260 : 300});
    const updateReadout = plot => {
      const config = host.chartConfig, index = plot.cursor.idx;
      if (!config.options.readout) return;
      config.options.readout.hidden = config.options.readoutOnHover === true && index == null;
      if (config.options.sampleTimes && index != null) {
        const time = plot.posToVal(plot.cursor.left, "x");
        const phase = config.options.phases.find(p => p.start <= time && time < p.end);
        const [times, samples] = config.series[0].values;
        let low = 0, high = times.length;
        while (low < high) {
          const middle = (low + high) >>> 1;
          if (times[middle] <= time) low = middle + 1;
          else high = middle;
        }
        const value = samples[low - 1];
        config.options.readout.textContent = [config.formatTime(time), phase?.label, config.options.targetAt?.(time),
          Number.isFinite(value) ? value.toFixed(precision) + " " + unit +
            (config.options.binned ? " in bin " : " at ") + config.formatTime(times[low - 1]) : "—"].filter(Boolean).join(" · ");
        return;
      }
      config.options.readout.textContent = index == null ?
        (config.options.label || "History") + " · " + (config.options.caption || "Hover to inspect") :
        [(config.options.cursorLabel || config.formatTime)(plot.data[0][index]), ...config.series.slice(0, -1).map((item, i) => {
          let at = index;
          while (at > 0 && plot.data[i + 1][at] === undefined) --at;
          const value = plot.data[i + 1][at];
          const itemPrecision = Number.isInteger(item.precision) ? item.precision :
            item.unit === "%" ? 0 : item.unit === "g/s" ? 2 :
              item.unit === "bar" ? 1 : precision;
          return item.label + " " + (Number.isFinite(value) ?
            value.toFixed(itemPrecision) + " " + item.unit : "—");
        })].join(" · ");
    };
    if (host.chartSignature !== signature) {
      host.chart?.destroy();
      host.chart = null;
      host.chartSignature = signature;
    }
    const axis = {font: "12px system-ui, sans-serif", stroke: "#667675", gap: 8,
      grid: {stroke: "#e5e7df", width: 1}, ticks: {show: false}};
    const aligned = options.alignTimeAxes === true;
    const chartAxisFont = aligned || options.pressure ? "10px system-ui, sans-serif" :
      axis.font;
    const columnGap = 3, leftColumn = 36, rightColumn = 36;
    const compact = value => Number(value.toFixed(1)).toString();
    const alignedSplits = scale => plot => {
      const {min, max} = plot.scales[scale];
      return Number.isFinite(min) && Number.isFinite(max) ?
        Array.from({length: 5}, (_, index) => min + (max - min) * index / 4) : [];
    };
    // A second axis occupies zero extra width and draws in the same column.
    // Negative lineGap puts the prefixed second line above its tick anchor,
    // keeping the bottom pair clear of the time labels.
    const above = value => "\n" + value;
    const blankAxis = (size, side) => ({...axis, scale: "y", size, side,
      grid: {show: false}, splits: () => [], values: () => []});
    const axes = [{...axis, space: aligned || hasSecondary && !options.hideSecondaryAxis ? 95 : 75,
      size: 38,
      ...(options.xSplits ? {splits: plot => host.chartConfig.options.xSplits(plot)} : {}),
      ...(options.xAxisLabel ? {label: options.xAxisLabel, labelSize: 19, labelFont: axis.font} : {}),
      values: (plot, ticks) => ticks.map(value => host.chartConfig.formatTime(value))},
    {...axis, font: chartAxisFont,
      size: aligned ? leftColumn : unit === "%" || options.pressure ? 56 : 68,
      space: 48, stroke: color,
      ...(aligned ? {gap: columnGap, lineGap: -1.1, splits: alignedSplits("y")} : {}),
      values: (plot, ticks) => ticks.map(value => aligned ?
        (options.pressure ? above(compact(value) + unit) : compact(value) + unit) :
        value.toFixed(precision) + unit)}];
    if (options.pressure) axes.push({...axis, scale: "pressure", side: 3,
      size: 36, space: 48, font: "9px system-ui, sans-serif",
      splits: () => [0, 3, 6, 9, 12],
      stroke: options.pressure.color || "#c14a90",
      grid: {show: false},
      ...(aligned ? {font: chartAxisFont, size: () => 0,
        gap: columnGap - leftColumn, splits: alignedSplits("pressure")} : {}),
      values: (plot, ticks) => ticks.map(value => aligned ? compact(value) + "bar" :
        Math.round(value) === 12 ? "12 bar" : value.toFixed(0))});
    const percentColor = options.secondary ? options.secondary.color :
      options.secondaryOverlays && options.secondaryOverlays.length ?
        options.secondaryOverlays[0].color : "#956536";
    if (hasSecondary && !options.hideSecondaryAxis) axes.push({...axis,
      font: chartAxisFont,
      scale: "heat", side: 1, size: aligned ? rightColumn : options.pressure ? 44 : 56,
      space: 48, stroke: percentColor,
      grid: {show: false},
      ...(aligned ? {gap: columnGap, splits: alignedSplits("heat")} : {}),
      values: (plot, ticks) => ticks.map(value => value.toFixed(0) + "%")});
    else if (aligned && !options.tertiary) axes.push(blankAxis(rightColumn, 1));
    if (options.tertiary) axes.push({...axis, font: chartAxisFont,
      scale: "flow", side: 1, size: options.pressure ? 50 : 62,
      space: 48, stroke: options.tertiary.color || "#54768b",
      grid: {show: false},
      ...(aligned ? {size: hasSecondary && !options.hideSecondaryAxis ? () => 0 : rightColumn,
        gap: columnGap - (hasSecondary && !options.hideSecondaryAxis ? rightColumn : 0),
        lineGap: -1.1, splits: alignedSplits("flow")} : {}),
      values: (plot, ticks) => ticks.map(value => aligned ?
        (hasSecondary && !options.hideSecondaryAxis ? above(compact(value) + "g/s") :
          compact(value) + "g/s") : value.toFixed(1) + " g/s")});
    const flowMin = options.tertiary?.min ?? 0;
    const flowMax = options.tertiary?.max ?? 2.5;
    const config = {
      ...size(), padding: aligned ? [16, 2, 0, 2] : [16, options.xSplits ? 28 : 12, 0, 8],
      scales: {x: {time: false, auto: false, min: first, max: last},
        y: {auto: false, min, max}, heat: {auto: false, min: 0, max: 100},
        flow: {auto: false, min: flowMin, max: flowMax},
        pressure: {auto: false, min: 0, max: 12}},
      axes,
      series: [{}, ...series.map(item => ({label: item.label, stroke: item.stroke,
        scale: item.scale, width: item.dash ? 1 : 1.8, dash: item.dash,
        spanGaps: item.spanGaps === true, points: {show: item.points === true},
        ...(item.stepped ? {paths: root.uPlot.paths.stepped({align: 1})} : {})}))],
      legend: {show: options.legend === true, live: false}, select: {show: !!options.syncKey},
      cursor: {y: false, drag: {x: !!options.syncKey, y: false},
        ...(options.syncKey ? {sync: {key: options.syncKey, scales: ["x", null]}} : {})},
      hooks: {setCursor: [updateReadout],
        setScale: [(plot, key) => {
          if (key === "x" && host.chart && !host.refreshing && host.chartConfig.options.rememberZoom)
            host.chartConfig.options.rememberZoom(plot.scales.x.min, plot.scales.x.max);
        }],
        drawClear: [plot => drawExtractionWindows(plot, host.chartConfig.options.extractions, false),
          plot => drawChartIntervals(plot, host.chartConfig.options.phases ||
            host.chartConfig.options.bloomInterval)],
        draw: [plot => drawExtractionWindows(plot, host.chartConfig.options.extractions, true),
          plot => drawPumpStart(plot, host.chartConfig.options.pumpStart)]},
    };
    host.refreshing = true;
    if (!host.chart) host.chart = new root.uPlot(config, data, host);
    else host.chart.batch(() => {
      host.chart.setData(data, false);
      host.chart.setScale("x", {min: first, max: last});
      host.chart.setScale("y", {min, max});
      if (options.tertiary) host.chart.setScale("flow", {min: flowMin, max: flowMax});
    });
    host.refreshing = false;
    if (!host.chartResizeObserver) {
      host.chartResizeObserver = new ResizeObserver(() => {
        // Resize the contained canvas after the host's layout has settled.
        root.requestAnimationFrame(() => {
          if (host.clientWidth > 0) host.chart?.setSize(size());
        });
      });
      host.chartResizeObserver.observe(host);
    }
    updateReadout(host.chart);
  }

export {drawSeries};
