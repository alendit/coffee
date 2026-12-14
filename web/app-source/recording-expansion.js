  function expandColumnRecording(recording) {
    if (!recording || typeof recording !== "object") return recording;
    if (!Object.prototype.hasOwnProperty.call(recording, "format")) {
      return {...recording, pressure_events: recording.pressure_events ||
        {offset: 0, next_offset: 0, eof: true, items: []}};
    }
    if (recording.format !== "columns-v1" || !recording.samples ||
        !recording.scale_events || !Array.isArray(recording.samples.columns) ||
        !Array.isArray(recording.scale_events.columns?.sample) ||
        !Array.isArray(recording.scale_events.columns?.quality)) {
      throw new Error("Controller returned an invalid columnar recording.");
    }
    const validateColumns = columns => {
      const seen = new Set();
      for (const name of columns) {
        if (typeof name !== "string" || !name || name === "__proto__" ||
            name === "constructor" || seen.has(name)) {
          throw new Error("Controller returned invalid recording columns.");
        }
        seen.add(name);
      }
    };
    validateColumns(recording.samples.columns);
    if (recording.thermal_samples) validateColumns(recording.thermal_samples.columns);
    validateColumns(recording.scale_events.columns.sample);
    validateColumns(recording.scale_events.columns.quality);
    const hasPressure = !!recording.pressure_events;
    if (hasPressure &&
        (!Array.isArray(recording.pressure_events.columns?.sample) ||
         !Array.isArray(recording.pressure_events.columns?.quality))) {
      throw new Error("Controller returned invalid pressure recording columns.");
    }
    if (hasPressure) {
      validateColumns(recording.pressure_events.columns.sample);
      validateColumns(recording.pressure_events.columns.quality);
    }
    const expandRows = (rows, schema, tagged, kindLabel = "scale") => {
      if (!Array.isArray(rows)) {
        throw new Error("Controller returned invalid columnar recording rows.");
      }
      return rows.map(row => {
        if (!Array.isArray(row)) {
          throw new Error("Controller returned an invalid columnar recording row.");
        }
        let kind = null, columns = schema, values = row;
        if (tagged) {
          kind = row[0];
          if (kind !== "sample" && kind !== "quality") {
            throw new Error("Controller returned an invalid " + kindLabel +
              " event kind.");
          }
          columns = schema[kind];
          if (!columns) {
            throw new Error("Controller returned an invalid " + kindLabel +
              " event kind.");
          }
          values = row.slice(1);
        }
        if (values.length !== columns.length) {
          throw new Error("Controller returned a short columnar recording row.");
        }
        const item = {};
        for (let index = 0; index < columns.length; index++) {
          const name = columns[index];
          item[name] = values[index];
          if (tagged && index === 0 && name === "event_sequence") {
            item.kind = kind;
          }
        }
        if (tagged && !Object.prototype.hasOwnProperty.call(item, "kind")) {
          item.kind = kind;
        }
        return item;
      });
    };
    const pressure = hasPressure ? {...recording.pressure_events,
      items: expandRows(recording.pressure_events.items,
        recording.pressure_events.columns, true, "pressure")} :
      {offset: 0, next_offset: 0, eof: true, items: []};
    return {...recording,
      samples: {...recording.samples,
        thermal_samples: recording.thermal_samples ?
          expandRows(recording.thermal_samples.items,
                     recording.thermal_samples.columns, false) : [],
        items: expandRows(recording.samples.items,
                          recording.samples.columns, false)},
      scale_events: {...recording.scale_events,
        items: expandRows(recording.scale_events.items,
                          recording.scale_events.columns, true)},
      pressure_events: pressure};
  }

export {expandColumnRecording};
