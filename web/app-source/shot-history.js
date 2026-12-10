export function createShotState(dateRange = null) {
  if (!dateRange) {
    const today = new Date();
    const format = date => [date.getFullYear(),
      String(date.getMonth() + 1).padStart(2, "0"),
      String(date.getDate()).padStart(2, "0")].join("-");
    dateRange = {from: format(new Date(today.getFullYear(), today.getMonth(),
      today.getDate() - 6)), to: format(today)};
  }
  return {shotHistory: {subview: "history", items: [], nextOffset: 0, eof: false, loaded: false,
    loadError: "", storageRetryPending: false, storageRetryAtMs: 0,
    selectedId: "", linkedId: "", compareId: "", comparisonEnabled: false, validOnly: true,
    dateRange, undatedCount: 0, detailById: new Map(),
    samplesById: new Map(), scaleEventsById: new Map(),
    pressureEventsById: new Map(), paging: false},
    shotStatistics: {items: [], loaded: false, loading: false, error: "",
      sequence: 0, snapshotRowid: null, cacheFromUtcUs: null,
      cacheToUtcUs: null, lastUpdatedMs: null, pendingRefresh: false,
      period: "month", grain: "week", measure: "count", recipeId: "all",
      chartBack: 0, selectedBucket: null, tablePage: 0,
      dayKey: null, monthKey: null},
    calendarMonth: new Date(), calendarChoosingEnd: false};
}

