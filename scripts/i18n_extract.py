#!/usr/bin/env python3
"""Extract the bilingual Tr()/T() calls in src/ into a gettext POT template.

The project keeps a compact bilingual call style:

    Tr("中文", "English", lang)
    T(ctx, "中文", "English")
    App::T("中文", "English")
    ExtensionView::Tr("中文", "English")
    t("中文", "English") / tr("中文", "English")  # local helpers

English is the gettext msgid (the Weblate source language) and Chinese is the
fallback/initial translation.  This script scans the C++ sources without
needing a compiler, writes po/spark-client.pot, and can also seed a .po file
from the Chinese literals.

Usage:
    scripts/i18n_extract.py --write-pot
    scripts/i18n_extract.py --check
    scripts/i18n_extract.py --bootstrap-po po/zh_Hans.po --language zh_Hans
    scripts/i18n_extract.py --list
"""

from __future__ import annotations

import argparse
import os
import re
import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Iterable, List, Optional, Sequence, Tuple


@dataclass
class Token:
    kind: str  # "str", "id", "punct"
    text: str
    line: int


@dataclass
class Entry:
    msgid: str
    translation: str
    refs: List[str]
    comments: List[str]


PREFIXES = ("u8", "u", "U", "L")


def decode_cpp_literal(raw: str) -> str:
    """Decode the contents of a C++ string literal (without surrounding quotes)."""
    out: List[str] = []
    i = 0
    n = len(raw)
    while i < n:
        c = raw[i]
        if c != "\\":
            out.append(c)
            i += 1
            continue
        i += 1
        if i >= n:
            break
        e = raw[i]
        i += 1
        simple = {
            "n": "\n",
            "t": "\t",
            "r": "\r",
            "a": "\a",
            "b": "\b",
            "f": "\f",
            "v": "\v",
            "\\": "\\",
            "'": "'",
            '"': '"',
            "?": "?",
            "0": "\0",
        }
        if e in simple and not (e == "0" and i < n and raw[i] in "01234567"):
            out.append(simple[e])
        elif e in "01234567":
            digits = e
            while len(digits) < 3 and i < n and raw[i] in "01234567":
                digits += raw[i]
                i += 1
            out.append(chr(int(digits, 8)))
        elif e == "x":
            digits = ""
            while i < n and raw[i] in "0123456789abcdefABCDEF":
                digits += raw[i]
                i += 1
            if digits:
                out.append(chr(int(digits, 16)))
        elif e == "u" or e == "U":
            count = 4 if e == "u" else 8
            digits = raw[i : i + count]
            if len(digits) == count and all(
                ch in "0123456789abcdefABCDEF" for ch in digits
            ):
                out.append(chr(int(digits, 16)))
                i += count
            else:
                out.append(e)
        else:
            out.append(e)
    return "".join(out)


