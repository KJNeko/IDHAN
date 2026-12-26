const byId = id => document.getElementById(id);
const activeList = byId("active");
const historyList = byId("history");
const historyScroll = byId("history-scroll");
const activeSubscriptionList = byId("active-subscriptions");
const subscriptionHistory = byId("subscription-history");
const connection = byId("connection");
const activeItems = new Map();
const activeJobs = new Map();
const activeRows = new Map();
const activeSubscriptions = new Map();
const itemsByKey = new Map();
const itemsBySession = new Map();
const openSessionViews = new Map();
const subscriptionsByRun = new Map();
const historyCleanup = new WeakMap();
const historyLimit = 1000;
const laneList = byId("host-lanes");
const queueChart = byId("queue-chart");
const sessionQueueList = byId("session-queues");
const statsUpdated = byId("stats-updated");
const statsRawDetails = byId("stats-raw-details");
const statsRaw = byId("stats-raw");
let latestStats;
let statsFrame = 0;

const statusTones = new Map(Object.entries({
    Finished: "good",
    Failed: "bad",
    "Run error": "bad",
    "Could not start": "bad",
    "Connection lost": "bad",
    "Returned to queue": "warn",
    "Waiting for slot": "warn",
    Started: "active",
    "Preparing request": "active",
    "Awaiting reply": "active",
    Receiving: "active",
    Parsing: "active",
    Importing: "active",
    Running: "active",
    Syncing: "active",
    Checking: "active",
}));

function text(tag, textContent, className) {
    const element = document.createElement(tag);
    element.textContent = textContent;
    if (className) element.className = className;
    return element;
}

function setBadge(element, label, tone = statusTones.get(label) ?? "neutral") {
    if (element.textContent !== label) element.textContent = label;
    if (element.dataset.tone !== tone) element.dataset.tone = tone;
}

function badge(label, tone) {
    const element = text("span", "", "badge");
    setBadge(element, label, tone);
    return element;
}

function setConnection(state, label) {
    connection.dataset.state = state;
    connection.textContent = label;
}

function renderActive() {
    const processes = new Map();
    for (const [key, process] of activeItems) processes.set(`item:${key}`, process);
    for (const [key, process] of activeJobs) processes.set(`job:${key}`, process);

    for (const [key, row] of activeRows) {
        if (!processes.has(key)) {
            row.element.remove();
            activeRows.delete(key);
        }
    }

    for (const [key, process] of processes) {
        let row = activeRows.get(key);
        if (!row) {
            const element = document.createElement("li");
            element.className = "process";
            const heading = document.createElement("div");
            heading.className = "process-heading";
            const title = text("strong", "");
            const stage = badge("");
            const requests = document.createElement("div");
            heading.append(title, stage);
            element.append(heading, requests);
            activeList.append(element);
            row = {element, title, stage, requests, requestText: []};
            activeRows.set(key, row);
        }

        if (row.title.textContent !== process.title) row.title.textContent = process.title;
        setBadge(row.stage, process.stage);

        const requestText = Array.from(process.requests?.values() ?? [], request => {
            const status = [request.method, request.url ?? `Request #${request.request_id}`, request.stage];
            if (request.bytes_received != null) {
                const total = request.total_bytes == null ? "" : ` / ${formatBytes(request.total_bytes)}`;
                status.push(formatBytes(request.bytes_received) + total);
            }
            if (request.bytes_per_second != null) status.push(`${formatBytes(request.bytes_per_second)}/s`);
            return status.filter(Boolean).join(" · ");
        });
        if (requestText.length !== row.requestText.length || requestText.some((line, index) => line !== row.requestText[index])) {
            row.requests.replaceChildren(...requestText.map(line => text("p", line, "metadata")));
            row.requestText = requestText;
        }
    }

    byId("empty-active").hidden = activeRows.size > 0;
}

