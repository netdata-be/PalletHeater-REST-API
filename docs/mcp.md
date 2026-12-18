# MCP server

The controller is an [MCP](https://modelcontextprotocol.io) server on `http://<device>/mcp`, so an AI assistant (Claude Code, Claude Desktop, other MCP clients) can read the stove and operate it: "how warm is it, is the stove on?", "switch the stove on and set it to 21 °C", "what went wrong this morning?".

- **Transport:** Streamable HTTP. Every `POST /mcp` is one JSON-RPC request and gets one `application/json` answer; there is no SSE stream (`GET` answers `405`, as the spec allows). `initialize` hands out an `Mcp-Session-Id` that the client sends with every request after it; an unknown id (e.g. after a restart of the controller) gets `404` and the client starts a new session; `DELETE /mcp` with the id ends it. A client that sends no id works too (it is matched to the last session from its address). Protocol versions 2025-11-25, 2025-06-18, 2025-03-26 and 2024-11-05: the controller answers with the version the client asks for.
- **Authentication:** the same API key as the REST API (`Authorization: Bearer <key>` or `X-API-Key`), see [Authentication](api.md#authentication). Without a required key `/mcp` is open on the network, like the rest of the API.
- **Browsers:** a request with an `Origin` header of another host is refused with `403` (DNS rebinding: a web page must not reach the stove through the browser).
- **Implementation:** [src/mcp.h](../src/mcp.h). The tools call the same functions as the REST API, MQTT and telnet; writes appear in the action log ([`/api/audit`](api.md#get-apiaudit)) as `MCP <client ip> (<tool>)`.

## Settings and status: `/api/mcp`

`GET /api/mcp` shows the settings, the clients and the last 30 tool calls (in memory, since the start); the web app shows it in the card *MCP (AI assistants)*:

```json
{"enabled":true,"readOnly":false,"path":"/mcp","totals":{"calls":2,"writes":0,"errors":1},
 "clients":[{"name":"claude-code","version":"2.1.0","ip":"192.168.1.20","protocol":"2025-06-18","since":1797611718,
             "lastSeenSecondsAgo":4,"state":"active","calls":2,"writes":0,"errors":1,"lastTool":"set_setpoint"}],
 "calls":[{"t":1797611718,"client":"claude-code","tool":"set_setpoint","ok":false,"ms":0}, …]}
```

- `state`: `active` (heard in the last 2 minutes), `connected` (session open), `closed` (the client ended it). At most 8 sessions are kept; a new one replaces a closed one, else the one not heard for the longest time.
- `writes`: successful `set_*` calls; `errors`: calls that answered `isError`.
- `POST /api/mcp?enabled=false` switches MCP off (`/mcp` then answers `403`); `readOnly=true` leaves the operating tools out of `tools/list` and refuses them. Both are kept in NVS (namespace `mcp`), so they are in the [full backup](api.md#apibackup) and its restore.

## Tools

Reading (from the controller's cache; only `get_timers` may read the stove for a program not read yet):

| Tool | Arguments | Returns |
|---|---|---|
| `get_state` | – | Everything in [`GET /api/state`](api.md#get-apistate): state, temperatures, flame, fan, energy saving, current / pending error, warnings, pellets, counters, remote control, controller |
| `get_error_memory` | – | The 5 slots of the stove's error memory with code and description |
| `get_events` | `hours` 1 – 720 (24) | State changes and errors with Unix times, as [`/api/events`](api.md#get-apievents), plus `now` |
| `get_pellets` | – | Pellet use and the estimate until the low pellet alarm, as [`/api/pellets`](api.md#apipellets) |
| `get_timers` | – | Timer programs PR1 – PR6 |

Operating (validated first: a wrong argument writes nothing; not offered while MCP is read only):

| Tool | Arguments | Does |
|---|---|---|
| `set_power` | `on` true / false | Like [`/api/power`](api.md#apipower): on also after an error, refused during final cleaning and with the pellets used up |
| `set_setpoint` | `celsius` 7 – 30 | Set point |
| `set_flame_power` | `level` 1 – 4 | Flame power |
| `set_room_fan` | `speed` 0 – 3 | Room fan (0 = off) |
| `set_energy_saving` | `stop_above`, `restart_below` 0 – 3 | Energy saving stop / restart (0 = off) |
| `set_timer` | `program` 1 – 6 and the fields of [`PATCH /api/timers/prN`](api.md#apitimerspr1-6) | Changes only the fields given, reads the program back |

Not available over MCP, on purpose: the installer functions (service counter, error memory, combustion / pellet quality, raw registers, clock) and the controller settings (WiFi, MQTT, API key, firmware). They stay in the web app, the REST API and telnet.

A tool that is refused or fails answers with `isError: true` and the reason (e.g. `"'celsius' must be a whole number 7 - 30"`, `"The stove does not answer (serial connection) - try again later"`); an unknown tool is a JSON-RPC error `-32602`.

## Connecting a client

**Claude Code:**

```bash
claude mcp add --transport http openpelletbridge http://openpelletbridge.local/mcp \
  --header "Authorization: Bearer <key>"
```

Use the IP address if `.local` names do not resolve on your computer. Without a required key leave out `--header`.

**Claude Desktop** and other clients that only start local (stdio) servers: through the [`mcp-remote`](https://www.npmjs.com/package/mcp-remote) bridge (needs Node.js; not tested with this controller), in `claude_desktop_config.json`:

```json
{
  "mcpServers": {
    "openpelletbridge": {
      "command": "npx",
      "args": ["mcp-remote", "http://openpelletbridge.local/mcp", "--allow-http", "--header", "Authorization:${OPB_AUTH}"],
      "env": { "OPB_AUTH": "Bearer <key>" }
    }
  }
}
```

A custom connector in claude.ai cannot reach the controller: those connect from the internet, the controller is on your home network.

**By hand** (what a client does):

```bash
curl -X POST http://openpelletbridge.local/mcp -H "Content-Type: application/json" -H "Authorization: Bearer <key>" \
  -d '{"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"get_state","arguments":{}}}'
```

```json
{"jsonrpc":"2.0","id":1,"result":{"content":[{"type":"text","text":"{\"stoveState\":{\"stoveState\":4,\"state\":\"Working\",...}"}],"isError":false}}
```

The log (`http` category) has a line for every client that connects (`MCP client <name> <version> (protocol …) from <ip>`) and, at debug level, every tool call.