def tokenize(source: str) -> List[Token]:
    tokens: List[Token] = []
    i = 0
    n = len(source)
    line = 1

    def advance(text: str) -> None:
        nonlocal line
        line += text.count("\n")

    while i < n:
        c = source[i]
        if c in " \t\r\f\v":
            i += 1
            continue
        if c == "\n":
            line += 1
            i += 1
            continue
        if c == "/" and i + 1 < n and source[i + 1] == "/":
            end = source.find("\n", i)
            i = n if end < 0 else end
            continue
        if c == "/" and i + 1 < n and source[i + 1] == "*":
            end = source.find("*/", i + 2)
            if end < 0:
                break
            advance(source[i : end + 2])
            i = end + 2
            continue

        # Raw string literal: [prefix] R"delim(...)delim"
        raw_match = None
        for prefix in ("",) + PREFIXES:
            if source.startswith(prefix + 'R"', i):
                raw_match = prefix
                break
        if raw_match is not None:
            start_line = line
            j = i + len(raw_match) + 2  # after R"
            delim_end = source.find("(", j)
            if delim_end < 0:
                i += 1
                continue
            delim = source[j:delim_end]
            close = ")" + delim + '"'
            end = source.find(close, delim_end + 1)
            if end < 0:
                end = n
            content = source[delim_end + 1 : end]
            advance(source[i : end + len(close)])
            i = end + len(close)
            tokens.append(Token("str", content, start_line))
            continue

        # Prefixed or plain string literal.
        quote_at = -1
        if c == '"':
            quote_at = i
        else:
            for prefix in PREFIXES:
                if source.startswith(prefix + '"', i):
                    quote_at = i + len(prefix)
                    break
        if quote_at >= 0:
            start_line = line
            j = quote_at + 1
            buf: List[str] = []
            while j < n:
                if source[j] == "\\" and j + 1 < n:
                    buf.append(source[j : j + 2])
                    j += 2
                    continue
                if source[j] == '"':
                    j += 1
                    break
                buf.append(source[j])
                j += 1
            advance(source[i:j])
            tokens.append(Token("str", decode_cpp_literal("".join(buf)), start_line))
            i = j
            continue

        if c == "'":
            start_line = line
            j = i + 1
            while j < n:
                if source[j] == "\\":
                    j += 2
                    continue
                if source[j] == "'":
                    j += 1
                    break
                j += 1
            advance(source[i:j])
            tokens.append(Token("str", "?", start_line))  # char literal, never a msgid
            i = j
            continue

        if c.isalpha() or c == "_":
            j = i + 1
            while j < n and (source[j].isalnum() or source[j] == "_"):
                j += 1
            tokens.append(Token("id", source[i:j], line))
            i = j
            continue

        if c in "(){}[],?:;":
            tokens.append(Token("punct", c, line))
            i += 1
            continue

        # Everything else (operators, numbers, etc.) is represented as a
        # neutral token so argument boundaries stay intact.
        tokens.append(Token("other", c, line))
        i += 1
    return tokens


def strip_parens(tokens: List[Token]) -> List[Token]:
    while (
        len(tokens) >= 2
        and tokens[0].kind == "punct"
        and tokens[0].text == "("
        and tokens[-1].kind == "punct"
        and tokens[-1].text == ")"
    ):
        depth = 0
        encloses_all = True
        for idx, tok in enumerate(tokens):
            if tok.kind == "punct" and tok.text == "(":
                depth += 1
            elif tok.kind == "punct" and tok.text == ")":
                depth -= 1
                if depth == 0 and idx != len(tokens) - 1:
                    encloses_all = False
                    break
        if not encloses_all:
            break
        tokens = tokens[1:-1]
    return tokens


def pure_string(tokens: List[Token]) -> Optional[str]:
    tokens = strip_parens(list(tokens))
    if not tokens:
        return None
    if all(t.kind == "str" for t in tokens):
        return "".join(t.text for t in tokens)
    return None


def ternary_options(tokens: List[Token]) -> Optional[List[str]]:
    """If the expression is a ?: chain of string literals, return its arms."""
    tokens = strip_parens(list(tokens))
    depth = 0
    question = -1
    for idx, tok in enumerate(tokens):
        if tok.kind == "punct" and tok.text in "([{":
            depth += 1
        elif tok.kind == "punct" and tok.text in ")]}":
            depth -= 1
        elif depth == 0 and tok.kind == "punct" and tok.text == "?":
            question = idx
            break
    if question < 0:
        return None

    depth = 0
    # Count nested ternaries so the matching ':' is found.
    nested_question = 0
    colon = -1
    for idx in range(question + 1, len(tokens)):
        tok = tokens[idx]
        if tok.kind == "punct" and tok.text in "([{":
            depth += 1
        elif tok.kind == "punct" and tok.text in ")]}":
            depth -= 1
        elif depth == 0 and tok.kind == "punct":
            if tok.text == "?":
                nested_question += 1
            elif tok.text == ":":
                if nested_question == 0:
                    colon = idx
                    break
                nested_question -= 1
    if colon < 0:
        return None

    left = tokens[question + 1 : colon]
    right = tokens[colon + 1 :]
    left_value = pure_string(left)
    right_value = pure_string(right)
    if left_value is not None and right_value is not None:
        return [left_value, right_value]
    left_nested = ternary_options(left)
    right_nested = ternary_options(right)
    if left_nested is not None and right_nested is not None:
        return left_nested + right_nested
    if left_value is not None and right_nested is not None:
        return [left_value] + right_nested
    if left_nested is not None and right_value is not None:
        return left_nested + [right_value]
    return None


