# PS2 admin

This Cloudflare Worker serves the admin page and proxies its JSON API
requests to udpfsd over Workers VPC. Cloudflare Access protects the page.

Run `npm ci` to install dependencies, `npm test` to run the tests, or
`npm run dev` to start Wrangler locally.

See [docs/WAN.md](../docs/WAN.md#admin-page-cloudflare-worker) for the VPC
Service, Access settings, API token and deployment steps.
