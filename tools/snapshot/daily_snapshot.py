#!/usr/bin/env python3
"""Daily copy of the drone flight dataset, with a day-to-day change list.

Each run:
  1. downloads the full dataset from --url (JSON or CSV),
  2. saves it as snapshots/YYYY-MM-DD.<ext>; an existing file is never
     overwritten (a second pull on the same day becomes YYYY-MM-DD-2.<ext>),
  3. compares it with the previous snapshot and writes every flight that was
     added, changed or removed to diffs/<same name>.md and .json,
  4. refreshes latest.json, a small summary the 4" CYD downloads, and adds a
     line to CHANGELOG.md.

Only the Python standard library is used, so it runs on a stock GitHub runner.
"""

import argparse
import csv
import datetime as dt
import hashlib
import io
import json
import pathlib
import sys
import time
import urllib.parse
import urllib.request
import zoneinfo

ID_CANDIDATES = ("id", "globalid", "flight_id", "flightid", "uuid", "guid", "record_id", "case_number", "objectid")
LATEST_ITEMS = 40  # entries listed in latest.json; the counts always cover everything


def fetch(url, tries=4):
    last = None
    for i in range(tries):
        try:
            req = urllib.request.Request(url, headers={"User-Agent": "drone-log-daily-snapshot"})
            with urllib.request.urlopen(req, timeout=60) as r:
                return r.read(), r.headers.get("content-type", "")
        except Exception as e:  # network errors and HTTP errors alike
            last = e
            time.sleep(5 * 2**i)
    raise SystemExit(f"download failed after {tries} tries: {last}")


def is_arcgis_layer(url):
    path = urllib.parse.urlparse(url).path.rstrip("/")
    parts = path.split("/")
    return len(parts) >= 2 and parts[-2] in ("FeatureServer", "MapServer") and parts[-1].isdigit()


def fetch_json(url, params):
    body, _ = fetch(url + "?" + urllib.parse.urlencode(params))
    data = json.loads(body)
    if isinstance(data, dict) and "error" in data:
        raise SystemExit(f"ArcGIS error from {url}: {data['error']}")
    return data


def fetch_arcgis(url, tz):
    """Every feature of an ArcGIS FeatureServer/MapServer layer, paged.

    Saved as GeoJSON-like JSON: {"layer": ..., "features": [{attributes...}]},
    with date fields turned into local dates/times (`tz`) so the copies are
    readable. A date at local midnight is written as just YYYY-MM-DD.
    """
    url = url.rstrip("/")
    info = fetch_json(url, {"f": "json"})
    oid = info.get("objectIdField") or next(
        (f["name"] for f in info.get("fields", []) if f.get("type") == "esriFieldTypeOID"), "OBJECTID")
    dates = {f["name"] for f in info.get("fields", []) if f.get("type") == "esriFieldTypeDate"}
    page = int(info.get("maxRecordCount") or 1000)
    page = max(1, min(page, 2000))
    feats, offset = [], 0
    while True:
        data = fetch_json(url + "/query", {
            "where": "1=1", "outFields": "*", "returnGeometry": "true", "outSR": "4326",
            "orderByFields": oid, "resultOffset": offset, "resultRecordCount": page, "f": "json",
        })
        batch = data.get("features", [])
        for ft in batch:
            rec = dict(ft.get("attributes", {}))
            for k in dates:
                v = rec.get(k)
                if isinstance(v, (int, float)):
                    t = dt.datetime.fromtimestamp(v / 1000, tz)
                    rec[k] = t.strftime("%Y-%m-%d") if t.time() == dt.time(0) else t.isoformat()
            g = ft.get("geometry") or {}
            if "x" in g and "y" in g:
                rec["points"] = [[round(g["y"], 6), round(g["x"], 6)]]
            elif g.get("points"):  # multipoint: one point per individual flight
                rec["points"] = [[round(p[1], 6), round(p[0], 6)] for p in g["points"]]
            feats.append(rec)
        offset += len(batch)
        if not batch or not (data.get("exceededTransferLimit") or len(batch) == page):
            break
    doc = {"layer": info.get("name"), "source": url, "object_id_field": oid, "features": feats}
    return json.dumps(doc, indent=1, ensure_ascii=False).encode(), "json"


def detect_ext(body, content_type):
    if "json" in content_type:
        return "json"
    try:
        json.loads(body)
        return "json"
    except ValueError:
        return "csv"


def dig(obj, path):
    for part in path.split(".") if path else []:
        obj = obj[part]
    return obj


def flatten(rec):
    """GeoJSON features keep their fields under "properties"."""
    if not isinstance(rec, dict):
        return {"value": rec}
    if isinstance(rec.get("properties"), dict):
        out = dict(rec["properties"])
        if "id" in rec:
            out.setdefault("id", rec["id"])
        return out
    return rec