def expression_options(tokens: List[Token]) -> Optional[List[str]]:
    value = pure_string(tokens)
    if value is not None:
        return [value]
    return ternary_options(tokens)


def split_args(tokens: List[Token], start: int) -> Tuple[List[List[Token]], int]:
    """Given index of '(', return (args, index after closing ')')."""
    depth = 1
    args: List[List[Token]] = [[]]
    i = start + 1
    while i < len(tokens) and depth > 0:
        tok = tokens[i]
        if tok.kind == "punct":
            if tok.text in "([{":
                depth += 1
                if depth > 1:
                    args[-1].append(tok)
            elif tok.text in ")]}":
                depth -= 1
                if depth == 0:
                    i += 1
                    break
                args[-1].append(tok)
            elif tok.text == "," and depth == 1:
                args.append([])
            else:
                args[-1].append(tok)
        else:
            args[-1].append(tok)
        i += 1
    return args, i


def preceding_comment(lines: List[str], line_no: int) -> List[str]:
    comments: List[str] = []
    # Look at the two lines immediately before the call for an explicit
    # translator comment marker.
    for offset in range(1, 3):
        idx = line_no - 1 - offset
        if idx < 0:
            break
        text = lines[idx].strip()
        marker = None
        for candidate in ("// i18n:", "// TRANSLATORS:", "// Translators:"):
            if candidate in text:
                marker = text.split(candidate, 1)[1].strip()
                break
        if marker:
            comments.append(marker)
    return comments


def call_kind(name: str, prefix_token: Optional[Token]) -> Optional[str]:
    if name not in ("Tr", "T", "t", "tr"):
        return None
    # Skip member accesses other than the well-known wrapper names; a plain
    # App::T / ExtensionView::Tr call is fine.
    if prefix_token is not None and prefix_token.kind == "punct" and prefix_token.text == ".":
        # self->Tr etc. is not used; a bare .Tr would be suspicious.
        return None
    return name


def extract_file(path: Path, root: Path) -> Tuple[List[Entry], List[str]]:
    source = path.read_text(encoding="utf-8")
    lines = source.splitlines()
    tokens = tokenize(source)
    entries: List[Entry] = []
    warnings: List[str] = []

    i = 0
    while i < len(tokens):
        tok = tokens[i]
        if tok.kind != "id" or tok.text not in ("Tr", "T", "t", "tr"):
            i += 1
            continue
        if i + 1 >= len(tokens) or tokens[i + 1].text != "(":
            i += 1
            continue
        if i > 0 and tokens[i - 1].kind == "punct" and tokens[i - 1].text in (".", "->"):
            # Member call other than our wrappers; inspect the receiver.
            receiver = tokens[i - 2].text if i >= 2 and tokens[i - 2].kind == "id" else ""
            if receiver not in ("App", "ExtensionView"):
                i += 1
                continue
        args, next_i = split_args(tokens, i + 1)
        name = tok.text

        pair: Optional[Tuple[List[Token], List[Token]]] = None
        if name in ("Tr", "t", "tr"):
            if len(args) == 2:
                pair = (args[0], args[1])
            elif name == "Tr" and len(args) == 3:
                pair = (args[0], args[1])
        elif name == "T":
            if len(args) == 2:
                pair = (args[0], args[1])
            elif len(args) == 3:
                pair = (args[1], args[2])

        if pair is not None:
            zh_options = expression_options(pair[0])
            en_options = expression_options(pair[1])
            if (
                zh_options is not None
                and en_options is not None
                and len(zh_options) == len(en_options)
            ):
                rel = path.relative_to(root).as_posix()
                ref = f"{rel}:{tok.line}"
                comments = preceding_comment(lines, tok.line)
                for zh, en in zip(zh_options, en_options):
                    if not en:
                        continue
                    entries.append(Entry(en, zh, [ref], list(comments)))
            elif en_options is not None and en_options and all(en_options):
                # One side is dynamic (for example spec.zh); that call is
                # handled where the literal pair is passed in, so only warn
                # when both sides looked like literals but did not match.
                zh_raw = "".join(t.text for t in pair[0])
                if any(t.kind == "str" for t in pair[0]):
                    warnings.append(
                        f"{path.relative_to(root)}:{tok.line}: skipped dynamic "
                        f"translation call ({name}); zh={zh_raw[:60]!r}"
                    )
        i = next_i
    return entries, warnings


