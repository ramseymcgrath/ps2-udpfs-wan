import { exportJWK, generateKeyPair, SignJWT } from "jose";
import { afterEach, beforeAll, beforeEach, describe, expect, it, vi } from "vitest";
import worker from "../src/index";
import cards from "./fixtures/cards.json";
import restore from "./fixtures/restore.json";
import conflict from "./fixtures/restore-conflict.json";
import sessions from "./fixtures/sessions.json";

const issuer = "https://test.cloudflareaccess.com";
const audience = "admin-app";
const config = { ACCESS_TEAM_DOMAIN: issuer, ACCESS_AUD: audience, ADMIN_TOKEN: "test-secret" };

let signingKey: CryptoKey;
let otherKey: CryptoKey;
let validToken: string;
let jwks: object;

function sign({
	key = signingKey,
	aud = audience,
	iss = issuer,
	exp = "5m",
} = {}): Promise<string> {
	return new SignJWT({})
		.setProtectedHeader({ alg: "RS256", kid: "access-key" })
		.setIssuer(iss)
		.setAudience(aud)
		.setExpirationTime(exp)
		.sign(key);
}

function makeEnv() {
	return {
		...config,
		UDPFSD: { fetch: vi.fn(async (_request: Request) => Response.json(sessions)) },
		ASSETS: { fetch: vi.fn(async (_request: Request) => new Response("asset")) },
	};
}

function request(path: string, token: string | null = validToken, options: RequestInit = {}): Request {
	const headers = new Headers(options.headers);
	if (token !== null) {
		headers.set("Cf-Access-Jwt-Assertion", token);
	}
	return new Request("https://admin.example" + path, { ...options, headers });
}

function expectUntouched(env: ReturnType<typeof makeEnv>) {
	expect(env.UDPFSD.fetch).not.toHaveBeenCalled();
	expect(env.ASSETS.fetch).not.toHaveBeenCalled();
}

beforeAll(async () => {
	const pair = await generateKeyPair("RS256", { extractable: true });
	signingKey = pair.privateKey;
	otherKey = (await generateKeyPair("RS256")).privateKey;
	jwks = { keys: [{ ...await exportJWK(pair.publicKey), kid: "access-key", alg: "RS256" }] };
	validToken = await sign();
});

beforeEach(() => {
	vi.stubGlobal("fetch", vi.fn(async (url: string) => {
		expect(url).toBe(issuer + "/cdn-cgi/access/certs");
		return Response.json(jwks);
	}));
});

afterEach(() => vi.unstubAllGlobals());

