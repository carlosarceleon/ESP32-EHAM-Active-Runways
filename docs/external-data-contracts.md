# External data contracts

## Schiphol runway usage (BAS/Casper)

### Endpoint

```text
GET https://bas.flighttracking.casper.aero/?/runway/use&icao=EHAM&status[0]=ACTUAL&from=<UTC epoch milliseconds>
```

The firmware appends the current synchronized UTC epoch in milliseconds. BAS
returns the current runway-use slot as an array, so no local calendar-date
fallback is needed.

### Observed response (captured live from BAS/Casper)

```json
[
  {
    "t_start": 1798461985000,
    "t_end": 1798463396000,
    "airport": "EHAM",
    "landing_1": 27,
    "takeoff_1": "36L",
    "takeoff_2": 24,
    "status": "ACTUAL"
  }
]
```

- Fields consumed by the parser: `t_start`, `t_end`, `status`, and the numeric
  or string runway fields `landing_1`, `landing_2`, `takeoff_1`, and
  `takeoff_2`.
- Timestamps are Unix milliseconds. Duplicate rows are tolerated; the current
  slot is selected before the bounded past-slot fallback.
- The old `times[]` response remains accepted for fixture/backward compatibility.

### Runway identifier normalization

See `data::eham_runways::normalizeHeading` / `findRunwayEnd`:

1. Trim whitespace, uppercase.
2. Bare `18` → `18C`, bare `36` → `36C` (Zwanenburgbaan aliases, per the
   reference `archofthings/ha-schiphol-runway-card` integration).
3. Leading zeroes preserved (`04`, `06`, `09`).
4. Unknown identifiers are logged and skipped — they do not fail the parse
   (see `fixtures/runway_current.json`'s `99Z`-style case exercised in
   `services::runway::runParserSelfTest`).

### Time-slot selection

Implemented in `services::runway::parseRunwayResponse`
(`src/services/runway_parser.cpp`):

1. Prefer an exact slot where `from <= now <= until`.
2. Otherwise accept the most recent past slot only if `now - until <= 10
   minutes` (`kBoundedFallbackSec`).
3. Otherwise `ParseResult::NoAcceptableSlot` — caller does not apply state.
4. No local-midnight retry is needed because BAS uses a current-time query.

### Fixtures

- `fixtures/runway_current.json` — full real response for 2026-07-21 (21
  slots), captured via `tools/capture_runway_fixture.py`.
- `fixtures/runway_no_exact_slot.json` — two slots with a gap, used to
  exercise the bounded-fallback and stale-rejection paths.
- `fixtures/runway_malformed.json` — truncated JSON, used to exercise the
  malformed-response path.

Regenerate the live fixture with:

```bash
python3 tools/capture_runway_fixture.py [YYYY-MM-DD]
```

### Poll interval and failure handling

See `config::kRunwayFetchIntervalMs` / `kRunwayRetryIntervalMs` /
`kRunwaySlowRetryIntervalMs` / `kRunwayFailuresBeforeSlowBackoff` /
`kRunwayFreshnessLimitSec`:

- Normal refresh: every 5 minutes.
- On failure: retry after 1 minute; after 3 consecutive failures, retry
  every 5 minutes.
- The last successful fetch is shown as live for up to 15 minutes; past
  that, the display clears active runway flags and shows
  `LIVE DATA UNAVAILABLE`.
- A BOOT short tap forces an immediate refresh
  (`services::runway::forceRefresh()`).

### HTTP behavior

- `WiFiClientSecure::setInsecure()` — no private credentials are sent to
  this endpoint; see plan §14 for the TLS-validation caveat carried over
  from earlier milestones.
- Connect timeout 5 s, total timeout 12 s
  (`config::kHttpConnectTimeoutMs` / `kHttpTotalTimeoutMs`).
- `User-Agent: ESP32-Schiphol-Runway-Display/1.0`.
- `http.end()` is always called before returning from
  `services::runway::fetchOnce`.

---

## BAS/Casper METAR weather

### Endpoint

```text
GET https://bas.flighttracking.casper.aero/?/meteo/EHAM&from=<UTC epoch milliseconds>&upto=<UTC epoch milliseconds>&initial=true
```

The response is a JSON array containing EHAM rows. The client selects the
current row and parses its `raw` METAR text with the existing METAR parser, so
wind, gust, variable-wind, calm-wind, temperature, and freshness handling stay
consistent with the previous weather implementation. The response limit is
16 KiB and no credentials are sent.

## Historical KNMI METAR discovery (superseded)

Discovered with `tools/inspect_knmi_metar.py` against the live KNMI Open
Data API, using the anonymous token from the public
`schiphol-display-config` manifest.

### Endpoints used

1. `GET /datasets/metar/versions/1.0/files?maxKeys=25&orderBy=created&sorting=desc`
   — file listing, `Authorization: <token>` header.
2. `GET /datasets/metar/versions/1.0/files/<url-encoded-filename>/url`
   — same auth header, returns a short-lived `temporaryDownloadUrl`.
3. `GET <temporaryDownloadUrl>` — no Authorization header (plain HTTPS,
   signed query string).

### Critical deviation from the plan's assumption