function preserveHistoryPosition(update) {
    if (historyScroll.scrollTop <= 0 || !historyList.children.length) {
        update();
        return;
    }

    // Find the first visible row so prepends and live updates above it keep the same offset.
    const viewportTop = historyScroll.getBoundingClientRect().top;
    const rows = historyList.children;
    let first = 0;
    let last = rows.length;
    while (first < last) {
        const middle = Math.floor((first + last) / 2);
        if (rows[middle].getBoundingClientRect().bottom <= viewportTop) first = middle + 1;
        else last = middle;
    }
    const anchor = rows[first];
    const top = anchor?.getBoundingClientRect().top;
    update();
    if (anchor?.parentNode === historyList) {
        historyScroll.scrollTop += anchor.getBoundingClientRect().top - top;
    }
}

function formatBytes(value) {
    if (value >= 1024 ** 3) return `${(value / 1024 ** 3).toFixed(1)} GiB`;
    if (value >= 1024 ** 2) return `${(value / 1024 ** 2).toFixed(1)} MiB`;
    if (value >= 1024) return `${(value / 1024).toFixed(1)} KiB`;
    return `${Math.round(value)} B`;
}

function formatDuration(milliseconds) {
    if (milliseconds < 1000) return `${Math.round(milliseconds)} ms`;
    if (milliseconds < 60000) return `${(milliseconds / 1000).toFixed(2)} s`;
    const minutes = Math.floor(milliseconds / 60000);
    return `${minutes}m ${Math.floor(milliseconds / 1000) % 60}s`;
}

function closeStep(track, at) {
    if (!track.step) return;
    if (at) track.step.end = at;
    else track.step.interrupted = true;
    track.step = undefined;
}

function startStep(track, attempt, label, at, request) {
    if (track.step?.label === label) return;
    closeStep(track, at);
    const step = {label, start: at, request};
    attempt.steps.push(step);
    track.step = step;
}

function requestLabel(request) {
    return [request.method, request.url, `Request #${request.request_id}`].filter(Boolean).join(" · ");
}

function observedItemDuration(attempt) {
    if (attempt.end) {
        return `${attempt.observed ? "Observed " : ""}${formatDuration(attempt.end.tick - attempt.start.tick)}`;
    }
    return attempt.interrupted ? "End not observed" : "In progress";
}

function renderItemHistory(item) {
    const {attempt, title, summary, body} = item;
    const duration = observedItemDuration(attempt);
    const start = text("time", attempt.start.wall.toLocaleTimeString());
    start.dateTime = attempt.start.wall.toISOString();
    summary.replaceChildren(start, text("strong", title), badge(attempt.status), text("span", duration, "metadata"));

    const attempts = item.attempts.map((run, index) => {
        const section = document.createElement("section");
        section.className = "item-attempt";
        if (item.attempts.length > 1) section.append(text("h3", `Attempt ${index + 1}`));
        if (run.error) section.append(text("p", `${run.error.stage}: ${run.error.message}`, "item-error"));
        const list = document.createElement("ol");
        list.className = "timeline";
        for (const step of run.steps) {
            const entry = document.createElement("li");
            const offset = formatDuration(step.start.tick - run.start.tick);
            const end = step.end && formatDuration(step.end.tick - run.start.tick);
            const elapsed = step.end && formatDuration(step.end.tick - step.start.tick);
            const timing = step.end === step.start ? `+${offset}`
                : step.end ? `+${offset} → +${end} · ${elapsed}`
                    : `+${offset} · ${step.interrupted ? "End not observed" : "In progress"}`;
            entry.append(text("strong", step.label), text("span", timing, "step-time"));
            if (step.request) entry.append(text("p", requestLabel(step.request), "metadata"));
            list.append(entry);
        }
        section.append(list);
        return section;
    });
    body.replaceChildren(...attempts);
}

function makeHistoryEntry(title) {
    const summary = document.createElement("summary");
    const body = document.createElement("div");
    body.className = "item-history";
    const payloads = document.createElement("details");
    const raw = document.createElement("pre");
    payloads.append(text("summary", "Recent event payloads"), raw);
    const details = document.createElement("details");
    details.append(summary, body, payloads);
    const row = document.createElement("li");
    row.className = "event";
    row.append(details);
    const entry = {row, details, summary, body, payloads, raw, events: [], title};
    payloads.addEventListener("toggle", () => {
        raw.textContent = payloads.open ? JSON.stringify(entry.events, null, 2) : "";
    });
    return entry;
}

function recordPayload(entry, event) {
    entry.events.push(event);
    if (entry.events.length > 100) entry.events.shift();
    if (entry.payloads.open) entry.raw.textContent = JSON.stringify(entry.events, null, 2);
}

