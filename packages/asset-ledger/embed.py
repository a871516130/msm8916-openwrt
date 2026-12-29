#!/usr/bin/env python3
"""Generate src/embedded.c from the web/ directory.

Usage: python3 tools/embed.py web/ > build/embedded.c
Produces a C translation unit embedding all web assets (html/js/css)
as byte arrays with a lookup table by path and a mime type.
"""
import os
import sys

webdir = sys.argv[1]

MIME = {
    ".html": "text/html; charset=utf-8",
    ".js": "application/javascript; charset=utf-8",
    ".css": "text/css; charset=utf-8",
    ".json": "application/json; charset=utf-8",
    ".svg": "image/svg+xml",
    ".png": "image/png",
    ".ico": "image/x-icon",
}


def collect():
    out = []
    for root, _dirs, files in os.walk(webdir):
        for f in sorted(files):
            p = os.path.join(root, f)
            rel = "/" + os.path.relpath(p, webdir).replace(os.sep, "/")
            ext = os.path.splitext(f)[1].lower()
            mime = MIME.get(ext, "application/octet-stream")
            data = open(p, "rb").read()
            out.append((rel, mime, data))
    return out


def main():
    files = collect()
    lines = []
    lines.append('#include <string.h>\n#include <stddef.h>\n#include <stdint.h>\n')
    entries = []
    for i, (rel, mime, data) in enumerate(files):
        arr = "emb_%d" % i
        ba = ",".join(str(b) for b in data)
        lines.append("static const unsigned char %s[] = {%s};\n" % (arr, ba))
        entries.append((rel, mime, arr, len(data)))
    lines.append(
        "typedef struct { const char *path; const char *mime; "
        "const unsigned char *data; unsigned int len; } emb_file;\n"
    )
    lines.append("static const emb_file emb_files[] = {\n")
    for rel, mime, arr, ln in entries:
        esc = rel.replace("\\", "\\\\").replace('"', '\\"')
        lines.append('  {"%s", "%s", %s, %d},\n' % (esc, mime, arr, ln))
    lines.append("};\n")
    lines.append("static const int emb_count = %d;\n" % len(files))
    lines.append(
        "const emb_file *embed_find(const char *path) {\n"
        "  for (int i = 0; i < emb_count; i++)\n"
        "    if (strcmp(emb_files[i].path, path) == 0) return &emb_files[i];\n"
        "  return 0;\n}\n"
    )
    lines.append(
        "int embed_count(void) { return emb_count; }\n"
        "const emb_file *embed_at(int i) { return &emb_files[i]; }\n"
    )
    sys.stdout.write("".join(lines))


if __name__ == "__main__":
    main()
