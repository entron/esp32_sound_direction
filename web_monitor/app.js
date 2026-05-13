const MAX_ANGLE_DEG = 90;
const HISTORY_WINDOW_MS = 12000;
const DEFAULT_HEADER = {
    dBSPL1: 0,
    dBSPL2: 1,
    level_diff_db: 2,
    corr_peak: 3,
    delay_samples: 4,
    delay_samples_frac: 5,
    delay_us: 6,
    angle_deg: 7,
    delay_confidence: 8,
};

const state = {
    port: null,
    reader: null,
    eventSource: null,
    readAbort: false,
    lineBuffer: "",
    headerMap: { ...DEFAULT_HEADER },
    latestMetrics: null,
    lastValidMetrics: null,
    linkStatus: "Idle",
    displayedAngleDeg: 0,
    displayedVelocity: 0,
    lastValidAtMs: 0,
    lastFrameAtMs: performance.now(),
    holdMs: 260,
    springStrength: 14,
    damping: 6.5,
    history: [],
};

const ui = {
    connectSerialButton: document.getElementById("connect-serial-button"),
    connectWifiButton: document.getElementById("connect-wifi-button"),
    baudRateInput: document.getElementById("baud-rate"),
    linkStatus: document.getElementById("link-status"),
    needleValue: document.getElementById("needle-value"),
    rawValue: document.getElementById("raw-value"),
    trackingState: document.getElementById("tracking-state"),
    confidenceValue: document.getElementById("confidence-value"),
    corrValue: document.getElementById("corr-value"),
    splValue: document.getElementById("spl-value"),
    delayValue: document.getElementById("delay-value"),
    diffValue: document.getElementById("diff-value"),
    holdSlider: document.getElementById("hold-slider"),
    holdOutput: document.getElementById("hold-output"),
    springSlider: document.getElementById("spring-slider"),
    springOutput: document.getElementById("spring-output"),
    dampingSlider: document.getElementById("damping-slider"),
    dampingOutput: document.getElementById("damping-output"),
    ticks: document.getElementById("ticks"),
    labels: document.getElementById("labels"),
    needleGroup: document.getElementById("needle-group"),
    historyCanvas: document.getElementById("history-canvas"),
};

function clamp(value, minValue, maxValue) {
    return Math.min(maxValue, Math.max(minValue, value));
}

function formatAngle(value) {
    if (!Number.isFinite(value)) {
        return "--";
    }
    const rounded = Math.abs(value) < 0.05 ? 0 : value;
    return `${rounded.toFixed(1)}°`;
}

function formatNumber(value, digits = 2, suffix = "") {
    if (!Number.isFinite(value)) {
        return "--";
    }
    return `${value.toFixed(digits)}${suffix}`;
}

function dialRadiansForAngle(angleDeg) {
    return ((-angleDeg) * Math.PI / 180) - (Math.PI / 2);
}

function pointOnDial(angleDeg, radius) {
    const a = dialRadiansForAngle(angleDeg);
    return {
        x: 260 + (Math.cos(a) * radius),
        y: 260 + (Math.sin(a) * radius),
    };
}

function buildDial() {
    for (let angle = MAX_ANGLE_DEG; angle >= -MAX_ANGLE_DEG; angle -= 5) {
        const major = angle % 30 === 0;
        const inner = pointOnDial(angle, major ? 134 : 144);
        const outer = pointOnDial(angle, 168);
        const tick = document.createElementNS("http://www.w3.org/2000/svg", "line");
        tick.setAttribute("x1", inner.x.toFixed(2));
        tick.setAttribute("y1", inner.y.toFixed(2));
        tick.setAttribute("x2", outer.x.toFixed(2));
        tick.setAttribute("y2", outer.y.toFixed(2));
        tick.setAttribute("class", major ? "tick-major" : "tick-minor");
        ui.ticks.appendChild(tick);

        if (major) {
            const labelPoint = pointOnDial(angle, 197);
            const label = document.createElementNS("http://www.w3.org/2000/svg", "text");
            label.setAttribute("x", labelPoint.x.toFixed(2));
            label.setAttribute("y", (labelPoint.y + 6).toFixed(2));
            label.setAttribute("class", "tick-label");
            label.textContent = angle > 0 ? `+${angle}` : `${angle}`;
            ui.labels.appendChild(label);
        }
    }
}