function makeItem(event, key) {
    const item = makeHistoryEntry(`Item #${event.item_id} · Session #${event.session_id}`);
    item.attempts = [];
    item.label = `Item #${event.item_id}`;
    item.sessionId = String(event.session_id);
    itemsByKey.set(key, item);
    const session = itemsBySession.get(item.sessionId) ?? new Map();
    session.set(key, item);
    itemsBySession.set(item.sessionId, session);
    historyCleanup.set(item.row, () => {
        if (activeItems.has(key)) return;
        itemsByKey.delete(key);
        session.delete(key);
        if (!session.size) itemsBySession.delete(item.sessionId);
        for (const run of openSessionViews.get(item.sessionId) ?? []) {
            run.itemRows.get(key)?.row.remove();
            run.itemRows.delete(key);
            run.itemsEmpty.hidden = run.itemRows.size > 0;
        }
    });
    return item;
}

function updateRequest(event, attempt, at) {
    if (event.request_id == null) return;
    const id = event.request_id;
    const request = attempt.requests.get(id) ?? {request_id: id};
    attempt.requests.set(id, request);
    Object.assign(request, event);
    if (event.type === "item.request.finished") {
        closeStep(request, at);
        request.finished = true;
        const label = event.outcome === "completed" ? "Request finished" : `Request ${event.outcome ?? "ended"}`;
        const status = event.status == null ? "" : ` · HTTP ${event.status}`;
        attempt.steps.push({label: label + status, start: at, end: at, request});
        return;
    }
    const phase = {
        "item.request.started": "Preparing request",
        "item.request.waiting": "Waiting for slot",
        "item.request.transfering": "Awaiting reply",
        "item.request.responded": "Receiving",
    }[event.type];
    if (phase) startStep(request, attempt, phase, at, request);
    if (event.type === "item.request.progress" && !request.step) {
        startStep(request, attempt, "Transfer observed", at, request);
    }
    request.stage = event.type === "item.request.progress" ? "Receiving" : phase ?? request.stage;
}

const requestPhases = ["Preparing request", "Waiting for slot", "Awaiting reply", "Receiving"];

function requestStatus(attempt) {
    const phases = [...attempt.requests.values()]
        .filter(request => !request.finished)
        .map(request => requestPhases.indexOf(request.stage));
    const furthest = Math.max(-1, ...phases);
    return requestPhases[furthest];
}

function updateItem(event, at) {
    const key = `${event.session_id}/${event.item_id}`;
    const item = itemsByKey.get(key) ?? makeItem(event, key);
    recordPayload(item, event);
    let attempt = item.attempt;
    if (!attempt || event.type === "item.started" || attempt.interrupted) {
        if (attempt && !attempt.end) interruptAttempt(attempt);
        attempt = {
            start: at, status: "Started", observed: event.type !== "item.started", steps: [], requests: new Map(),
        };
        item.attempt = attempt;
        item.attempts.push(attempt);
    }

    if (event.type === "item.started") {
        const kind = {url: "URL", file_import: "File import", generator: "Generator"}[event.kind] ?? "Item";
        item.label = `${kind} #${event.item_id}`;
        item.title = `${item.label} · Session #${event.session_id}`;
        startStep(attempt, attempt, "Started", at);
    } else if (event.type === "item.finished") {
        closeStep(attempt, at);
        attempt.end = at;
        attempt.status = {
            completed: "Finished",
            failed_error: "Failed",
            pending: "Returned to queue"
        }[event.status] ?? event.status;
        activeItems.delete(key);
    } else if (event.type.startsWith("item.request.")) {
        const requestAttempt = item.attempts.findLast(run => !run.interrupted && run.requests.has(event.request_id))
            ?? attempt;
        if (event.type === "item.request.started" && event.url) item.firstRequest ??= event.url;
        if (!attempt.end && event.type === "item.request.started") closeStep(attempt, at);
        if (!requestAttempt.requests.get(event.request_id)?.finished) updateRequest(event, requestAttempt, at);
        if (!attempt.end) attempt.status = requestStatus(attempt) ?? attempt.status;
    } else if (!attempt.end && event.type === "item.parsing") {
        attempt.status = "Parsing";
        startStep(attempt, attempt, "Parsing", at);
    } else if (!attempt.end && event.type === "item.importing") {
        attempt.status = "Importing";
        startStep(attempt, attempt, "Importing", at);
    } else if (!attempt.end && event.type === "item.error") {
        closeStep(attempt, at);
        attempt.status = "Failed";
        attempt.error = {stage: event.stage, message: event.message};
    }

    if (!attempt.end) {
        activeItems.set(key, {
            title: item.title,
            stage: attempt.status,
            requests: [...attempt.requests.values()].filter(request => !request.finished),
        });
    }
    renderItemHistory(item);
    for (const run of openSessionViews.get(item.sessionId) ?? []) updateSessionItem(run, key, item);
    if (!item.row.parentNode) prependHistory(item.row);
}