The plan assumed one ASCII bulletin containing multiple stations. The real
dataset is **one file per station per observation**, not a combined
bulletin. `maxKeys=1&orderBy=created&sorting=desc` does **not** reliably
return an EHAM file — reports for EHAM, EHRD, EHGG, EHLE, EHBK, and others
are interleaved by creation time, roughly every 30 minutes per station.
The client must list a page (`maxKeys=25` covers well over a full rotation
of all Dutch stations) and filter filenames containing `EHAM`.

### Filename pattern (stable, observed across ~100 files)

```text
A_LANL80<ICAO><DDHHMM>_C_<ICAO>_<YYMMDDHHMMSS>.xml
```

Example: `A_LANL80EHAM212150_C_EHAM_210726215016.xml`.

### File body format

Each file is a WMO GTS bulletin, not raw METAR text and not standalone
XML:

1. An abbreviated-heading-line (AHL) preamble, CRCRLF-separated, e.g.:
   ```text
   0000350701\r\r\nLANL80 EHAM 212150\r\r\n
   ```
2. Followed immediately by an IWXXM XML document (`<?xml version="1.0" ?>`
   ... `<iwxxm:METAR automated=...>`).
3. **The traditional alphanumeric code (TAC) is embedded verbatim inside
   an XML comment** near the top of the IWXXM payload:
   ```text
   <!-- METAR EHAM 212155Z 34004KT 9999 FEW015 SCT026 BKN037 17/13 Q1025 NOSIG= -->
   ```

This TAC comment is the intended parsing target for Milestone 9 — trivial
substring extraction (`<!-- METAR ` / `<!-- SPECI ` up to ` -->`), not
IWXXM XML parsing. Observed properties:

- Encoding: UTF-8/ASCII, CRLF line endings.
- Typical file size: ~3.0–3.6 KB.
- One report per file — no multi-report or multi-station files observed.
- Reports start with `METAR` or `SPECI`, always followed by the 4-letter
  ICAO station and a `DDHHMM Z` timestamp.
- A file for a given station may legitimately contain no match for a
  different station — this is the normal, expected "no EHAM report" case
  when the queried file belongs to another station, not a failure.

### Fixtures captured

- `fixtures/knmi_file_list.json` — sanitized filename list (no other
  metadata retained).
- `fixtures/knmi_file_url.json` — file-url response with
  `temporaryDownloadUrl` redacted (signed, short-lived).
- `fixtures/metar_eham.txt` — extracted TAC line from a real EHAM file.
- `fixtures/metar_no_eham.txt` — full body of a real non-EHAM (EHRD) file,
  demonstrating the AHL+IWXXM wrapper and the absence of an EHAM match.
- `fixtures/metar_eham_gust.txt`, `fixtures/metar_eham_variable.txt`,
  `fixtures/metar_eham_calm.txt` — hand-built bare TAC lines (Milestone 9)
  covering gust wind, `VRB` variable wind, and calm (`00000KT`) wind.

### Stop condition check

Not triggered. The embedded TAC comment makes on-device parsing practical
without an IWXXM XML parser; no architecture change or proxy service is
required.

---

## METAR parsing and rendering (BAS/Casper)

`services::metar` (`src/services/metar_parser.cpp`) implements two layers:

1. `extractTacComment()` — scans a raw IWXXM file body for the first
   `<!-- METAR ... -->` / `<!-- SPECI ... -->` comment, collapsing internal
   whitespace/newlines into single spaces. Returns false if no such comment
   exists at all (distinct from "comment present but wrong station").
2. `parseTacLine()` — parses a bare TAC line: requires station `EHAM`
   (anything else is `ParseResult::NoEhamReport`, not an error), infers the
   observation month against a supplied `now_utc` by trying the current
   month and its immediate neighbors (so a report published just before/after
   a month boundary still resolves correctly), and rejects anything older
   than `kMaxReportAgeSec` (90 minutes) via `ParseResult::Stale`.

`parseKnmiMetarFile()` composes both steps over a raw downloaded file body.

### Wind/temperature grammar handled

- Standard `dddssKT` and gust `dddssGggKT`.
- Variable wind: either the `VRBssKT` form, or a trailing `dddVddd` group
  after a standard directional wind group.
- Calm wind: `00000KT`.
- Temperature/dewpoint group `TT/TT` with an optional `M` (negative) prefix
  on either side; only the temperature side is retained.

### `services::metar_client` (`src/services/knmi_metar_client.cpp`)

The client calls the public BAS/Casper endpoint configured by
`config::kMeteoApiUrl` with the firmware's custom `User-Agent`. BAS returns
JSON rows containing raw METAR text; the client selects the current EHAM row
and reuses `parseTacLine()`. No API key or bearer token is sent.

Any network error, non-200 response, oversized body, or parser rejection ends
the cycle with weather unavailable; runway fetch scheduling is untouched.

At the start of every refresh cycle, weather is marked unavailable; it is
only marked available again once the fetch and parse succeed
(`ParseResult::Ok`). Refresh cadence is 30 minutes plus a fixed per-device
jitter (`ESP.getEfuseMac() % kMetarJitterRangeMs`), so identically-scheduled
devices don't all poll at once.

### Rendering

`ui::eham_display` draws the compact weather row (wind + temperature, e.g.
`250V 18G32KT  14C`) only when `state.weather.available` — and only when
`state.runway_data_available`, since both currently share the same bottom
banner slot as the "LIVE DATA UNAVAILABLE" message. No placeholder is drawn
when weather is unavailable.