export function createShotHistory(dependencies) {
  const {byId, controller, document, monotonicNow, runShotOperation, shotPageSize, shotState, showStoredShot} = dependencies;
    const state = shotState.shotHistory;
    let recordingGeneration = 0, pageSequence = 0, selectionSequence = 0, comparisonSequence = 0;
    const active = () => state.subview === "history" && !byId("shots-view").hidden;

    function invalidateReads() {
      ++recordingGeneration;
      ++pageSequence;
      ++selectionSequence;
      ++comparisonSequence;
      state.paging = false;
    }

    function changeSubview(subview) {
      if (state.subview === subview) return;
      invalidateReads();
      state.subview = subview;
    }

    function openLink(id) {
      invalidateReads();
      state.linkedId = state.selectedId = id;
      renderShotPickers();
    }

    function enter() {
      return state.loaded ? selectVisibleShot() : loadShotPage(true);
    }

    function recordingWanted(id) {
      const generation = recordingGeneration;
      return () => generation === recordingGeneration && active() &&
        (id === state.selectedId || state.comparisonEnabled && id === state.compareId);
    }

    function beginSelectionRead(id) {
      const sequence = ++selectionSequence;
      ++comparisonSequence;
      return () => sequence === selectionSequence && id === state.selectedId && active();
    }

    function beginComparisonRead() {
      const sequence = ++comparisonSequence;
      return () => sequence === comparisonSequence && active();
    }

    function pickOtherShot(items) {
      return String(items.find(item => String(item.id) !== state.selectedId)?.id || "");
    }

    function selectShot(id) {
      state.selectedId = id;
      state.linkedId = "";
      if (state.compareId === id) state.compareId = pickOtherShot(visibleShotItems());
      dependencies.onSelection("push");
      renderShotPickers();
      return showStoredShot();
    }

    function selectComparison(id) {
      state.compareId = id;
      return dependencies.refreshComparison();
    }

    function enableComparison(enabled) {
      state.comparisonEnabled = enabled;
      if (enabled && state.compareId === state.selectedId)
        state.compareId = pickOtherShot(visibleShotItems());
      renderShotPickers();
      return dependencies.refreshComparison();
    }

    function applyDateRange(from, to) {
      invalidateReads();
      state.dateRange = {from, to};
      state.linkedId = "";
      renderShotDateLabel();
      return loadShotPage(true);
    }

    function setValidOnly(enabled) {
      state.linkedId = "";
      state.validOnly = enabled;
      ++selectionSequence;
      ++comparisonSequence;
      const selection = selectVisibleShot();
      if (!state.paging && !state.eof && visibleShotItems().length < shotPageSize)
        return loadShotPage(false, shotPageSize);
      return selection;
    }
    function shotDateValue(date) {
      return [date.getFullYear(), String(date.getMonth() + 1).padStart(2, "0"),
        String(date.getDate()).padStart(2, "0")].join("-");
    }
    function parseShotDate(value) {
      if (!/^\d{4}-\d{2}-\d{2}$/.test(value)) return null;
      const [year, month, day] = value.split("-").map(Number);
      const date = new Date(year, month - 1, day);
      return shotDateValue(date) === value ? date : null;
    }
    function lastSevenShotDays() {
      const today = new Date();
      return {from: shotDateValue(new Date(today.getFullYear(), today.getMonth(), today.getDate() - 6)),
        to: shotDateValue(today)};
    }
    function renderShotDateLabel() {
      const range = shotState.shotHistory.dateRange, recent = lastSevenShotDays();
      const format = value => parseShotDate(value).toLocaleDateString(undefined,
        {day: "numeric", month: "short", year: "numeric"});
      byId("shots-date-label").textContent = (range.from === recent.from && range.to === recent.to ?
        "Last 7 days · " : "") + format(range.from) + " – " + format(range.to);
    }
    const shotLabel = shot => {
      const duration = Number.isFinite(shot.end_monotonic_us) && Number.isFinite(shot.start_monotonic_us) ?
        ((shot.end_monotonic_us - shot.start_monotonic_us) / 1e6).toFixed(1) + " s" : "in progress";
      const started = Number.isFinite(shot.start_utc_us) ?
        new Date(shot.start_utc_us / 1000).toLocaleString() : "Date unavailable";
      return started + " · " + duration;
    };

    function shotScaleCaptureOpen(shot) {
      return !!shot && (shot.status === "active" ||
        shot.scale_tail_reason === "open" || shot.scale_tail_reason === 2);
    }

    function cacheShotSamples(id, samples) {
      const cache = shotState.shotHistory.samplesById;
      cache.delete(id);
      cache.set(id, samples);
      while (cache.size > 4) cache.delete(cache.keys().next().value);
    }

    function cacheShotScaleEvents(id, events) {
      const cache = shotState.shotHistory.scaleEventsById;
      cache.delete(id);
      cache.set(id, events);
      while (cache.size > 4) cache.delete(cache.keys().next().value);
    }

    function cacheShotPressureEvents(id, events) {
      const cache = shotState.shotHistory.pressureEventsById;
      cache.delete(id);
      cache.set(id, events);
      while (cache.size > 4) cache.delete(cache.keys().next().value);
    }

    function visibleShotItems() {
      return state.validOnly ? state.items.filter(shot =>
        Number.isFinite(shot.start_monotonic_us) && Number.isFinite(shot.end_monotonic_us) &&
        shot.end_monotonic_us - shot.start_monotonic_us >= 10000000) : state.items;
    }

    function setShotLoading(loading, title = "Loading shot", message = "Preparing the full graph and statistics…") {
      byId("shot-loading").hidden = !loading;
      if (loading) byId("share-shot").hidden = true;
      if (loading) byId("shot-notice").hidden = true;
      byId("shot-loading-title").textContent = title;
      byId("shot-loading-message").textContent = message;
      byId("stored-shot-body").setAttribute("aria-busy", String(loading));
    }

    async function selectVisibleShot() {
      const items = visibleShotItems();
      if (!state.linkedId && !items.some(item => String(item.id) === state.selectedId)) {
        state.selectedId = items.length ? String(items[0].id) : "";
      }
      dependencies.onSelection();
      if (!items.some(item => String(item.id) === state.compareId) || state.compareId === state.selectedId) {
        state.compareId = pickOtherShot(items);
      }
      renderShotPickers();
      byId("shots-status").textContent = items.length ?
        items.length + " shot" + (items.length === 1 ? "" : "s") :
        "No stored shots match these filters.";
      if (state.undatedCount) byId("shots-status").textContent +=
        " · " + state.undatedCount + " without a recorded date excluded";
      if (state.selectedId) return showStoredShot();
      setShotLoading(false);
      byId("stored-shot-detail").textContent = "No stored shot selected.";
      byId("share-shot").hidden = true;
      byId("shot-share-status").hidden = true;
      byId("stored-shot-body").hidden = true;
      byId("refresh-selected-shot").hidden = true;
      byId("shot-technical-details").hidden = true;
      byId("shot-samples-status").textContent = "";
      byId("shot-notice").hidden = true;
      byId("load-more-samples").hidden = true;
      byId("shot-comparison").hidden = true;
    }

    function renderShotPickers() {
      dependencies.selectReview(controller.connection ? state.selectedId : "");
      const items = visibleShotItems().slice();
      if (state.linkedId && !items.some(item => String(item.id) === state.linkedId)) {
        items.unshift(state.detailById.get(state.linkedId) || {id: state.linkedId});
      }
      for (const [elementId, selectedId, placeholder] of [
        ["shot-picker", state.selectedId, items.length ? "Choose a shot" :
          state.loadError ? "Shot history unavailable" : state.loaded ? "No stored shots" : "Shot history not loaded"],
        ["compare-shot-picker", state.compareId, "Choose a second shot"]]) {
        const select = byId(elementId);
        select.replaceChildren();
        const first = document.createElement("option"); first.value = "";
        first.textContent = placeholder; select.appendChild(first);
        for (const shot of items) {
          const option = document.createElement("option"); option.value = String(shot.id);
          option.textContent = Number.isFinite(shot.start_monotonic_us) ? shotLabel(shot) : String(shot.id);
          select.appendChild(option);
        }
        select.value = selectedId;
        select.disabled = !controller.connection || items.length === 0 ||
          (elementId === "compare-shot-picker" && !state.comparisonEnabled);
      }
      byId("compare-shot-controls").hidden = !state.comparisonEnabled;
      byId("load-more-shots").disabled = !controller.connection || state.eof || state.paging;
    }

    async function loadShotPage(reset = false, minimumCount = null) {
      if (state.subview !== "history" ||
          (state.paging && !reset) || !controller.connection) return;
      const sequence = ++pageSequence;
      const current = () => sequence === pageSequence && active();
      const from = parseShotDate(state.dateRange.from).getTime();
      const through = parseShotDate(state.dateRange.to);
      const until = new Date(through.getFullYear(), through.getMonth(), through.getDate() + 1).getTime();
      state.paging = true;
      state.loadError = "";
      state.storageRetryPending = false;
      if (reset) {
        ++selectionSequence; ++comparisonSequence;
        state.items = []; state.nextOffset = 0; state.eof = false; state.loaded = false;
        state.selectedId = state.linkedId; state.compareId = ""; state.undatedCount = 0;
        byId("stored-shot-detail").textContent = "Loading shots in this date range…";
        byId("stored-shot-body").hidden = true;
        byId("shot-technical-details").hidden = true;
        byId("shot-samples-status").textContent = "";
        byId("shot-notice").hidden = true;
        byId("load-more-samples").hidden = true;
        byId("shot-comparison").hidden = true;
        setShotLoading(true, "Loading shot history", "Finding shots in your selected date range…");
      }
      byId("shots-status").textContent = reset ? "Loading stored shots…" : "Loading the next shot page…";
      renderShotPickers();
      try {
        const targetCount = minimumCount ?? visibleShotItems().length + shotPageSize;
        while (!state.eof && visibleShotItems().length < targetCount) {
          const offset = state.nextOffset;
          const page = await runShotOperation("page", [offset, shotPageSize], current);
          if (!current()) return;
          if (page.offset !== offset || !Array.isArray(page.items) || page.items.length > shotPageSize ||
              page.next_offset !== offset + page.items.length ||
              !page.eof && page.items.length === 0 || typeof page.eof !== "boolean") {
            throw new Error("Controller returned an invalid shot page.");
          }
          const matches = [];
          let undated = 0;
          for (const shot of page.items) {
            if (!Number.isFinite(shot.start_utc_us)) { undated++; continue; }
            const started = shot.start_utc_us / 1000;
            if (started >= from && started < until) matches.push(shot);
          }
          const existing = new Set(state.items.map(item => item.id));
          for (const shot of matches) if (!existing.has(shot.id)) state.items.push(shot);
          state.items.sort((a, b) => b.start_utc_us - a.start_utc_us || String(b.id).localeCompare(String(a.id)));
          state.nextOffset = page.next_offset; state.eof = page.eof;
          state.undatedCount += undated;
          byId("shots-status").textContent = "Finding shots in date range… " + state.nextOffset + " checked";
        }
        state.loaded = true;
        state.paging = false;
        await selectVisibleShot();
      } catch (error) {
        if (current()) {
          setShotLoading(false);
          state.loadError = error.message;
          state.storageRetryPending = error.code === "shot_store_unavailable";
          state.storageRetryAtMs = monotonicNow() + 5000;
          byId("shots-status").textContent = error.message;
          byId("stored-shot-detail").textContent = "Unable to load stored shots.";
        }
      } finally {
        if (sequence === pageSequence) {
          state.paging = false;
          renderShotPickers();
        }
      }
    }

  return {shotDateValue, parseShotDate, lastSevenShotDays, shotLabel, renderShotDateLabel,
    shotScaleCaptureOpen, cacheShotSamples, cacheShotScaleEvents, cacheShotPressureEvents,
    setShotLoading, renderShotPickers, loadShotPage, enter, leave: invalidateReads,
    openLink, changeSubview, selectShot, selectComparison, enableComparison, applyDateRange,
    setValidOnly, recordingWanted, beginSelectionRead, beginComparisonRead};
}