function updateControlOutputs() {
    state.holdMs = Number(ui.holdSlider.value);
    state.springStrength = Number(ui.springSlider.value);
    state.damping = Number(ui.dampingSlider.value);

    ui.holdOutput.textContent = `${state.holdMs} ms`;
    ui.springOutput.textContent = state.springStrength.toFixed(0);
    ui.dampingOutput.textContent = state.damping.toFixed(1);
}

function setLinkStatus(text) {
    state.linkStatus = text;
    ui.linkStatus.textContent = text;
}

function supportsWebSerial() {
    return "serial" in navigator;
}

function activeInputLabel() {
    if (state.port) {
        return "Serial";
    }
    if (state.eventSource) {
        return "Wi-Fi";
    }
    return "";
}

function setSourceStatus(status) {
    const label = activeInputLabel();
    setLinkStatus(label ? `${label} ${status}` : status);
}

function updateConnectButtons() {
    if (!supportsWebSerial()) {
        ui.connectSerialButton.textContent = "Serial Unavailable";
        ui.connectSerialButton.disabled = true;
    } else {
        ui.connectSerialButton.disabled = false;
        ui.connectSerialButton.textContent = state.port ? "Disconnect Serial" : "Connect Serial";
    }

    ui.connectWifiButton.disabled = false;
    ui.connectWifiButton.textContent = state.eventSource ? "Disconnect Wi-Fi" : "Connect Wi-Fi";
}

function parseHeader(line) {
    if (!line.includes("angle_deg")) {
        return false;
    }

    const columns = line.split(",").map((part) => part.trim());
    const required = ["dBSPL1", "dBSPL2", "level_diff_db", "angle_deg"];
    if (!required.every((name) => columns.includes(name))) {
        return false;
    }

    const headerMap = {};
    columns.forEach((name, index) => {
        headerMap[name] = index;
    });
    state.headerMap = {
        ...DEFAULT_HEADER,
        ...headerMap,
    };
    return true;
}

function metricValue(parts, name) {
    const index = state.headerMap[name];
    if (typeof index !== "number" || index >= parts.length) {
        return Number.NaN;
    }
    return Number.parseFloat(parts[index]);
}

function recordHistory(nowMs, rawAngle, displayedAngle) {
    state.history.push({
        timeMs: nowMs,
        rawAngleDeg: Number.isFinite(rawAngle) ? rawAngle : Number.NaN,
        displayedAngleDeg: displayedAngle,
    });

    const cutoff = nowMs - HISTORY_WINDOW_MS;
    while (state.history.length > 2 && state.history[0].timeMs < cutoff) {
        state.history.shift();
    }
}

function handleCsvLine(line) {
    const trimmed = line.trim();
    if (!trimmed) {
        return;
    }

    if (parseHeader(trimmed)) {
        setSourceStatus("streaming");
        return;
    }

    if (!trimmed.includes(",")) {
        return;
    }

    const parts = trimmed.split(",").map((part) => part.trim());
    if (parts.length < 8) {
        return;
    }

    const metrics = {
        dbspl1: metricValue(parts, "dBSPL1"),
        dbspl2: metricValue(parts, "dBSPL2"),
        levelDiffDb: metricValue(parts, "level_diff_db"),
        corrPeak: metricValue(parts, "corr_peak"),
        delayUs: metricValue(parts, "delay_us"),
        angleDeg: metricValue(parts, "angle_deg"),
        delayConfidence: metricValue(parts, "delay_confidence"),
        receivedAtMs: performance.now(),
    };

    state.latestMetrics = metrics;

    if (Number.isFinite(metrics.angleDeg)) {
        metrics.angleDeg = clamp(metrics.angleDeg, -MAX_ANGLE_DEG, MAX_ANGLE_DEG);
        state.lastValidMetrics = metrics;
        state.lastValidAtMs = metrics.receivedAtMs;
    }

    setSourceStatus("streaming");
}

async function disconnectSerial(updateStatus = true) {
    state.readAbort = true;

    if (state.reader) {
        try {
            await state.reader.cancel();
        } catch (error) {
            console.warn("reader cancel failed", error);
        }
        state.reader.releaseLock();
        state.reader = null;
    }

    if (state.port) {
        try {
            await state.port.close();
        } catch (error) {
            console.warn("port close failed", error);
        }
        state.port = null;
    }

    updateConnectButtons();
    if (updateStatus) {
        setLinkStatus("Serial disconnected");
    }
}