function interruptAttempt(attempt) {
    closeStep(attempt);
    for (const request of attempt.requests.values()) closeStep(request);
    attempt.interrupted = true;
}

function interruptActiveItems() {
    for (const key of activeItems.keys()) {
        const item = itemsByKey.get(key);
        interruptAttempt(item.attempt);
        item.attempt.status = "Connection lost";
        renderItemHistory(item);
        for (const run of openSessionViews.get(item.sessionId) ?? []) updateSessionItem(run, key, item);
    }
    activeItems.clear();
}

function prependRecent(list, row) {
    if (row.parentNode === list) return;
    list.prepend(row);
    if (list.childElementCount > historyLimit) {
        const oldest = list.lastElementChild;
        historyCleanup.get(oldest)?.();
        oldest.remove();
    }
}

function prependHistory(row) {
    prependRecent(historyList, row);
    byId("empty-history").hidden = true;
}

function updateJob(job) {
    if (job.job_id == null) return;
    const key = String(job.job_id);
    if (job.removed || job.completed || job.status !== "running") {
        activeJobs.delete(key);
        return;
    }
    activeJobs.set(key, {title: `${job.job_name || "Job"} #${key}`, stage: "Running"});
}

function updateSessionItem(run, key, item) {
    let entry = run.itemRows.get(key);
    if (!entry) {
        const row = document.createElement("li");
        const heading = document.createElement("div");
        heading.className = "process-heading";
        const label = text("strong", "");
        const status = text("span", "", "metadata");
        const request = text("p", "", "metadata");
        heading.append(label, status);
        row.append(heading, request);
        run.itemsList.append(row);
        entry = {row, label, status, request};
        run.itemRows.set(key, entry);
    }
    entry.label.textContent = item.label;
    entry.status.textContent = item.attempt.end
        ? `${item.attempt.status} · ${observedItemDuration(item.attempt)}`
        : item.attempt.status;
    entry.request.textContent = item.firstRequest ? `First request: ${item.firstRequest}` : "";
    entry.request.hidden = !item.firstRequest;
    run.itemsEmpty.hidden = true;
}

function detachSessionView(run) {
    const session = run.viewSession;
    if (session == null) return;

    const views = openSessionViews.get(session);
    views.delete(run);
    if (!views.size) openSessionViews.delete(session);
    run.viewSession = undefined;
    run.itemRows.clear();
    run.itemsList.replaceChildren();
}

function refreshSessionView(run) {
    const session = run.sessionId == null ? null : String(run.sessionId);
    run.itemsSection.hidden = session == null;
    if (run.details.open && run.viewSession === session) return;
    detachSessionView(run);
    if (!run.details.open || session == null) return;

    const views = openSessionViews.get(session) ?? new Set();
    views.add(run);
    openSessionViews.set(session, views);
    run.viewSession = session;
    run.itemsEmpty.hidden = true;
    for (const [key, item] of itemsBySession.get(session) ?? []) updateSessionItem(run, key, item);
    run.itemsEmpty.hidden = run.itemRows.size > 0;
}

