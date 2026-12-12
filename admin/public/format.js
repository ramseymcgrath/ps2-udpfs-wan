export function sessionCells(session) {
	const seconds = session.age_seconds;
	return [
		session.addr || "-",
		session.mac || "-",
		session.game || "-",
		`${Math.floor(seconds / 60)}m ${seconds % 60}s`,
		`${session.rtt_ms.toFixed(1)} ms`,
		String(session.retransmits),
		`${(session.loss * 100).toFixed(1)}%`,
	];
}

function size(bytes) {
	return bytes >= 1024 ** 2
		? `${(bytes / 1024 ** 2).toFixed(1)} MiB`
		: `${(bytes / 1024).toFixed(1)} KiB`;
}

export function cardCells(card) {
	return [card.name, size(card.size), new Date(card.modified).toLocaleString()];
}

export function versionLabel(version) {
	return cardCells(version).join(" · ");
}

export function errorMessage(text) {
	try {
		return JSON.parse(text).error || text;
	} catch {
		// The Worker returns plain text for forbidden requests.
		return text;
	}
}
