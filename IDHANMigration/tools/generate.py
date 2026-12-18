"""Embed ordered SQL migrations in the server."""
from hashlib import sha256
from pathlib import Path
import re
import sys


# Preserve token boundaries, including the difference between "a b" and "ab".
TOKEN = re.compile(
    r"(?P<space>[ \t\n\r\f]+)|--[^\n]*|(?P<block>/\*)"
    r"|[eE]'(?:''|\\.|[^'\\])*'|'(?:''|[^'])*'|\"(?:\"\"|[^\"])*\""
    r"|(?P<delimiter>\$(?:[^\W\d][\w]*)?\$)|\$[0-9]+"
    r"|[^\W\d][\w$]*|(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?"
    r"|::|:=|\.\.|(?:(?!--|/\*)[+*/<>=~!@#%^&|`?-])+|.",
    re.DOTALL,
)


COMMENT_MARKER = re.compile(r"/\*|\*/")


def sql_tokens(sql):
    position = 0
    previous = ""
    while position < len(sql):
        match = TOKEN.match(sql, position)
        token = match.group()
        position = match.end()
        if match.lastgroup == "space" or token.startswith("--"):
            continue
        if match.lastgroup == "block":
            depth = 1
            while depth:
                marker = COMMENT_MARKER.search(sql, position)
                if not marker:
                    raise ValueError("Unterminated SQL comment")
                depth += 1 if marker.group() == "/*" else -1
                position = marker.end()
            continue
        if delimiter := match.group("delimiter"):
            end = sql.find(delimiter, position)
            if end < 0:
                raise ValueError("Unterminated dollar-quoted SQL")
            # Normalize SQL and PL/pgSQL bodies, but keep dollar-quoted data verbatim.
            if previous.upper() in ("AS", "DO"):
                yield delimiter
                yield from sql_tokens(sql[position:end])
            else:
                token = sql[match.start():end + len(delimiter)]
            position = end + len(delimiter)
        yield token
        previous = token


def sql_checksum(sql):
    return sha256("\0".join(sql_tokens(sql)).encode()).hexdigest()


def migrations(directory):
    versions = {}
    for path in directory.iterdir():
        name = path.name if path.is_dir() else path.name.removesuffix(".sql")
        match = re.fullmatch(r"([0-9]{4})(?:\.([0-9]{4}))?", name)
        if not match or (not path.is_dir() and path.suffix != ".sql"):
            raise ValueError(f"Expected NNNN or NNNN.NNNN migration: {path}")
        major = int(match[1])
        minor = int(match[2]) if match[2] else None
        if not major or minor == 0 or (major, minor) in versions:
            raise ValueError(f"Invalid or duplicate migration: {path}")
        versions[major, minor] = path

    if (1, None) not in versions:
        raise ValueError("Missing initial migration 0001")
    for major, minor in sorted(versions, key=lambda v: (v[0], v[1] is None, v[1])):
        path = versions[major, minor]
        if minor is not None and (major, None) in versions:
            raise ValueError(f"Remove development migrations after consolidating {major:04}")
        if major > 1 and (major - 1, None) not in versions:
            raise ValueError(f"Missing consolidated migration {major - 1:04}")

        parts = sorted(path.iterdir()) if path.is_dir() else [path]
        if not parts or any(not p.is_file() or p.suffix != ".sql" for p in parts):
            raise ValueError(f"Expected SQL files in {path}")
        sql = "\n".join(p.read_text(encoding="utf8") for p in parts)
        if not sql.strip() or ')IDHAN_SQL"' in sql or '\0' in sql:
            raise ValueError(f"Empty or unsupported SQL in {path}")
        yield major, minor, sql


def generate(directory, output):
    source = """#include "Migration.hpp"
namespace idhan::db {
std::span<const Migration> migrations() {
    static constexpr Migration data[] {
"""
    for major, minor, sql in migrations(directory):
        checksum = sql_checksum(sql)
        source += f'        {{{major}, {minor or "std::nullopt"}, R"IDHAN_SQL({sql})IDHAN_SQL", "{checksum}"}},\n'
    output.write_text(source + "    };\n    return data;\n}\n}\n", encoding="utf8")


if __name__ == "__main__":
    generate(Path(__file__).resolve().parents[1] / "migrations", Path(sys.argv[1]))
