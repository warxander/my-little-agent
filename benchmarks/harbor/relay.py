import http.client
import json
import secrets
from contextlib import contextmanager, suppress
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from threading import Thread
from urllib.parse import urlsplit


def smoke_response(payload):
    last = payload["input"][-1]
    if last.get("type") == "function_call_output":
        result = json.loads(last["output"])
        if result.get("stdout") != "mla-tool-ok":
            raise ValueError("Unexpected tool output")
        item = {
            "type": "message",
            "role": "assistant",
            "content": [{"type": "output_text", "text": "MLA_SMOKE_OK"}],
        }
    else:
        item = {
            "type": "function_call",
            "name": "bash",
            "call_id": "smoke",
            "arguments": json.dumps({"command": "printf mla-tool-ok"}),
        }
    return 200, json.dumps({"status": "completed", "output": [item]}).encode()


def forward(endpoint, key, body):
    connection = (
        http.client.HTTPSConnection if endpoint.scheme == "https" else http.client.HTTPConnection
    )
    client = connection(endpoint.hostname, endpoint.port, timeout=180)
    headers = {"Content-Type": "application/json"}
    if key:
        headers["Authorization"] = f"Bearer {key}"
    try:
        client.request("POST", endpoint.path.rstrip("/") + "/responses", body, headers)
        response = client.getresponse()
        return response.status, response.read()
    finally:
        client.close()


@contextmanager
def relay(address, settings, smoke):
    token = secrets.token_urlsafe(32)
    endpoint = urlsplit(settings.get("baseUrl") or "http://127.0.0.1:8000/v1")
    if (
        endpoint.scheme not in ("http", "https")
        or not endpoint.hostname
        or endpoint.username is not None
        or endpoint.query
        or endpoint.fragment
    ):
        raise ValueError("Expected an HTTP(S) baseUrl without a query or fragment")

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def handle(self):
            with suppress(BrokenPipeError, ConnectionResetError):
                super().handle()

        def do_POST(self):
            if self.path != "/v1/responses" or not secrets.compare_digest(
                self.headers.get("Authorization", ""), f"Bearer {token}"
            ):
                self.send_error(403)
                return
            try:
                size = int(self.headers.get("Content-Length", "0"))
                if not 0 < size <= 32 * 1024 * 1024:
                    self.send_error(413)
                    return
                body = self.rfile.read(size)
                payload = json.loads(body)
                match payload:
                    case {
                        "model": model,
                        "input": [*_, dict()],
                        "tools": [{"type": "function", "name": "bash"}],
                    } if model == settings["model"]:
                        pass
                    case _:
                        self.send_error(403)
                        return
                if smoke:
                    status, data = smoke_response(payload)
                else:
                    status, data = forward(endpoint, settings.get("apiKey"), body)
            except (ValueError, KeyError, OSError, http.client.HTTPException) as error:
                self.send_error(502, type(error).__name__)
                return
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

    with ThreadingHTTPServer((address, 0), Handler) as server:
        worker = Thread(target=server.serve_forever, daemon=True)
        worker.start()
        try:
            yield f"http://{address}:{server.server_port}/v1", token
        finally:
            server.shutdown()
            worker.join()