describe("API proxy", () => {
	it("forwards only the allowed headers and sets the bearer token", async () => {
		const env = makeEnv();
		env.UDPFSD.fetch.mockResolvedValueOnce(Response.json(cards, {
			headers: { "Set-Cookie": "origin=1", "Cache-Control": "public" },
		}));
		const response = await worker.fetch(request("/api/v1/cards?view=all", validToken, {
			headers: {
				Accept: "application/json",
				Authorization: "Bearer browser",
				Cookie: "browser=1",
				"X-Extra": "browser",
			},
		}), env);

		expect(env.UDPFSD.fetch).toHaveBeenCalledOnce();
		const [[forwarded]] = env.UDPFSD.fetch.mock.calls;
		expect(forwarded.url).toBe("http://192.168.90.88:8090/api/v1/cards?view=all");
		expect(forwarded.method).toBe("GET");
		expect(Object.fromEntries(forwarded.headers)).toEqual({
			accept: "application/json",
			authorization: "Bearer test-secret",
		});
		expect(response.status).toBe(200);
		expect(await response.json()).toEqual(cards);
		expect(response.headers.get("Content-Type")).toBe("application/json");
		expect(response.headers.get("Set-Cookie")).toBeNull();
		expect(response.headers.get("Cache-Control")).toBe("no-store");
	});

	it("returns the sessions response", async () => {
		const response = await worker.fetch(request("/api/v1/sessions"), makeEnv());
		expect(response.status).toBe(200);
		expect(await response.json()).toEqual(sessions);
	});

	it("returns the restored card", async () => {
		const env = makeEnv();
		env.UDPFSD.fetch.mockResolvedValueOnce(Response.json(restore));
		const response = await worker.fetch(request("/api/v1/cards/a.bin/restore", validToken, {
			method: "POST",
			headers: { "Content-Type": "application/json" },
			body: JSON.stringify({ version: cards.cards[0].versions[0].name }),
		}), env);
		expect(response.status).toBe(200);
		expect(await response.json()).toEqual(restore);
	});

	it("forwards a restore and returns the conflict reason", async () => {
		const env = makeEnv();
		env.UDPFSD.fetch.mockResolvedValueOnce(Response.json(conflict, { status: 409 }));
		const body = JSON.stringify({ version: cards.cards[0].versions[0].name });
		const response = await worker.fetch(request("/api/v1/cards/my%20card.bin/restore", validToken, {
			method: "POST",
			headers: { "Content-Type": "application/json" },
			body,
		}), env);

		expect(env.UDPFSD.fetch).toHaveBeenCalledOnce();
		const [[forwarded]] = env.UDPFSD.fetch.mock.calls;
		expect(forwarded.url).toBe("http://192.168.90.88:8090/api/v1/cards/my%20card.bin/restore");
		expect(forwarded.method).toBe("POST");
		expect(forwarded.headers.get("Content-Type")).toBe("application/json");
		expect(await forwarded.text()).toBe(body);
		expect(response.status).toBe(409);
		expect(await response.json()).toEqual(conflict);
	});

	it.each([
		"/api",
		"/apiary",
		"/api/other",
		"/api/v2/x",
		"/api/v1/cards/bad%ZZ/restore",
		"/api/v1/cards/folder%5Ccard.bin/restore",
		"/api/v1/%2e%2e/other",
		"/api/v1/cards/..draft.bin/restore",
		"/api/v1/cards/folder%2F%2e%2e%2Fcard.bin/restore",
		"/api/v1/cards/folder%2F%2e%2Fcard.bin/restore",
	])("rejects %s", async path => {
		const env = makeEnv();
		expect((await worker.fetch(request(path), env)).status).toBe(404);
		expectUntouched(env);
	});

	it("rejects an encoded dot segment even if URL parsing keeps the request in v1", async () => {
		const env = makeEnv();
		const incoming = request("/api/v1/cards/%2e%2e%2Fsessions");
		expect((await worker.fetch(incoming, env)).status).toBe(404);
		expectUntouched(env);
	});

	it("returns 405 for PUT", async () => {
		const env = makeEnv();
		const response = await worker.fetch(request("/api/v1/cards", validToken, { method: "PUT" }), env);
		expect(response.status).toBe(405);
		expect(response.headers.get("Allow")).toBe("GET, POST");
		expectUntouched(env);
	});

	it("returns 502 when the VPC binding throws", async () => {
		const env = makeEnv();
		env.UDPFSD.fetch.mockRejectedValueOnce(new Error("connection failed"));
		const response = await worker.fetch(request("/api/v1/cards"), env);
		expect(response.status).toBe(502);
		expect(await response.json()).toEqual({ error: "udpfsd unreachable" });
	});
});

describe("Access", () => {
	it("requires a JWT", async () => {
		const env = makeEnv();
		const response = await worker.fetch(request("/api/v1/cards", null), env);
		expect(response.status).toBe(403);
		expect(await response.text()).toBe("Forbidden");
		expectUntouched(env);
	});

	it.each([
		["different signing key", () => sign({ key: otherKey })],
		["wrong audience", () => sign({ aud: "another-app" })],
		["wrong issuer", () => sign({ iss: "https://other.cloudflareaccess.com" })],
		["expired token", () => sign({ exp: "-1m" })],
	] as const)("rejects a JWT with %s", async (_label, token) => {
		const env = makeEnv();
		expect((await worker.fetch(request("/api/v1/cards", await token()), env)).status).toBe(403);
		expectUntouched(env);
	});

	it.each(["ACCESS_TEAM_DOMAIN", "ACCESS_AUD", "ADMIN_TOKEN"] as const)(
		"fails closed when %s is unset",
		async field => {
			const env = makeEnv();
			env[field] = "";
			expect((await worker.fetch(request("/api/v1/cards"), env)).status).toBe(500);
			expectUntouched(env);
		},
	);

	it("blocks unauthenticated static assets", async () => {
		const env = makeEnv();
		expect((await worker.fetch(request("/style.css", null), env)).status).toBe(403);
		expectUntouched(env);
	});

	it("serves authenticated static assets with security headers", async () => {
		const env = makeEnv();
		const incoming = request("/");
		const response = await worker.fetch(incoming, env);
		expect(env.ASSETS.fetch).toHaveBeenCalledExactlyOnceWith(incoming);
		expect(env.UDPFSD.fetch).not.toHaveBeenCalled();
		expect(await response.text()).toBe("asset");
		expect(response.headers.get("X-Frame-Options")).toBe("DENY");
		expect(response.headers.get("Content-Security-Policy")).toContain("default-src 'self'");
		expect(response.headers.get("Referrer-Policy")).toBe("no-referrer");
	});
});
