"""Serve the event monitor and stream events from IDHAN."""
import argparse
import http.client
import os
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import urlsplit

ROOT = Path(__file__).resolve().parent
ASSETS = {
    "/": ("index.html", "text/html"),
    "/app.js": ("app.js", "text/javascript"),
    "/style.css": ("style.css", "text/css"),
}
CHUNK_SIZE = 1 << 16


class Handler(BaseHTTPRequestHandler):
    def start_response(self, status, content_type, length):
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(length))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.end_headers()

    def respond(self, status, content_type, data):
        self.start_response(status, content_type, len(data))
        self.wfile.write(data)

    def handle_request(self):
        if self.headers.get("Host") != f"127.0.0.1:{self.server.server_port}":
            self.send_error(403)
            return

        target = urlsplit(self.path)
        if self.command == "GET" and target.path in ASSETS:
            filename, content_type = ASSETS[target.path]
            self.respond(200, content_type + "; charset=utf-8", (ROOT / filename).read_bytes())
            return

        if target.path != "/api/events" or target.query:
            self.send_error(404)
            return
        if self.headers.get("X-Downloader-WebUI") != "1":
            self.send_error(403)
            return

        upstream = self.server.upstream
        connection_class = http.client.HTTPSConnection if upstream.scheme == "https" else http.client.HTTPConnection
        connection = connection_class(upstream.hostname, upstream.port, timeout=60)
        try:
            headers = {"Accept": "text/event-stream"}
            if self.server.api_key:
                headers["X-API-Key"] = self.server.api_key
            connection.request("GET", "/events", headers=headers)
            response = connection.getresponse()
        except (OSError, ValueError, http.client.HTTPException):
            connection.close()
            self.respond(502, "text/plain", b"Could not contact the configured IDHAN server.")
            return

        try:
            status, content_type = response.status, response.headers.get("Content-Type", "text/plain")
            if status != 200:
                self.respond(status, content_type, response.read())
                return

            self.send_response(status)
            self.send_header("Content-Type", content_type)
            self.send_header("Cache-Control", "no-cache")
            self.send_header("X-Accel-Buffering", "no")
            self.end_headers()
            while chunk := response.read1(CHUNK_SIZE):
                self.wfile.write(chunk)
                self.wfile.flush()
        except (OSError, http.client.HTTPException):
            self.close_connection = True
        finally:
            connection.close()

    do_GET = handle_request


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--upstream", default="http://127.0.0.1:16609", help="IDHAN server origin")
    parser.add_argument("--port", type=int, default=8765, help="Local UI port")
    args = parser.parse_args()
    upstream = urlsplit(args.upstream)
    if (upstream.scheme not in ("http", "https") or not upstream.hostname or upstream.username
            or upstream.path not in ("", "/") or upstream.query or upstream.fragment):
        parser.error("--upstream must be an HTTP(S) origin")

    with ThreadingHTTPServer(("127.0.0.1", args.port), Handler) as server:
        server.upstream = upstream
        server.api_key = os.environ.get("IDHAN_WEBUI_API_KEY")
        print(f"Event monitor: http://127.0.0.1:{server.server_port} → {args.upstream}", flush=True)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass


if __name__ == "__main__":
    main()
