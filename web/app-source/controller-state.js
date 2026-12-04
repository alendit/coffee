export function createControllerState() {
  return {connected: false, polling: false, timer: null, state: null,
    graphCursor: null, graphRuntimeId: null, graphs: null,
    connectionSequence: 0, stateRequestSequence: 0, pollingRequestId: null,
    stateReceivedAtMs: null, connection: null, lastTimerState: null};
}

export function createMonitoringState() {
  return {value: null, updatedAt: null, error: "", loading: false,
    requestSequence: 0};
}