def collect(root: Path) -> Tuple[List[Entry], List[str], List[str]]:
    entries: List[Entry] = []
    warnings: List[str] = []
    files = sorted(
        list((root / "src").rglob("*.cpp")) + list((root / "src").rglob("*.h"))
    )
    for path in files:
        found, warn = extract_file(path, root)
        entries.extend(found)
        warnings.extend(warn)

    # Merge call sites with the same msgid and detect conflicting Chinese
    # translations. Conflicts are fatal: they make the gettext msgid ambiguous.
    by_msgid: dict[str, Entry] = {}
    conflicts: dict[str, set[str]] = {}
    for entry in entries:
        existing = by_msgid.get(entry.msgid)
        if existing is None:
            by_msgid[entry.msgid] = Entry(
                entry.msgid,
                entry.translation,
                list(entry.refs),
                list(entry.comments),
            )
            continue
        if existing.translation != entry.translation:
            variants = conflicts.setdefault(
                entry.msgid, {existing.translation, entry.translation}
            )
            variants.add(entry.translation)
        for ref in entry.refs:
            if ref not in existing.refs:
                existing.refs.append(ref)
        for comment in entry.comments:
            if comment not in existing.comments:
                existing.comments.append(comment)

    for msgid, variants in sorted(conflicts.items()):
        refs = ", ".join(by_msgid[msgid].refs)
        warnings.append(
            f"conflicting zh translations for msgid {msgid!r}: "
            + " / ".join(repr(v) for v in sorted(variants))
            + f" ({refs})"
        )
    return [by_msgid[k] for k in sorted(by_msgid)], warnings, sorted(conflicts)


def po_escape(value: str) -> str:
    out: List[str] = []
    for ch in value:
        if ch == "\\":
            out.append("\\\\")
        elif ch == '"':
            out.append('\\"')
        elif ch == "\n":
            out.append("\\n")
        elif ch == "\t":
            out.append("\\t")
        elif ch == "\r":
            out.append("\\r")
        elif ch == "\0":
            out.append("\\0")
        else:
            out.append(ch)
    return '"' + "".join(out) + '"'


POT_HEADER = """# Spark ORG client translation template.
# Generated by scripts/i18n_extract.py; do not edit by hand.
#, fuzzy
msgid ""
msgstr ""
"Project-Id-Version: spark-client\\n"
"Report-Msgid-Bugs-To: https://github.com/Spark-Org-IM/spark-client/issues\\n"
"POT-Creation-Date: {date}\\n"
"PO-Revision-Date: YEAR-MO-DA HO:MI+ZONE\\n"
"Last-Translator: FULL NAME <EMAIL@ADDRESS>\\n"
"Language-Team: LANGUAGE <LL@li.org>\\n"
"Language: \\n"
"MIME-Version: 1.0\\n"
"Content-Type: text/plain; charset=UTF-8\\n"
"Content-Transfer-Encoding: 8bit\\n"
"Plural-Forms: nplurals=2; plural=(n != 1);\\n"
"X-Generator: scripts/i18n_extract.py\\n"
"""


def render_pot(entries: Sequence[Entry], date: str) -> str:
    out = [POT_HEADER.format(date=date)]
    for entry in entries:
        out.append("\n")
        for comment in entry.comments:
            out.append(f"#. {comment}\n")
        for ref in sorted(entry.refs):
            out.append(f"#: {ref}\n")
        out.append(f"msgid {po_escape(entry.msgid)}\n")
        out.append('msgstr ""\n')
    return "".join(out)


