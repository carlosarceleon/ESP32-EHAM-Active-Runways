# Maintenance

## BAS/Casper weather

Weather comes from the public BAS/Casper EHAM METAR endpoint configured as
`config::kMeteoApiUrl`. The runway-use and weather feeds now come from the same
service; no API key or token rotation is required.

The device sends `config::kHttpUserAgent`, polls every 30 minutes with a
deterministic per-device spread of up to two minutes, and drops the weather
row when the response is unavailable or stale.
