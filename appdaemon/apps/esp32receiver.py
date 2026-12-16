import os
import threading
from http.server import BaseHTTPRequestHandler, HTTPServer
import appdaemon.plugins.hass.hassapi as hass

BASE_DIR = "/homeassistant/www"  # Maps to /config/www/ in Home Assistant

class SnapshotHandler(BaseHTTPRequestHandler):
    def do_POST(self):
        length = int(self.headers.get("Content-Length", 0))
        if length <= 0:
            self.send_response(400)
            self.end_headers()
            return

        # Convert URL path (e.g., "/allsky/2026-11-26/img.jpg") to a safe local path
        rel_path = self.path.lstrip("/").split("?")[0]
        target_path = os.path.abspath(os.path.join(BASE_DIR, rel_path))

        # Prevent directory traversal (e.g., "../../etc/passwd")
        if not target_path.startswith(os.path.abspath(BASE_DIR) + os.sep):
            self.send_response(403)
            self.end_headers()
            return

        # Automatically create subdirectories if they don't exist yet
        os.makedirs(os.path.dirname(target_path), exist_ok=True)

        with open(target_path, "wb") as f:
            f.write(self.rfile.read(length))

        self.send_response(200)
        self.end_headers()
        self.wfile.write(b"OK")

    def log_message(self, format, *args):
        return

class ESP32Receiver(hass.Hass):
    def initialize(self):
        self.server = HTTPServer(("0.0.0.0", 8124), SnapshotHandler)
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()
        self.log("ESP32 Dynamic HTTP Receiver listening on port 8124")

    def terminate(self):
        self.server.shutdown()
        self.server.server_close()