def parse(path, records_path):
    raw = path.read_bytes()
    if path.suffix == ".json":
        data = json.loads(raw)
        if records_path:
            data = dig(data, records_path)
        elif isinstance(data, dict):
            # Use the largest list of objects in the document (e.g. "flights", "features").
            lists = [v for v in data.values() if isinstance(v, list) and (not v or isinstance(v[0], dict))]
            if not lists:
                raise SystemExit(f"{path.name}: no list of records found; pass --records-path")
            data = max(lists, key=len)
        records = [flatten(r) for r in data]
    else:
        text = raw.decode("utf-8-sig", errors="replace")
        records = list(csv.DictReader(io.StringIO(text)))
    return records


def pick_id_field(records, wanted):
    if wanted:
        return wanted
    if not records:
        return None
    keys = {k.lower(): k for k in records[0].keys()}
    for c in ID_CANDIDATES:
        if c in keys:
            return keys[c]
    return None


def record_key(rec, id_field):
    if id_field and "," in id_field:  # several fields together identify a flight
        vals = [rec.get(f.strip()) for f in id_field.split(",")]
        if any(v not in (None, "") for v in vals):
            return " | ".join("" if v is None else str(v) for v in vals)
    elif id_field and rec.get(id_field) not in (None, ""):
        return str(rec[id_field])
    # No id column: the whole row is the identity, so edits show as remove + add.
    blob = json.dumps(rec, sort_keys=True, default=str).encode()
    return "row:" + hashlib.sha1(blob).hexdigest()[:12]


def index(records, id_field):
    out = {}
    for rec in records:
        k = record_key(rec, id_field)
        n = 2
        base = k
        while k in out:  # duplicate ids are kept apart rather than merged
            k = f"{base}#{n}"
            n += 1
        out[k] = rec
    return out


def diff(old, new, ignore):
    added = [k for k in new if k not in old]
    removed = [k for k in old if k not in new]
    changed = []
    for k in new:
        if k in old:
            a, b = old[k], new[k]
            fields = sorted(f for f in set(a) | set(b) if f not in ignore and a.get(f) != b.get(f))
            if fields:
                changed.append((k, {f: [a.get(f), b.get(f)] for f in fields}))
    return added, changed, removed


def field(rec, *names):
    """First non-empty value among `names`, matched case-insensitively."""
    lower = {k.lower(): k for k in rec}
    for n in names:
        k = lower.get(n.lower())
        if k is not None and rec[k] not in (None, ""):
            return rec[k]
    return None


def short(rec, id_field):
    """One line describing a record, for the CYD and the markdown tables."""
    day = field(rec, "startDate", "date")
    if day is not None and field(rec, "StartTime") is not None:  # Bend police data hub
        parts = [f"{str(day)[:10]} {field(rec, 'StartTime')}-{field(rec, 'EndTime') or '?'}"]
        n = field(rec, "FlightCount")
        if n is not None:
            parts.append(f"{n} flight{'' if n == 1 else 's'}")
        name = field(rec, "Name", "MissionNames")
        if name:
            parts.append(str(name))
        return ", ".join(parts)
    if "start" in rec:
        parts = [str(rec["start"]).replace("T", " ")[:16]]
        if rec.get("minutes") is not None:
            parts.append(f"{rec['minutes']} min")
        if rec.get("max_height") is not None:
            try:
                parts.append(f"{float(rec['max_height']) * 3.28084:.0f} ft")
            except (TypeError, ValueError):
                pass
        return ", ".join(parts)
    vals = [str(v) for f, v in rec.items() if f != id_field and isinstance(v, (str, int, float)) and str(v)]
    return ", ".join(vals[:3])[:80]


def cyd_line(rec, id_field):
    """Compact form of short() for the CYD's 37-character rows."""
    day = field(rec, "startDate", "date")
    if day is not None and field(rec, "StartTime") is not None:
        n = field(rec, "FlightCount")
        name = field(rec, "Name", "MissionNames") or ""
        return f"{str(day)[2:10]} {field(rec, 'StartTime'):>5} {'x' + str(n) if n not in (None, 1) else '  '} {name}"
    return short(rec, id_field)


def spot_of(rec):
    pts = rec.get("points")
    if isinstance(pts, list) and pts and isinstance(pts[0], list):
        return pts[0][0], pts[0][1]
    lat, lon = field(rec, "Latitude", "lat"), field(rec, "Longitude", "lon")
    if lat is not None and lon is not None:
        try:
            return float(lat), float(lon)
        except (TypeError, ValueError):
            return None
    area = rec.get("area")
    if isinstance(area, list) and len(area) == 4 and None not in area:
        return (area[0] + area[2]) / 2, (area[1] + area[3]) / 2
    return None


