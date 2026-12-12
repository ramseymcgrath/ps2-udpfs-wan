import { cardCells, errorMessage, sessionCells, versionLabel } from "./format.js";

const apiPrefix = "/api/v1/";

function cell(row, value) {
	const td = row.insertCell();
	td.textContent = value ?? "-";
	return td;
}

function emptyRow(body, columns, message) {
	cell(body.insertRow(), message).colSpan = columns;
}

function renderSessions(body, data) {
	body.replaceChildren();
	for (const session of data.sessions) {
		const row = body.insertRow();
		for (const value of sessionCells(session)) {
			cell(row, value);
		}
	}
	if (!data.sessions.length) {
		emptyRow(body, 7, "No live sessions.");
	}
}

function renderCards(body, data) {
	body.replaceChildren();
	for (const card of data.cards) {
		const row = body.insertRow();
		for (const value of cardCells(card)) {
			cell(row, value);
		}

		const history = cell(row);
		if (!card.versions.length) {
			continue;
		}
		const entries = document.createElement("ul");
		for (const version of card.versions) {
			const entry = document.createElement("li");
			entry.textContent = versionLabel(version);
			const button = document.createElement("button");
			button.type = "button";
			button.textContent = "Restore";
			button.addEventListener("click", () => restore(card.name, version.name, button));
			entry.append(button);
			entries.append(entry);
		}
		history.replaceChildren(entries);
	}
	if (!data.cards.length) {
		emptyRow(body, 4, "No memory cards.");
	}
}

async function api(path, options) {
	const response = await fetch(apiPrefix + path, options);
	if (!response.ok) {
		throw new Error(errorMessage(await response.text()) || `HTTP ${response.status}`);
	}
	return response.json();
}

function showMessage(element, message) {
	element.textContent = message;
	element.hidden = !message;
}

async function refresh(path, render) {
	const error = document.getElementById(`${path}-error`);
	try {
		const data = await api(path);
		render(document.getElementById(path), data);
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
		await refresh("cards", renderCards);
	} catch (failure) {
		status.classList.add("error");
		showMessage(status, failure.message);
	} finally {
		restoring = false;
		button.disabled = false;
	}
}

function poll() {
	void refresh("sessions", renderSessions);
	if (!restoring) {
		void refresh("cards", renderCards);
	}
}

poll();
window.setInterval(poll, 5000);