async function connectSerial() {
    if (!supportsWebSerial()) {
        setLinkStatus("Web Serial unavailable");
        return;
    }

    if (state.eventSource) {
        disconnectWiFi(false);
    }

    const baudRate = Number(ui.baudRateInput.value) || 115200;
    state.readAbort = false;
    state.lineBuffer = "";

    try {
        const port = await navigator.serial.requestPort();
        await port.open({ baudRate });
        state.port = port;
        updateConnectButtons();
        setLinkStatus("Serial connected");

        port.addEventListener("disconnect", () => {
            disconnectSerial();
        }, { once: true });

        state.reader = port.readable.getReader();
        const decoder = new TextDecoder();

        while (!state.readAbort) {
            const { value, done } = await state.reader.read();
            if (done) {
                break;
            }
            if (!value) {
                continue;
            }

            state.lineBuffer += decoder.decode(value, { stream: true });
            const lines = state.lineBuffer.split(/\r?\n/);
            state.lineBuffer = lines.pop() ?? "";
            for (const line of lines) {
                handleCsvLine(line);
            }
        }
    } catch (error) {
        if (!state.readAbort) {
            console.error(error);
            setLinkStatus(error?.message ?? "Serial connect failed");
        }
    } finally {
        const statusBeforeClose = state.linkStatus;
        await disconnectSerial(false);
        if (statusBeforeClose.startsWith("Serial ")) {
            setLinkStatus("Serial disconnected");
        }
    }
}

function disconnectWiFi(updateStatus = true) {
    if (state.eventSource) {
        state.eventSource.close();
        state.eventSource = null;
    }

    updateConnectButtons();
    if (updateStatus) {
        setLinkStatus("Wi-Fi disconnected");
    }
}

async function connectWiFi() {
    if (state.port) {
        await disconnectSerial(false);
    }

    if (state.eventSource) {
        return;
    }

    try {
        const source = new EventSource("/events");
        state.eventSource = source;
        updateConnectButtons();
        setLinkStatus("Wi-Fi connecting");

        source.onopen = () => {
            if (state.eventSource === source) {
                setLinkStatus("Wi-Fi connected");
            }
        };

        source.onmessage = (event) => {
            if (state.eventSource === source) {
                handleCsvLine(event.data);
            }
        };

        source.onerror = () => {
            if (state.eventSource !== source) {
                return;
            }

            if (source.readyState === EventSource.CLOSED) {
                disconnectWiFi(false);
                setLinkStatus("Wi-Fi disconnected");
            } else {
                setLinkStatus("Wi-Fi reconnecting");
            }
        };
    } catch (error) {
        console.error(error);
        disconnectWiFi(false);
        setLinkStatus(error?.message ?? "Wi-Fi connect failed");
    }
}

function desiredAngleAt(nowMs) {
    if (!state.lastValidMetrics) {
        return 0;
    }

    if ((nowMs - state.lastValidAtMs) <= state.holdMs) {
        return state.lastValidMetrics.angleDeg;
    }

    return 0;
}

function updateReadouts(nowMs) {
    const latest = state.latestMetrics;
    const rawAngle = latest && Number.isFinite(latest.angleDeg) ? latest.angleDeg : Number.NaN;
    const stateName = !state.lastValidMetrics
        ? "Centering"
        : (nowMs - state.lastValidAtMs) <= state.holdMs
            ? (Number.isFinite(rawAngle) ? "Tracking" : "Holding")
            : "Returning";

    ui.needleValue.textContent = formatAngle(state.displayedAngleDeg);
    ui.rawValue.textContent = state.lastValidMetrics ? formatAngle(state.lastValidMetrics.angleDeg) : "--";
    ui.trackingState.textContent = stateName;
    ui.confidenceValue.textContent = latest ? formatNumber(latest.delayConfidence, 2) : "--";
    ui.corrValue.textContent = latest ? formatNumber(latest.corrPeak, 3) : "--";
    ui.splValue.textContent = latest
        ? `${formatNumber(latest.dbspl1, 1)} / ${formatNumber(latest.dbspl2, 1)} dBSPL`
        : "-- / -- dBSPL";
    ui.delayValue.textContent = latest ? formatNumber(latest.delayUs, 1, " us") : "--";
    ui.diffValue.textContent = latest ? formatNumber(latest.levelDiffDb, 1, " dB") : "--";
}

