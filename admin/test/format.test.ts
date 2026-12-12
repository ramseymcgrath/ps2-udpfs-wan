import { expect, it } from "vitest";
import { cardCells, errorMessage, sessionCells, versionLabel } from "../public/format.js";
import { cards } from "./fixtures/cards.json";
import { card } from "./fixtures/restore.json";
import conflict from "./fixtures/restore-conflict.json";
import { sessions } from "./fixtures/sessions.json";

it("formats the seven session columns using the server's game, age and transport statistics", () => {
	expect(sessionCells(sessions[0])).toEqual([
		"127.0.0.1:1234", "aa:bb:cc:dd:ee:ff", "game.iso", "5m 0s", "12.5 ms", "1", "2.5%",
	]);
});

it("shows missing session details as dashes and preserves zero statistics", () => {
	expect(sessionCells(sessions[1])).toEqual(["-", "-", "-", "5m 0s", "0.0 ms", "0", "0.0%"]);
});

it("formats the card and its saved version with local modification times", () => {
	const version = cards[0].versions[0];
	expect(cardCells(cards[0])).toEqual(["a.bin", "0.0 KiB", new Date(cards[0].modified).toLocaleString()]);
	expect(versionLabel(version)).toBe(`20200101-000000.bin · 0.0 KiB · ${new Date(version.modified).toLocaleString()}`);
});

it("formats the restored card", () => {
	expect(cardCells(card)).toEqual(["a.bin", "0.0 KiB", new Date(card.modified).toLocaleString()]);
});

it("reads the API conflict reason and preserves the Worker's plain text response", () => {
	expect(errorMessage(JSON.stringify(conflict))).toBe("the card is open in a session");
	expect(errorMessage("Forbidden")).toBe("Forbidden");
});
