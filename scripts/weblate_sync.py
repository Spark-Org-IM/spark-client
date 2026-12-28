#!/usr/bin/env python3
"""Pull translations from Weblate or push source strings to Weblate.

Configuration comes from command-line flags or the environment:

    WEBLATE_URL        e.g. https://weblate.example.org
    WEBLATE_TOKEN      API token (Authorization: Token ...)
    WEBLATE_PROJECT    project slug
    WEBLATE_COMPONENT  component slug
    WEBLATE_SOURCE_LANG  source language code (default: en)

Examples:
    scripts/weblate_sync.py pull
    scripts/weblate_sync.py push
    scripts/weblate_sync.py push --method source --translations
"""

from __future__ import annotations

import argparse
import json
import os
import re
import sys
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path
from typing import Dict, Iterable, List, Optional, Tuple


def env(name: str, default: str = "") -> str:
    return os.environ.get(name, default).strip()


class WeblateError(RuntimeError):
    pass


class Weblate:
    def __init__(self, url: str, token: str, project: str, component: str) -> None:
        if not url:
            raise WeblateError("WEBLATE_URL (or --url) is required")
        if not token:
            raise WeblateError("WEBLATE_TOKEN (or --token) is required")
        if not project or not component:
            raise WeblateError("project and component are required")
        base = url.rstrip("/")
        if not base.endswith("/api"):
            base += "/api"
        self.base = base
        self.token = token
        self.project = urllib.parse.quote(project, safe="")
        self.component = urllib.parse.quote(component, safe="")
        self.project_slug = project
        self.component_slug = component

    def _request(
        self,
        method: str,
        path_or_url: str,
        data: Optional[bytes] = None,
        headers: Optional[Dict[str, str]] = None,
    ) -> urllib.response.addinfourl:
        if path_or_url.startswith("http://") or path_or_url.startswith("https://"):
            url = path_or_url
        else:
            url = f"{self.base}/{path_or_url.lstrip('/')}"
        request_headers = {
            "Authorization": f"Token {self.token}",
            "User-Agent": "spark-client-weblate-sync/1",
            "Accept": "application/json, */*",
        }
        if headers:
            request_headers.update(headers)
        req = urllib.request.Request(url, data=data, method=method, headers=request_headers)
        try:
            return urllib.request.urlopen(req, timeout=90)
        except urllib.error.HTTPError as exc:
            body = exc.read().decode("utf-8", "replace")[:2000]
            raise WeblateError(f"{method} {url} failed: HTTP {exc.code}: {body}") from exc
        except urllib.error.URLError as exc:
            raise WeblateError(f"{method} {url} failed: {exc.reason}") from exc

    def _json(self, method: str, path: str) -> object:
        with self._request(method, path) as response:
            payload = response.read().decode("utf-8")
        try:
            return json.loads(payload)
        except json.JSONDecodeError as exc:
            raise WeblateError(f"invalid JSON from {path}: {payload[:300]}") from exc

    def iter_translations(self) -> Iterable[dict]:
        path = (
            f"components/{self.project}/{self.component}/translations/"
            "?page_size=100"
        )
        seen_urls = set()
        while path:
            if path in seen_urls:
                raise WeblateError(f"pagination loop at {path}")
            seen_urls.add(path)
            page = self._json("GET", path)
            if isinstance(page, list):
                for item in page:
                    yield item
                return
            if not isinstance(page, dict):
                raise WeblateError(f"unexpected translations response: {page!r}")
            for item in page.get("results", []):
                yield item
            next_url = page.get("next")
            path = next_url if isinstance(next_url, str) else ""

    def translation_path(self, language: str) -> str:
        code = urllib.parse.quote(language, safe="")
        return (
            f"translations/{self.project}/{self.component}/{code}/file/"
        )

    def upload_file(
        self,
        language: str,
        filename: str,
        content: bytes,
        method: str,
        conflicts: str,
        ignore_language: bool,
        background: bool = False,
    ) -> object:
        boundary = "----sparkclientweblate" + os.urandom(8).hex()
        fields: List[Tuple[str, str]] = [
            ("method", method),
            ("conflicts", conflicts),
            ("fuzzy", ""),
        ]
        if ignore_language:
            fields.append(("ignore_language", "true"))
        if background:
            fields.append(("background", "true"))

        body = bytearray()
        for key, value in fields:
            body.extend(f"--{boundary}\r\n".encode())
            body.extend(f'Content-Disposition: form-data; name="{key}"\r\n\r\n'.encode())
            body.extend(value.encode("utf-8"))
            body.extend(b"\r\n")
        body.extend(f"--{boundary}\r\n".encode())
        body.extend(
            f'Content-Disposition: form-data; name="file"; filename="{filename}"\r\n'.encode()
        )
        body.extend(b"Content-Type: text/x-gettext-translation; charset=utf-8\r\n\r\n")
        body.extend(content)
        body.extend(b"\r\n")
        body.extend(f"--{boundary}--\r\n".encode())

        headers = {"Content-Type": f"multipart/form-data; boundary={boundary}"}
        with self._request(
            "POST", self.translation_path(language), bytes(body), headers
        ) as response:
            payload = response.read().decode("utf-8", "replace")
        try:
            return json.loads(payload)
        except json.JSONDecodeError:
            return {"detail": payload}