function makeSubscriptionHistory(title, at) {
    const run = makeHistoryEntry(title);
    run.firstSeen = at;
    run.info = document.createElement("section");
    run.info.className = "item-attempt";
    run.itemsSection = document.createElement("section");
    run.itemsSection.className = "item-attempt";
    run.itemsEmpty = text("p", "No items observed for this session.", "metadata");
    run.itemsList = document.createElement("ul");
    run.itemsList.className = "session-items";
    run.itemRows = new Map();
    run.itemsSection.append(text("h3", "Session items"), run.itemsEmpty, run.itemsList);
    run.body.append(run.info, run.itemsSection);
    run.details.addEventListener("toggle", () => refreshSessionView(run));
    return run;
}

function renderSubscriptionHistory(run) {
    const start = text("time", run.firstSeen.wall.toLocaleTimeString());
    start.dateTime = run.firstSeen.wall.toISOString();
    const duration = run.end && run.start && !run.interrupted
        ? `${run.resumed ? "Observed " : ""}${formatDuration(run.end.tick - run.start.tick)}`
        : run.interrupted ? "Timing incomplete" : "";
    const discovered = run.discovered == null ? "" : `${run.discovered.toLocaleString()} new ${run.discovered === 1 ? "item" : "items"}`;
    const previous = run.previousDownloads == null ? "" : `${run.previousDownloads.toLocaleString()} previously downloaded`;
    const captions = [discovered, previous, duration].filter(Boolean).join(" · ");
    const title = run.generator ? `${run.generator} · ${run.title}` : run.title;
    run.summary.replaceChildren(start, text("strong", title));
    if (run.stage) run.summary.append(badge(run.stage));
    run.summary.append(text("span", captions, "metadata"));

    const parameters = Object.entries(run.parameters ?? {});
    if (parameters.length) {
        const preview = parameters.map(([name, value]) => `${name}=${value}`).join(" · ");
        run.summary.append(text("span", preview, "subscription-parameters"));
    }

    const details = document.createDocumentFragment();
    if (parameters.length) {
        const list = document.createElement("dl");
        list.className = "parameter-list";
        for (const [name, value] of parameters) list.append(text("dt", name), text("dd", String(value)));
        details.append(list);
    }
    if (run.sessionId != null) details.append(text("p", `Session #${run.sessionId}`, "metadata"));
    if (run.mode) details.append(text("p", run.mode === "sync" ? "Mode: Sync" : "Mode: Check", "metadata"));
    if (run.resumed) details.append(text("p", "Resumed after server restart", "metadata"));
    if (run.start) details.append(text("p", `Start observed at ${run.start.wall.toLocaleTimeString()}`, "metadata"));
    if (run.end) details.append(text("p", `Outcome observed at ${run.end.wall.toLocaleTimeString()}`, "metadata"));
    if (run.initialSync != null) {
        details.append(text("p", run.initialSync ? "Initial sync complete" : "Initial sync incomplete", "metadata"));
    }
    if (run.dead) details.append(text("p", "Marked inactive by the scheduler", "metadata"));
    else if (run.nextRun != null) {
        details.append(text("p", `Next check: ${new Date(run.nextRun * 1000).toLocaleString()}`, "metadata"));
    }
    if (run.error) details.append(text("p", run.error, "item-error"));
    run.info.replaceChildren(details);
}

function updateSubscriptionHeadings() {
    const hasActive = activeSubscriptionList.childElementCount > 0;
    const hasHistory = subscriptionHistory.childElementCount > 0;
    byId("active-subscriptions-heading").hidden = !hasActive;
    byId("subscription-history-heading").hidden = !hasHistory;
    byId("empty-subscriptions").hidden = hasActive || hasHistory;
}