def spots(records, decimals):
    """Locations with two or more missions, most first.

    Each entry: lat, lon, count, the distinct days, and the records there.
    """
    groups = {}
    for rec in records.values():
        p = spot_of(rec)
        if p is None:
            continue
        groups.setdefault((round(p[0], decimals), round(p[1], decimals)), []).append(rec)
    out = []
    for (lat, lon), recs in groups.items():
        if len(recs) < 2:
            continue
        days = sorted({str(field(r, "startDate", "date", "start") or "?")[:10] for r in recs})
        out.append({"lat": lat, "lon": lon, "count": len(recs), "days": days, "records": recs})
    out.sort(key=lambda g: (-g["count"], g["days"][-1]), reverse=False)
    return out


def fmt(v):
    s = json.dumps(v, default=str) if not isinstance(v, str) else v
    return (s if len(s) <= 60 else s[:57] + "...").replace("|", "\\|")


def order(p):
    """Sort key: 2026-12-25 < 2026-12-25-2 < 2026-12-25-10 < 2026-12-26."""
    date, n = p.stem[:10], p.stem[11:]
    return (date, int(n) if n.isdigit() else 1)


def snapshot_name(snap_dir, date, ext):
    name = f"{date}.{ext}"
    n = 2
    while (snap_dir / name).exists() or any(snap_dir.glob(f"{pathlib.Path(name).stem}.*")):
        name = f"{date}-{n}.{ext}"
        n += 1
    return snap_dir / name


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--url", required=True, help="where the full dataset is served")
    ap.add_argument("--out", required=True, help="folder holding snapshots/, diffs/ and latest.json")
    ap.add_argument("--records-path", default="", help="dotted path to the record list inside the JSON")
    ap.add_argument("--id-field", default="",
                    help="field, or comma-separated fields, that identify a flight (auto-detected if empty)")
    ap.add_argument("--ignore-fields", default="", help="comma-separated fields not counted as changes")
    ap.add_argument("--fallback-key", default="",
                    help="comma-separated fields to match flights by if the source reassigns its ids")
    ap.add_argument("--tz", default="America/Los_Angeles", help="time zone for dates and the file name")
    ap.add_argument("--spot-decimals", type=int, default=4,
                    help="lat/lon decimals that count as the same spot (4 is about 10 m)")
    ap.add_argument("--date", default="")
    ap.add_argument("--from-file", help="use this file instead of downloading (for testing)")
    a = ap.parse_args()
    a.date = a.date or dt.datetime.now(zoneinfo.ZoneInfo(a.tz)).strftime("%Y-%m-%d")

    out = pathlib.Path(a.out)
    snap_dir, diff_dir = out / "snapshots", out / "diffs"
    snap_dir.mkdir(parents=True, exist_ok=True)
    diff_dir.mkdir(parents=True, exist_ok=True)

    if a.from_file:
        body = pathlib.Path(a.from_file).read_bytes()
        ctype = "json" if a.from_file.endswith(".json") else ""
    elif is_arcgis_layer(a.url):
        body, ctype = fetch_arcgis(a.url, zoneinfo.ZoneInfo(a.tz))
    else:
        body, ctype = fetch(a.url)
    ext = detect_ext(body, ctype)
    path = snapshot_name(snap_dir, a.date, ext)
    with open(path, "xb") as f:  # "x": refuse to replace an existing file
        f.write(body)

    previous = sorted((p for p in snap_dir.iterdir() if p.is_file() and order(p) < order(path)), key=order)
    prev = previous[-1] if previous else None

    new_recs = parse(path, a.records_path)
    old_recs = parse(prev, a.records_path) if prev else []
    id_field = pick_id_field(new_recs or old_recs, a.id_field)
    new, old = index(new_recs, id_field), index(old_recs, id_field)
    ignore = {f.strip() for f in a.ignore_fields.split(",") if f.strip()}
    matched_by = id_field
    if prev and a.fallback_key and old and len(set(old) & set(new)) < 0.5 * len(old):
        # Most ids vanished at once: the source was probably reloaded with new
        # ids, so match flights by their content fields instead.
        new, old = index(new_recs, a.fallback_key), index(old_recs, a.fallback_key)
        ignore |= {id_field} if id_field else set()
        matched_by = a.fallback_key
    if prev:
        added, changed, removed = diff(old, new, ignore)
    else:
        added, changed, removed = [], [], []

    stem = path.stem
    prev_stem = prev.stem if prev else None
    summary = {
        "date": stem,
        "previous": prev_stem,
        "source": a.url,
        "id_field": matched_by,
        "total": len(new),
        "added": len(added),
        "changed": len(changed),
        "removed": len(removed),
    }

    detail = dict(summary)
    detail["added_flights"] = [new[k] for k in added]
    detail["changed_flights"] = [{"id": k, "changes": c} for k, c in changed]
    detail["removed_flights"] = [old[k] for k in removed]
    same_spot = spots(new, a.spot_decimals)
    detail["same_spot"] = [{k: v for k, v in g.items() if k != "records"} |
                           {"ids": [record_key(r, id_field) for r in g["records"]]} for g in same_spot]
    with open(diff_dir / f"{stem}.json", "x") as f:
        json.dump(detail, f, indent=1, default=str)

    md = [f"# Flight changes {prev_stem or '(first snapshot)'} to {stem}", "",
          f"Source: {a.url}  ", f"Flights in today's copy: {len(new)}  ",
          f"Added {len(added)}, changed {len(changed)}, removed {len(removed)}", ""]
    if matched_by != id_field:
        md += [f"Most ids changed at once, so missions were matched by {matched_by} instead.", ""]
    if not prev:
        md += ["This is the first snapshot, so there is nothing to compare yet.", ""]
    for title, keys, src in (("Added", added, new), ("Removed", removed, old)):
        if keys:
            md += [f"## {title} ({len(keys)})", ""]
            md += [f"- {short(src[k], id_field) or k}" for k in keys]
            md.append("")
    if changed:
        md += [f"## Changed ({len(changed)})", "", "| mission | field | was | now |", "|---|---|---|---|"]
        for k, c in changed:
            label = (short(new[k], id_field) or k).replace("|", "/")
            for i, (name, (was, now)) in enumerate(c.items()):
                md.append(f"| {label if i == 0 else ''} | {name} | {fmt(was)} | {fmt(now)} |")
        md.append("")
    if same_spot:
        one_day = sum(1 for g in same_spot if len(g["days"]) == 1)
        md += [f"## Same spot ({len(same_spot)} places with 2 or more missions)", "",
               f"Missions within about {10 ** (4 - a.spot_decimals) * 11:g} m of each other, from today's full copy. "
               f"At {one_day} of these places every mission was on the same day.", "",
               "| missions | days | place | dates | missions there |", "|---|---|---|---|---|"]
        for g in same_spot:
            where = (f"[{g['lat']}, {g['lon']}](https://www.openstreetmap.org/?mlat={g['lat']}&mlon={g['lon']}"
                     f"#map=18/{g['lat']}/{g['lon']})")
            dates = ", ".join(g["days"][:6]) + (f" +{len(g['days']) - 6} more" if len(g["days"]) > 6 else "")
            names = "; ".join(short(r, id_field) for r in g["records"][:4])
            if len(g["records"]) > 4:
                names += f"; +{len(g['records']) - 4} more"
            md.append(f"| {g['count']} | {len(g['days'])} | {where} | {dates} | {fmt(names) if len(names) <= 60 else names.replace('|', '/')} |")
        md.append("")
    with open(diff_dir / f"{stem}.md", "x") as f:
        f.write("\n".join(md) + "\n")

    # Small file for the CYD: counts plus the first entries of each list.
    items = []
    for k in added:
        items.append({"k": "+", "d": (cyd_line(new[k], id_field) or k)[:60]})
    for k, c in changed:
        items.append({"k": "~", "d": (cyd_line(new[k], id_field) or k)[:60], "c": ", ".join(c)[:40]})
    for k in removed:
        items.append({"k": "-", "d": (cyd_line(old[k], id_field) or k)[:60]})
    latest = dict(summary)
    latest["items"] = items[:LATEST_ITEMS]
    latest["more"] = max(0, len(items) - LATEST_ITEMS)
    latest["spots"] = [{"n": g["count"], "days": len(g["days"]), "at": f"{g['lat']:.3f},{g['lon']:.3f}",
                        "last": g["days"][-1][2:]} for g in same_spot[:10]]
    (out / "latest.json").write_text(json.dumps(latest, separators=(",", ":")) + "\n")

    log = out / "CHANGELOG.md"
    if not log.exists():
        log.write_text("# Daily flight dataset changes\n\n| date | flights | added | changed | removed |\n"
                       "|---|---|---|---|---|\n")
    with open(log, "a") as f:
        f.write(f"| [{stem}](diffs/{stem}.md) | {len(new)} | {len(added)} | {len(changed)} | {len(removed)} |\n")

    print(json.dumps(summary))


if __name__ == "__main__":
    sys.exit(main())