FILENAME_RE = re.compile(r'filename\*?=(?:UTF-8\'\')?"?([^";]+)"?', re.IGNORECASE)


def response_filename(response, fallback: str) -> str:
    disposition = response.headers.get("Content-Disposition", "")
    match = FILENAME_RE.search(disposition)
    if match:
        name = os.path.basename(urllib.parse.unquote(match.group(1).strip()))
        if name.endswith(".po"):
            return name
        if name.endswith(".pot"):
            return name
    return fallback


def translation_code(item: dict) -> str:
    code = item.get("language_code")
    if isinstance(code, str) and code:
        return code
    language = item.get("language")
    if isinstance(language, dict):
        nested = language.get("code")
        if isinstance(nested, str):
            return nested
    return ""


def pull(args: argparse.Namespace) -> int:
    client = Weblate(args.url, args.token, args.project, args.component)
    out_dir = Path(args.dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    source_lang = args.source_lang
    changed = 0
    downloaded = 0
    skipped_source = 0

    for item in client.iter_translations():
        code = translation_code(item)
        if not code:
            print("warning: skipping translation without language code", file=sys.stderr)
            continue
        if code == source_lang and not args.include_source:
            skipped_source += 1
            continue
        with client._request("GET", client.translation_path(code)) as response:
            content = response.read()
            fallback = "spark-client.pot" if code == source_lang else f"{code}.po"
            filename = response_filename(response, fallback)
        if code == source_lang and filename.endswith(".pot"):
            target = out_dir / filename
        else:
            if not filename.endswith(".po"):
                filename = f"{code}.po"
            target = out_dir / filename
        old = target.read_bytes() if target.exists() else None
        if old == content:
            print(f"unchanged {target}")
            continue
        if args.dry_run:
            print(f"would update {target} ({len(content)} bytes)")
            continue
        target.write_bytes(content)
        downloaded += 1
        changed += 1
        print(f"updated {target} ({len(content)} bytes)")

    print(
        f"pull complete: {changed} updated, {downloaded} written, "
        f"{skipped_source} source skipped"
    )
    return 0


def push(args: argparse.Namespace) -> int:
    client = Weblate(args.url, args.token, args.project, args.component)
    pot = Path(args.pot)
    if not pot.is_file():
        raise WeblateError(f"missing source template: {pot}")
    content = pot.read_bytes()
    if args.dry_run:
        print(f"would upload {pot} ({len(content)} bytes) to {args.source_lang}")
    else:
        result = client.upload_file(
            args.source_lang,
            pot.name,
            content,
            args.method,
            args.conflicts,
            args.ignore_language,
        )
        print(f"uploaded {pot}: {json.dumps(result, ensure_ascii=False)}")

    if args.translations:
        po_dir = Path(args.dir)
        for po in sorted(po_dir.glob("*.po")):
            language = po.stem
            if language == args.source_lang:
                continue
            body = po.read_bytes()
            if args.dry_run:
                print(f"would upload {po} ({len(body)} bytes) as {language}")
                continue
            result = client.upload_file(
                language,
                po.name,
                body,
                args.po_method,
                args.conflicts,
                args.ignore_language,
            )
            print(f"uploaded {po}: {json.dumps(result, ensure_ascii=False)}")
    return 0


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--url", default=env("WEBLATE_URL"))
    parser.add_argument("--token", default=env("WEBLATE_TOKEN"))
    parser.add_argument("--project", default=env("WEBLATE_PROJECT"))
    parser.add_argument("--component", default=env("WEBLATE_COMPONENT"))
    parser.add_argument(
        "--source-lang",
        default=env("WEBLATE_SOURCE_LANG", "en"),
        help="Weblate source language code (default: en)",
    )
    parser.add_argument("--dir", default="po", help="translation directory (default: po)")
    parser.add_argument("--dry-run", action="store_true")

    sub = parser.add_subparsers(dest="command", required=True)

    pull_parser = sub.add_parser("pull", help="download translations to po/")
    pull_parser.add_argument(
        "--include-source",
        action="store_true",
        help="also download the source language template",
    )

    push_parser = sub.add_parser("push", help="upload po/spark-client.pot to Weblate")
    push_parser.add_argument("--pot", default="po/spark-client.pot")
    push_parser.add_argument(
        "--method",
        default="replace",
        choices=["translate", "approve", "suggest", "fuzzy", "replace", "source", "add"],
        help="Weblate import method for the source template (default: replace)",
    )
    push_parser.add_argument(
        "--conflicts",
        default="replace-translated",
        choices=["ignore", "replace-translated", "replace-approved"],
    )
    push_parser.add_argument(
        "--ignore-language",
        action="store_true",
        help="ignore declared language mismatch when uploading",
    )
    push_parser.add_argument(
        "--translations",
        action="store_true",
        help="also upload local po/*.po translations",
    )
    push_parser.add_argument(
        "--po-method",
        default="translate",
        choices=["translate", "approve", "suggest", "fuzzy", "replace", "add"],
        help="import method for local .po uploads (default: translate)",
    )
    return parser


def main(argv: Optional[List[str]] = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        if args.command == "pull":
            return pull(args)
        return push(args)
    except WeblateError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
