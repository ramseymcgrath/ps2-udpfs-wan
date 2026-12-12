import { createRemoteJWKSet, jwtVerify } from "jose";

interface Env {
	ACCESS_TEAM_DOMAIN: string;
	ACCESS_AUD: string;
	ADMIN_TOKEN: string;
	UDPFSD: Pick<Fetcher, "fetch">;
	ASSETS: Pick<Fetcher, "fetch">;
}

const UDPFSD_ORIGIN = "http://192.168.90.88:8090";
const API_PREFIX = "/api/v1/";
const keySets = new Map<string, ReturnType<typeof createRemoteJWKSet>>();

function secure(response: Response): Response {
	const result = new Response(response.body, response);
	result.headers.set("X-Frame-Options", "DENY");
	result.headers.set("Content-Security-Policy", "default-src 'self'; object-src 'none'; base-uri 'none'; frame-ancestors 'none'");
	result.headers.set("Referrer-Policy", "no-referrer");
	return result;
}

function safeApiPath(pathname: string): boolean {
	if (!pathname.startsWith(API_PREFIX)) {
		return false;
	}
	try {
		const path = decodeURIComponent(pathname.slice(API_PREFIX.length));
		return !path.includes("\\") && !path.split("/").some(part => part === "." || part.startsWith(".."));
	} catch {
		return false;
	}
}

async function proxy(request: Request, env: Env, url: URL): Promise<Response> {
	if (request.method !== "GET" && request.method !== "POST") {
		return new Response("Method not allowed", { status: 405, headers: { Allow: "GET, POST" } });
	}

	const headers = new Headers({ Authorization: `Bearer ${env.ADMIN_TOKEN}` });
	for (const name of ["Content-Type", "Accept"]) {
		const value = request.headers.get(name);
		if (value !== null) {
			headers.set(name, value);
		}
	}
	const upstreamRequest = new Request(UDPFSD_ORIGIN + url.pathname + url.search, {
		method: request.method,
		body: request.body,
		headers,
		redirect: "manual",
	});

	const responseHeaders = new Headers({ "Cache-Control": "no-store" });
	try {
		const upstream = await env.UDPFSD.fetch(upstreamRequest);
		const contentType = upstream.headers.get("Content-Type");
		if (contentType !== null) {
			responseHeaders.set("Content-Type", contentType);
		}
		return new Response(upstream.body, { status: upstream.status, headers: responseHeaders });
	} catch {
		return Response.json({ error: "udpfsd unreachable" }, { status: 502, headers: responseHeaders });
	}
}

async function fetch(request: Request, env: Env): Promise<Response> {
	const { ACCESS_TEAM_DOMAIN: issuer, ACCESS_AUD: audience, ADMIN_TOKEN } = env;
	if (!issuer?.trim() || !audience?.trim() || !ADMIN_TOKEN?.trim()) {
		return secure(new Response("Admin Worker is not configured", { status: 500 }));
	}

	const token = request.headers.get("Cf-Access-Jwt-Assertion");
	if (!token) {
		return secure(new Response("Forbidden", { status: 403 }));
	}
	try {
		let keys = keySets.get(issuer);
		if (!keys) {
			keys = createRemoteJWKSet(new URL(`${issuer}/cdn-cgi/access/certs`));
			keySets.set(issuer, keys);
		}
		await jwtVerify(token, keys, { issuer, audience, algorithms: ["RS256"], requiredClaims: ["exp"] });
	} catch {
		return secure(new Response("Forbidden", { status: 403 }));
	}

	const url = new URL(request.url);
	if (safeApiPath(url.pathname)) {
		return secure(await proxy(request, env, url));
	}
	if (url.pathname.startsWith("/api")) {
		return secure(new Response("Not found", { status: 404 }));
	}
	return secure(await env.ASSETS.fetch(request));
}

export default { fetch } satisfies ExportedHandler<Env>;