def render_po(
    entries: Sequence[Entry], language: str, language_team: str, date: str
) -> str:
    out = [
        "# Spark ORG client translation.\n",
        "# Generated initially by scripts/i18n_extract.py; Weblate maintains it.\n",
        'msgid ""\n',
        'msgstr ""\n',
        '"Project-Id-Version: spark-client\\n"\n',
        '"Report-Msgid-Bugs-To: https://github.com/Spark-Org-IM/spark-client/issues\\n"\n',
        f'"POT-Creation-Date: {date}\\n"\n',
        f'"PO-Revision-Date: {date}\\n"\n',
        '"Last-Translator: Spark ORG\\n"\n',
        f'"Language-Team: {language_team}\\n"\n',
        f'"Language: {language}\\n"\n',
        '"MIME-Version: 1.0\\n"\n',
        '"Content-Type: text/plain; charset=UTF-8\\n"\n',
        '"Content-Transfer-Encoding: 8bit\\n"\n',
        '"Plural-Forms: nplurals=2; plural=(n != 1);\\n"\n',
        '"X-Generator: scripts/i18n_extract.py\\n"\n',
    ]
    for entry in entries:
        out.append("\n")
        for comment in entry.comments:
            out.append(f"#. {comment}\n")
        for ref in sorted(entry.refs):
            out.append(f"#: {ref}\n")
        out.append(f"msgid {po_escape(entry.msgid)}\n")
        out.append(f"msgstr {po_escape(entry.translation)}\n")
    return "".join(out)


def normalize_pot_for_compare(text: str) -> str:
    return re.sub(r'^"POT-Creation-Date: .*\\n"$', '"POT-Creation-Date: X\\n"', text, flags=re.M)


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", default=None, help="repository root")
    parser.add_argument("--pot", default="po/spark-client.pot")
    parser.add_argument("--write-pot", action="store_true")
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--bootstrap-po", default=None)
    parser.add_argument("--language", default="zh_Hans")
    parser.add_argument(
        "--language-team", default="Chinese (Simplified) <i18n-zh@sparkorg.dpdns.org>"
    )
    parser.add_argument("--date", default=os.environ.get("SOURCE_DATE_EPOCH", ""))
    parser.add_argument("--list", action="store_true")
    parser.add_argument("--stats", action="store_true")
    args = parser.parse_args(argv)

    root = Path(args.root).resolve() if args.root else Path(__file__).resolve().parent.parent
    entries, warnings, conflicts = collect(root)

    if args.list:
        for entry in entries:
            print(f"{entry.msgid!r}\t{entry.translation!r}")
        return 0

    if args.stats:
        print(f"{len(entries)} unique strings from {sum(len(e.refs) for e in entries)} call sites")
        for entry in entries[:5]:
            print(" ", entry.msgid, "->", entry.translation)
        return 0

    # A fixed date keeps generated files reproducible; --date can override.
    date = "2026-12-28 00:00+0000"
    if args.date and args.date.isdigit():
        import datetime

        date = datetime.datetime.fromtimestamp(
            int(args.date), tz=datetime.timezone.utc
        ).strftime("%Y-%m-%d %H:%M+0000")
    elif args.date:
        date = args.date

    for warning in warnings:
        print(f"warning: {warning}", file=sys.stderr)
    if conflicts:
        print(
            f"error: {len(conflicts)} msgid(s) have conflicting Chinese translations; "
            "give them distinct English source strings or align the Chinese text.",
            file=sys.stderr,
        )

    pot = render_pot(entries, date)
    pot_path = root / args.pot

    if args.write_pot:
        pot_path.parent.mkdir(parents=True, exist_ok=True)
        pot_path.write_text(pot, encoding="utf-8")
        print(f"wrote {pot_path} ({len(entries)} strings)")

    if args.bootstrap_po:
        po_path = root / args.bootstrap_po
        po_path.parent.mkdir(parents=True, exist_ok=True)
        po = render_po(entries, args.language, args.language_team, date)
        po_path.write_text(po, encoding="utf-8")
        print(f"wrote {po_path} ({len(entries)} strings)")

    if args.check:
        if conflicts:
            return 1
        if not pot_path.exists():
            print(f"error: missing {pot_path}", file=sys.stderr)
            return 1
        existing = pot_path.read_text(encoding="utf-8")
        if normalize_pot_for_compare(existing) != normalize_pot_for_compare(pot):
            print(
                f"error: {pot_path} is out of date; run scripts/i18n_extract.py --write-pot",
                file=sys.stderr,
            )
            return 1
        print(f"{pot_path} is up to date ({len(entries)} strings)")

    return 1 if conflicts else 0


if __name__ == "__main__":
    sys.exit(main())