function updateSubscription(event, at) {
    const id = event.subscription_id;
    const root = event.root_item_id;
    const key = root == null ? null : `${id}/${root}`;
    let run = subscriptionsByRun.get(key);
    if (!run) {
        run = makeSubscriptionHistory(root == null ? `Subscription #${id}` : `Subscription #${id} · Run #${root}`, at);
        historyCleanup.set(run.row, () => {
            detachSessionView(run);
            if (key != null && !activeSubscriptions.has(key)) subscriptionsByRun.delete(key);
        });
        if (key != null) subscriptionsByRun.set(key, run);
    }

    recordPayload(run, event);
    run.sessionId = event.session_id ?? run.sessionId;
    refreshSessionView(run);
    run.generator = event.generator ?? run.generator;
    run.parameters = event.parameters ?? run.parameters;
    run.discovered = event.discovered_count ?? run.discovered;
    run.previousDownloads = event.previous_download_count ?? run.previousDownloads;
    if (event.type === "subscription.started" || event.type === "subscription.progress") {
        run.mode = event.mode ?? run.mode;
        run.stage = run.mode === "sync" ? "Syncing" : "Checking";
        if (event.type === "subscription.started") {
            run.start ??= at;
            run.resumed ||= Boolean(event.resumed);
        }
        activeSubscriptions.set(key, run);
    } else {
        run.end = at;
        run.nextRun = event.next_run_at;
        if (event.type === "subscription.finished") {
            run.stage = event.status === "completed" ? "Finished" : "Failed";
            run.initialSync = event.initial_sync_complete;
            run.dead = event.dead;
            run.error = event.error;
        } else {
            run.stage = event.stage === "preparing" ? "Could not start" : "Run error";
            run.error = event.message;
        }
        activeSubscriptions.delete(key);
    }
    renderSubscriptionHistory(run);
    if (activeSubscriptions.has(key)) {
        if (run.row.parentNode !== activeSubscriptionList) activeSubscriptionList.prepend(run.row);
    } else {
        prependRecent(subscriptionHistory, run.row);
    }
    updateSubscriptionHeadings();
}

function interruptActiveSubscriptions() {
    for (const [key, run] of activeSubscriptions) {
        activeSubscriptions.delete(key);
        run.interrupted = true;
        run.stage = "Connection lost";
        renderSubscriptionHistory(run);
        prependRecent(subscriptionHistory, run.row);
    }
    updateSubscriptionHeadings();
}

function appendHistory(stream, payload, event) {
    const type = typeof event?.type === "string"
        ? (event.type.startsWith(`${stream}.`) ? event.type : `${stream}.${event.type}`)
        : stream;
    const identity = [
        event?.subscription_id == null ? "" : `Subscription #${event.subscription_id}`,
        event?.root_item_id == null ? "" : `Run #${event.root_item_id}`,
        event?.session_id == null ? "" : `Session #${event.session_id}`,
        event?.item_id == null ? "" : `Item #${event.item_id}`,
        event?.request_id == null ? "" : `Request #${event.request_id}`,
        event?.job_id == null ? "" : `Job #${event.job_id}`,
    ].filter(Boolean);

    const now = new Date();
    const time = text("time", now.toLocaleTimeString());
    time.dateTime = now.toISOString();
    const summary = document.createElement("summary");
    summary.append(time, text("strong", type));
    if (identity.length) summary.append(text("span", ` · ${identity.join(" · ")}`, "metadata"));

    const details = document.createElement("details");
    details.append(summary);
    if (payload) details.append(text("pre", event === undefined ? payload : JSON.stringify(event, null, 2)));
    const row = document.createElement("li");
    row.className = "event";
    row.append(details);
    prependHistory(row);
}

function setStat(id, value, note = "") {
    const tile = byId(id);
    tile.querySelector(".stat-value").textContent = value == null ? "-" : Number(value).toLocaleString();
    tile.querySelector(".stat-note").textContent = note;
}

function formatRate(rate) {
    if (!rate) return "Unlimited";

    return `${rate.requests} per ${rate.window_seconds} s`;
}

function laneState(lane, now) {
    if (lane.paused_until_ms > now) {
        const resumes = new Date(lane.paused_until_ms).toLocaleTimeString();
        return {label: "Rate limited", tone: "warn", note: `Resumes at ${resumes}`};
    }
    if (lane.backoff_ms > 0) {
        return {label: "Backing off", tone: "warn", note: `Backoff ${formatDuration(lane.backoff_ms)}`};
    }
    if (lane.saturated) return {label: "Saturated", tone: "active"};
    if (lane.active > 0) return {label: "Active", tone: "active"};

    const waitingForSlot = lane.queued > 0 && lane.ready_at_ms > now;
    if (waitingForSlot) {
        const ready = new Date(lane.ready_at_ms).toLocaleTimeString();
        return {label: "Waiting for slot", tone: "warn", note: `Next slot at ${ready}`};
    }
    if (lane.queued > 0) return {label: "Queued", tone: "active"};
    return {label: "Idle", tone: "neutral"};
}

