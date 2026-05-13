#!/usr/bin/env python3

from __future__ import annotations

import argparse
import http.server
import socket
import threading
from pathlib import Path
from queue import Empty, Full, Queue
from urllib.parse import urlsplit


class MetricsHub:
    def __init__(self) -> None:
        self._clients: set[Queue[str]] = set()
        self._lock = threading.Lock()

    def subscribe(self) -> Queue[str]:
        client: Queue[str] = Queue(maxsize=128)
        with self._lock:
            self._clients.add(client)
        return client

    def unsubscribe(self, client: Queue[str]) -> None:
        with self._lock:
            self._clients.discard(client)

    def publish(self, line: str) -> None:
        message = line.strip()
        if not message:
            return

        with self._lock:
            clients = list(self._clients)

        for client in clients:
            try:
                client.put_nowait(message)
            except Full:
                try:
                    client.get_nowait()
                except Empty:
                    pass
                try:
                    client.put_nowait(message)
                except Full:
                    pass


class ReusableHTTPServer(http.server.ThreadingHTTPServer):
    allow_reuse_address = True
    daemon_threads = True

    def __init__(
        self,
        server_address: tuple[str, int],
        handler_class: type[http.server.BaseHTTPRequestHandler],
        metrics_hub: MetricsHub,
    ) -> None:
        super().__init__(server_address, handler_class)
        self.metrics_hub = metrics_hub


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Serve the web_monitor UI and bridge Wi-Fi CSV metrics into the browser.",
        formatter_class=argparse.ArgumentDefaultsHelpFormatter,
    )
    parser.add_argument("--host", default="127.0.0.1", help="HTTP bind address")
    parser.add_argument("--port", type=int, default=8765, help="HTTP bind port")
    parser.add_argument("--udp-host", default="0.0.0.0", help="UDP metrics bind address")
    parser.add_argument("--udp-port", type=int, default=30501, help="UDP metrics listen port")
    return parser.parse_args()


def build_handler(root: Path) -> type[http.server.SimpleHTTPRequestHandler]:
    class MonitorRequestHandler(http.server.SimpleHTTPRequestHandler):
        def __init__(self, *handler_args, **handler_kwargs):
            super().__init__(*handler_args, directory=str(root), **handler_kwargs)

        def do_GET(self) -> None:
            path = urlsplit(self.path).path
            if path == "/events":
                self.handle_events()
                return
            super().do_GET()

        def handle_events(self) -> None:
            client = self.server.metrics_hub.subscribe()
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Cache-Control", "no-cache")
            self.send_header("Connection", "keep-alive")
            self.end_headers()

            try:
                self.wfile.write(b": connected\n\n")
                self.wfile.flush()

                while True:
                    try:
                        line = client.get(timeout=15.0)
                        self.wfile.write(f"data: {line}\n\n".encode("utf-8"))
                    except Empty:
                        self.wfile.write(b": keepalive\n\n")
                    self.wfile.flush()
            except (BrokenPipeError, ConnectionResetError):
                pass
            finally:
                self.server.metrics_hub.unsubscribe(client)

    return MonitorRequestHandler


def udp_metrics_loop(sock: socket.socket, metrics_hub: MetricsHub, stop_event: threading.Event) -> None:
    while not stop_event.is_set():
        try:
            payload, _addr = sock.recvfrom(2048)
        except socket.timeout:
            continue
        except OSError:
            break

        text = payload.decode("utf-8", errors="replace")
        for line in text.splitlines():
            metrics_hub.publish(line)


def main() -> int:
    args = parse_args()
    root = Path(__file__).resolve().parent
    metrics_hub = MetricsHub()
    handler_class = build_handler(root)
    stop_event = threading.Event()

    udp_sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    udp_sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    udp_sock.bind((args.udp_host, args.udp_port))
    udp_sock.settimeout(0.5)

    udp_thread = threading.Thread(
        target=udp_metrics_loop,
        args=(udp_sock, metrics_hub, stop_event),
        name="udp-metrics-loop",
        daemon=True,
    )
    udp_thread.start()

    with ReusableHTTPServer((args.host, args.port), handler_class, metrics_hub) as httpd:
        url = f"http://{args.host}:{args.port}"
        print(f"Serving web_monitor at {url}")
        print(f"Listening for UDP metrics on {args.udp_host}:{args.udp_port}")
        print("Open the URL in Chrome or Edge, then click Connect Serial or Connect Wi-Fi.")
        try:
            httpd.serve_forever()
        except KeyboardInterrupt:
            print("\nStopping server.")
        finally:
            stop_event.set()
            udp_sock.close()
            udp_thread.join(timeout=1.0)
            httpd.shutdown()
            httpd.server_close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
