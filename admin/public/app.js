const apiPrefix = "/api/v1/";

function pick(object, ...names) {
	for (const name of names) {
		const value = object?.[name];
		if (value !== undefined && value !== null && value !== "") {
			return value;
		}
	}
}

function list(data, name, goName) {
	const items = Array.isArray(data) ? data : pick(data, name, goName);
	return Array.isArray(items) ? items : [];
}

function date(value) {
	const time = typeof value === "string" || typeof value === "number" ? new Date(value) : null;
	return time && Number.isFinite(time.getTime()) ? time : null;
}

function age(value) {
	const started = date(value);
	if (!started) {
		return "-";
	}
	const seconds = Math.max(0, Math.floor((Date.now() - started.getTime()) / 1000));
	return `${Math.floor(seconds / 60)}m ${seconds % 60}s`;
}

function size(bytes) {
	if (!Number.isFinite(bytes)) {
		return "-";
	}
	return bytes >= 1024 ** 2
		? `${(bytes / 1024 ** 2).toFixed(1)} MiB`
		: `${(bytes / 1024).toFixed(1)} KiB`;
}

function lastWrite(item) {
	return date(pick(item, "mod_time", "modTime", "ModTime"))?.toLocaleString() ?? "-";
}

function srtt(session) {
	const ms = pick(session, "srtt_ms", "rtt_ms", "srttMs", "rttMs", "SRTTMs", "RTTMs");
	const ns = pick(session, "srtt", "rtt", "SRTT", "RTT");
	const value = ms ?? (Number.isFinite(ns) ? ns / 1e6 : undefined);
	return Number.isFinite(value) ? `${value.toFixed(1)} ms` : "-";
}

function cell(row, value) {
	const td = row.insertCell();
	td.textContent = value ?? "-";
	return td;
}

function emptyRow(body, columns, message) {
	cell(body.insertRow(), message).colSpan = columns;
}

function renderSessions(body, sessions) {
	body.replaceChildren();
	for (const session of sessions) {
		const row = body.insertRow();
		const loss = pick(session, "loss", "Loss");
		const game = list(session, "files", "Files").find(file =>
			typeof file === "string" && file !== "" && !/^\/?VMC\//i.test(file)
		);
		cell(row, pick(session, "addr", "address", "Addr", "Address"));
		cell(row, pick(session, "device", "mac", "Device", "MAC"));
		cell(row, pick(session, "profile", "Profile"));
		cell(row, game);
		cell(row, age(pick(session, "started", "started_at", "startedAt", "Started")));
		cell(row, srtt(session));
		cell(row, pick(session, "retransmits", "Retransmits"));
		cell(row, Number.isFinite(loss) ? `${(loss * 100).toFixed(1)}%` : "-");
	}
	if (!sessions.length) {
		emptyRow(body, 8, "No live sessions.");
	}
}

function renderCards(body, cards) {
	body.replaceChildren();
	for (const card of cards) {
		const row = body.insertRow();
		const name = pick(card, "name", "Name");
		cell(row, name);
		cell(row, size(pick(card, "size", "Size")));
		cell(row, lastWrite(card));

		const versions = list(card, "versions", "Versions");
		const history = cell(row);
		if (!versions.length) {
			continue;
		}
		const entries = document.createElement("ul");
		for (const version of versions) {
			const versionName = pick(version, "name", "Name");
			const entry = document.createElement("li");
			entry.textContent = `${versionName ?? "-"} · ${size(pick(version, "size", "Size"))} · ${lastWrite(version)}`;
			const button = document.createElement("button");
			button.type = "button";
			button.textContent = "Restore";
			button.disabled = typeof name !== "string" || typeof versionName !== "string";
			button.addEventListener("click", () => restore(name, versionName, button));
			entry.append(button);
			entries.append(entry);
		}
		history.replaceChildren(entries);
	}
	if (!cards.length) {
		emptyRow(body, 4, "No memory cards.");
	}
}

async function api(path, options) {
	const response = await fetch(apiPrefix + path, options);
	if (!response.ok) {
		const text = await response.text();
		let message;
		try {
			message = pick(JSON.parse(text), "error", "message", "Error", "Message");
		} catch {
			// Some errors have a plain text body.
		}
		throw new Error(message ?? (text || `HTTP ${response.status}`));
	}
	return response.json();
}

function showMessage(element, message) {
	element.textContent = message;
	element.hidden = !message;
}

async function refresh(path, goName, render) {
	const error = document.getElementById(`${path}-error`);
	try {
		const data = await api(path);
		render(document.getElementById(path), list(data, path, goName));
		showMessage(error, "");
	} catch (failure) {
		showMessage(error, failure.message);
	}
}

let restoring = false;

async function restore(card, version, button) {
	if (restoring || !window.confirm(`Restore ${card} from ${version}?`)) {
		return;
	}
	restoring = true;
	button.disabled = true;
	const status = document.getElementById("restore-status");
	showMessage(status, "");
	status.classList.remove("error");
	try {
		await api(`cards/${encodeURIComponent(card)}/restore`, {
			method: "POST",
			headers: { "Content-Type": "application/json" },
			body: JSON.stringify({ version }),
		});
		showMessage(status, `Restored ${card} from ${version}.`);
		await refresh("cards", "Cards", renderCards);
	} catch (failure) {
		status.classList.add("error");
		showMessage(status, failure.message);
	} finally {
		restoring = false;
		button.disabled = false;
	}
}

function poll() {
	void refresh("sessions", "Sessions", renderSessions);
	if (!restoring) {
		void refresh("cards", "Cards", renderCards);
	}
}

poll();
window.setInterval(poll, 5000);