function renderLane(key, lane, state) {
    const row = document.createElement("li");
    row.className = "process lane";
    row.dataset.tone = state.tone;
    row.classList.toggle("idle", state.tone === "neutral");

    const heading = document.createElement("div");
    heading.className = "process-heading";
    const name = text("strong", key);
    name.title = lane.host && lane.host !== key ? `${key} (host ${lane.host})` : key;
    heading.append(name, badge(state.label, state.tone));

    const concurrency = lane.concurrency > 0 ? lane.concurrency : null;
    const active = concurrency ? `${lane.active ?? 0} / ${concurrency} active` : `${lane.active ?? 0} active`;
    const facts = document.createElement("div");
    facts.className = "lane-facts";
    facts.append(text("span", active), text("span", `${lane.queued ?? 0} queued`), text("span", formatRate(lane.rate)));
    for (const fact of facts.children) fact.title = fact.textContent;

    const note = text("p", state.note ?? "", "lane-note");
    note.title = note.textContent;
    row.append(heading, facts, note);
    return row;
}

function renderQueueChart(lanes) {
    const deepest = Math.max(1, ...lanes.map(({lane}) => lane.queued ?? 0));

    const rows = lanes.map(({key, lane, state}) => {
        const queued = lane.queued ?? 0;
        const row = document.createElement("li");
        row.dataset.tone = state.tone;
        row.title = `${key}: ${queued.toLocaleString()} queued`;

        const track = document.createElement("div");
        track.className = "queue-track";
        const fill = document.createElement("div");
        fill.className = "queue-fill";
        fill.style.inlineSize = `${(queued / deepest) * 100}%`;
        track.append(fill);

        row.append(text("span", key, "queue-host"), track, text("span", queued.toLocaleString(), "queue-count"));
        return row;
    });

    queueChart.replaceChildren(...rows);
    byId("queue-chart-heading").hidden = lanes.length === 0;
}

function renderLanes(lanes, now) {
    const sorted = lanes
        .map(([key, lane]) => ({key, lane, state: laneState(lane, now)}))
        .toSorted((left, right) => left.key.localeCompare(right.key));

    renderQueueChart(sorted);
    laneList.replaceChildren(...sorted.map(({key, lane, state}) => renderLane(key, lane, state)));
    byId("empty-lanes").hidden = lanes.length > 0;
    return sorted.filter(({state}) => state.tone === "warn").length;
}

function renderSessionQueue(session) {
    const row = document.createElement("li");
    row.className = "process";

    const activeItems = session.active_items ?? 0;
    const queuedItems = session.queued_items ?? 0;
    const state = activeItems > 0 ? badge(`${activeItems} active`, "active")
        : queuedItems > 0 ? badge("Queued", "warn")
            : badge("Idle");

    const heading = document.createElement("div");
    heading.className = "process-heading";
    heading.append(text("strong", `Session #${session.session_id}`), state);

    const counts = `${queuedItems.toLocaleString()} queued · ${(session.incoming?.queued ?? 0).toLocaleString()} incoming`;
    row.append(heading, text("p", counts, "metadata"));

    const queues = [
        {name: "Imports", ...session.import_queue},
        ...(session.parser_queues ?? []).map(queue => ({name: queue.parser ?? "Unmatched", ...queue})),
    ].filter(queue => queue.queued > 0 || queue.active_item_id != null);

    if (queues.length) {
        const list = document.createElement("dl");
        list.className = "parameter-list queue-list";
        for (const queue of queues) {
            const detail = [`${queue.queued.toLocaleString()} queued`];
            if (queue.active_item_id != null) detail.push(`item #${queue.active_item_id} active`);
            list.append(text("dt", queue.name), text("dd", detail.join(" · ")));
        }
        row.append(list);
    }

    return row;
}

function renderSessionQueues(sessions) {
    const sorted = sessions.toSorted((left, right) =>
        (right.active_items ?? 0) - (left.active_items ?? 0)
        || (right.queued_items ?? 0) - (left.queued_items ?? 0)
        || left.session_id - right.session_id);

    sessionQueueList.replaceChildren(...sorted.map(renderSessionQueue));
    byId("empty-session-queues").hidden = sessions.length > 0;
}