function drawHistory(nowMs) {
    const canvas = ui.historyCanvas;
    const ctx = canvas.getContext("2d");
    const width = canvas.width;
    const height = canvas.height;
    ctx.clearRect(0, 0, width, height);

    ctx.fillStyle = "rgba(255, 255, 255, 0.02)";
    ctx.fillRect(0, 0, width, height);

    ctx.strokeStyle = "rgba(255, 245, 223, 0.10)";
    ctx.lineWidth = 1;
    for (let i = 1; i <= 5; ++i) {
        const y = (height / 6) * i;
        ctx.beginPath();
        ctx.moveTo(0, y);
        ctx.lineTo(width, y);
        ctx.stroke();
    }

    ctx.fillStyle = "rgba(243, 228, 196, 0.68)";
    ctx.font = '12px "Trebuchet MS", sans-serif';
    ctx.fillText("+90", 10, 14);
    ctx.fillText("0", 10, height / 2 + 4);
    ctx.fillText("-90", 10, height - 8);

    const cutoff = nowMs - HISTORY_WINDOW_MS;
    const toX = (timeMs) => ((timeMs - cutoff) / HISTORY_WINDOW_MS) * width;
    const toY = (angleDeg) => ((MAX_ANGLE_DEG - angleDeg) / (MAX_ANGLE_DEG * 2)) * (height - 8) + 4;

    ctx.lineWidth = 2;

    let rawOpen = false;
    ctx.strokeStyle = "#ffb24d";
    ctx.beginPath();
    for (const sample of state.history) {
        if (!Number.isFinite(sample.rawAngleDeg)) {
            rawOpen = false;
            continue;
        }
        const x = toX(sample.timeMs);
        const y = toY(sample.rawAngleDeg);
        if (!rawOpen) {
            ctx.moveTo(x, y);
            rawOpen = true;
        } else {
            ctx.lineTo(x, y);
        }
    }
    ctx.stroke();

    let shown = false;
    ctx.strokeStyle = "#db5444";
    ctx.beginPath();
    for (const sample of state.history) {
        const x = toX(sample.timeMs);
        const y = toY(sample.displayedAngleDeg);
        if (!shown) {
            ctx.moveTo(x, y);
            shown = true;
        } else {
            ctx.lineTo(x, y);
        }
    }
    ctx.stroke();
}

function animate(nowMs) {
    const dt = clamp((nowMs - state.lastFrameAtMs) / 1000, 0.001, 0.05);
    state.lastFrameAtMs = nowMs;

    const targetAngle = desiredAngleAt(nowMs);
    const accel = (state.springStrength * (targetAngle - state.displayedAngleDeg))
        - (state.damping * state.displayedVelocity);
    state.displayedVelocity += accel * dt;
    state.displayedAngleDeg += state.displayedVelocity * dt;
    state.displayedAngleDeg = clamp(state.displayedAngleDeg, -MAX_ANGLE_DEG, MAX_ANGLE_DEG);

    const needleRotation = -state.displayedAngleDeg;
    ui.needleGroup.setAttribute("transform", `rotate(${needleRotation.toFixed(3)} 260 260)`);

    const rawAngle = state.latestMetrics && Number.isFinite(state.latestMetrics.angleDeg)
        ? state.latestMetrics.angleDeg
        : Number.NaN;
    recordHistory(nowMs, rawAngle, state.displayedAngleDeg);
    updateReadouts(nowMs);
    drawHistory(nowMs);

    requestAnimationFrame(animate);
}

function init() {
    buildDial();
    updateControlOutputs();
    updateConnectButtons();

    ui.connectSerialButton.addEventListener("click", () => {
        if (state.port) {
            disconnectSerial();
            return;
        }
        connectSerial();
    });

    ui.connectWifiButton.addEventListener("click", () => {
        if (state.eventSource) {
            disconnectWiFi();
            return;
        }
        connectWiFi();
    });

    for (const slider of [ui.holdSlider, ui.springSlider, ui.dampingSlider]) {
        slider.addEventListener("input", updateControlOutputs);
    }

    requestAnimationFrame(animate);
}

init();