function renderStats(stats) {
    const now = Date.now();
    const runtime = stats.runtime ?? {};
    const network = stats.network ?? {};
    const lanes = Object.entries(network.host_lanes ?? {});
    const totalConnections = network.connection_limits?.total;

    const limitedLanes = renderLanes(lanes, now);
    renderSessionQueues(stats.sessions ?? []);

    setStat("stat-sessions", runtime.active_sessions);
    setStat("stat-active-items", runtime.active_items);
    setStat("stat-queued-items", runtime.queued_items);
    setStat("stat-active-requests", runtime.active_requests, totalConnections > 0 ? `of ${totalConnections} connections` : "");
    setStat("stat-queued-requests", runtime.queued_requests);
    setStat("stat-hosts", lanes.length, limitedLanes ? `${limitedLanes} limited` : "");

    const observed = new Date(stats.observed_at_ms ?? now);
    statsUpdated.textContent = `Updated ${observed.toLocaleTimeString()}`;
    statsUpdated.dateTime = observed.toISOString();
    byId("draining").hidden = !network.draining;
    if (statsRawDetails.open) statsRaw.textContent = JSON.stringify(stats, null, 2);

    byId("empty-stats").hidden = true;
    byId("stats-detail").hidden = false;
    document.body.classList.remove("stats-stale");
}

function updateStats(event) {
    latestStats = event;
    statsFrame ||= requestAnimationFrame(() => {
        statsFrame = 0;
        renderStats(latestStats);
    });
}

statsRawDetails.addEventListener("toggle", () => {
    statsRaw.textContent = statsRawDetails.open && latestStats ? JSON.stringify(latestStats, null, 2) : "";
});

function handleFrame(frame) {
    let stream = "message";
    const data = [];
    for (const line of frame.split(/\r?\n/)) {
        if (line.startsWith("event:")) stream = line.slice(6).trim() || "message";
        if (line.startsWith("data:")) data.push(line.slice(5).replace(/^ /, ""));
    }
    if (!data.length) return;
    const payload = data.join("\n");
    let event;
    try {
        event = JSON.parse(payload);
    } catch {
        // Keep non-JSON frames visible in the history.
    }
    if (stream === "item" && typeof event?.type === "string" && event.session_id != null && event.item_id != null) {
        preserveHistoryPosition(() => updateItem(event, {wall: new Date(), tick: performance.now()}));
        renderActive();
        return;
    }
    if (stream === "subscription" && event?.subscription_id != null &&
        ["subscription.started", "subscription.progress", "subscription.finished", "subscription.error"].includes(event.type)) {
        updateSubscription(event, {wall: new Date(), tick: performance.now()});
        return;
    }
    if (stream === "downloader" && event?.type === "downloader.stats") {
        updateStats(event);
        return;
    }
    preserveHistoryPosition(() => appendHistory(stream, payload, event));

    if (stream === "job" && event?.type === "snapshot") {
        activeJobs.clear();
        for (const job of event.jobs ?? []) updateJob(job);
        renderActive();
    } else if (stream === "job" && event?.type === "status") {
        updateJob(event);
        renderActive();
    }
}

async function listen() {
    while (true) {
        try {
            const response = await fetch("/api/events", {headers: {"X-Downloader-WebUI": "1"}});
            if (!response.ok) throw new Error(`Server returned HTTP ${response.status}`);
            setConnection("live", "Live");
            activeJobs.clear();
            renderActive();

            const stream = response.body.pipeThrough(new TextDecoderStream());
            let buffer = "";
            for await (const chunk of stream) {
                buffer += chunk;
                let boundary;
                while ((boundary = /\r?\n\r?\n/.exec(buffer))) {
                    handleFrame(buffer.slice(0, boundary.index));
                    buffer = buffer.slice(boundary.index + boundary[0].length);
                }
            }
            setConnection("connecting", "Disconnected. Reconnecting…");
        } catch (error) {
            setConnection("error", `${error.message}. Retrying…`);
        }
        document.body.classList.add("stats-stale");
        preserveHistoryPosition(interruptActiveItems);
        interruptActiveSubscriptions();
        renderActive();
        await new Promise(resolve => setTimeout(resolve, 1500));
    }
}

void listen();
